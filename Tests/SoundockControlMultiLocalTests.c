// Real app/driver clients and helper state connected through anonymous XPC.
// Peer UID/PID are substituted because the driver is not hosted by
// coreaudiod; the app signing-identifier check remains enabled.
#include <assert.h>
#include <dispatch/dispatch.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/types.h>
#include <unistd.h>
#include <xpc/xpc.h>
#ifdef SOUNDOCK_TEST_TSAN_DISPATCH_XPC
#include <pthread.h>
#endif

static dispatch_queue_t helper_queue;
static dispatch_queue_t TestHelperQueue(void) { return helper_queue; }
static uid_t TestDriverUID(xpc_connection_t peer) { (void)peer; return 0u; }
static pid_t TestPeerPID(xpc_connection_t peer) { (void)peer; return getpid(); }
#ifdef SOUNDOCK_TEST_TSAN_DISPATCH_XPC
// The macOS TSan XPC interceptor does not model the target serial queue.
// This alternate test dispatches each event back onto that same queue so TSan
// can observe the queue synchronization. The normal test uses unmodified XPC.
static void TestServerHandler(xpc_connection_t connection, xpc_handler_t handler)
{
    xpc_connection_set_event_handler(connection, ^(xpc_object_t event) {
        xpc_object_t retained = xpc_retain(event);
        dispatch_async(helper_queue, ^{
            handler(retained);
            xpc_release(retained);
        });
    });
}
#define xpc_connection_set_event_handler TestServerHandler
#endif
#define dispatch_get_main_queue TestHelperQueue
#define xpc_connection_get_euid TestDriverUID
#define xpc_connection_get_pid TestPeerPID
#define SOUNDOCK_APP_REQUIREMENT "identifier \"com.kskwtnk.soundock\""
#define main SoundockControlServiceMain
#include "../Sources/ControlService/main.c"
#undef main
#undef xpc_connection_get_pid
#undef xpc_connection_get_euid
#undef dispatch_get_main_queue
#ifdef SOUNDOCK_TEST_TSAN_DISPATCH_XPC
#undef xpc_connection_set_event_handler
static pthread_mutex_t connection_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct { xpc_connection_t connection; dispatch_queue_t queue; } connection_queues[256];
static size_t connection_count;
#endif

static xpc_endpoint_t endpoint;
static _Atomic(unsigned) hub_connection_count;
static _Atomic(bool) service_unavailable;
static xpc_connection_t TestConnection(const char *name, dispatch_queue_t queue, uint64_t flags)
{
    assert(strcmp(name, SOUNDOCK_CONTROL_SERVICE_NAME) == 0);
    assert(flags == XPC_CONNECTION_MACH_SERVICE_PRIVILEGED);
    atomic_fetch_add(&hub_connection_count, 1u);
    xpc_connection_t connection = atomic_load(&service_unavailable)
        ? xpc_connection_create_mach_service("com.kskwtnk.soundock.tests.absent-service", queue, flags)
        : xpc_connection_create_from_endpoint(endpoint);
    xpc_connection_set_target_queue(connection, queue);
#ifdef SOUNDOCK_TEST_TSAN_DISPATCH_XPC
    pthread_mutex_lock(&connection_mutex);
    assert(connection_count < sizeof(connection_queues) / sizeof(connection_queues[0]));
    connection_queues[connection_count].connection = connection;
    connection_queues[connection_count++].queue = queue;
    pthread_mutex_unlock(&connection_mutex);
#endif
    return connection;
}
#ifdef SOUNDOCK_TEST_TSAN_DISPATCH_XPC
static void TestClientHandler(xpc_connection_t connection, xpc_handler_t handler)
{
    dispatch_queue_t queue = NULL;
    pthread_mutex_lock(&connection_mutex);
    for (size_t i = connection_count; i > 0u; --i)
        if (connection_queues[i - 1u].connection == connection)
        {
            queue = connection_queues[i - 1u].queue;
            break;
        }
    pthread_mutex_unlock(&connection_mutex);
    assert(queue);
    xpc_connection_set_event_handler(connection, ^(xpc_object_t event) {
        xpc_object_t retained = xpc_retain(event);
        // XPC sends happen on the helper queue. Model that send/receive
        // ordering for TSan, which does not instrument the XPC transport.
        // Later helper operations still run concurrently with the client.
        dispatch_sync(helper_queue, ^{});
        dispatch_async(queue, ^{
            handler(retained);
            xpc_release(retained);
        });
    });
}
#define xpc_connection_set_event_handler TestClientHandler
#endif
#define xpc_connection_create_mach_service TestConnection
#include "../Sources/App/SoundockAppRingClient.c"
#include "../Sources/Driver/SoundockDriverControlClient.c"
#undef xpc_connection_create_mach_service
#ifdef SOUNDOCK_TEST_TSAN_DISPATCH_XPC
#undef xpc_connection_set_event_handler
#endif

#ifndef SOUNDOCK_CONTROL_MULTI_LIBRARY
static SoundockDriverControlClient drivers[3];
#endif

static void WaitManifest(SoundockAppRingClient *client, size_t expected)
{
    for (unsigned attempt = 0; attempt < 12000u; ++attempt)
    {
        uint64_t devices[4] = {0};
        size_t count = 0;
        if (SoundockAppRingClientCopyDeviceManifest(client, devices, 4u, &count) &&
            count == expected)
        {
            for (size_t i = 0u; i < count; ++i)
                assert(devices[i] == i + 1u);
            return;
        }
        usleep(1000u);
    }
    fprintf(stderr, "timed out waiting for manifest of %zu devices\n", expected);
    exit(EXIT_FAILURE);
}

static uint64_t WaitTopology(SoundockAppRingClient *const *apps, size_t count,
                             uint64_t old_generation, const uint32_t *expected)
{
    for (unsigned attempt = 0; attempt < 12000u; ++attempt)
    {
        SoundockConsumerSnapshot snapshots[4];
        uint64_t generation = 0u;
        if (SoundockAppRingClientCopyTopology(apps, count, snapshots, &generation) &&
            generation != old_generation)
        {
            bool matches = true;
            for (size_t i = 0u; i < count; ++i)
                if (snapshots[i].count != expected[i])
                    matches = false;
            if (matches)
                return generation;
        }
        usleep(1000u);
    }
    fprintf(stderr, "timed out waiting for coherent %zu-device topology (previous %llu)\n",
            count, (unsigned long long)old_generation);
    dispatch_sync(helper_queue, ^{
        fprintf(stderr, "helper devices %zu app %d driver %d generation %llu\n",
                gDeviceCount, gApp != NULL, gDriver != NULL, (unsigned long long)gGeneration);
        for (size_t i = 0u; i < gDeviceCount; ++i)
            fprintf(stderr, "device %zu registered %d roster %d revision %llu\n",
                    i + 1u, gDevices[i].registered, gDevices[i].roster_received,
                    (unsigned long long)gDevices[i].consumers.revision);
    });
    dispatch_sync(apps[0]->control_queue, ^{
        fprintf(stderr, "app manifest %zu\n", gAppDeviceCount);
        for (size_t i = 0u; i < count; ++i)
        {
            SoundockRouteBank *bank = apps[i]->routes.bank;
            fprintf(stderr, "app %llu state %u bank %d valid %d generation %llu expected clients %u\n",
                    (unsigned long long)apps[i]->device, atomic_load(&apps[i]->state),
                    bank != NULL, bank ? atomic_load(&bank->valid) != 0u : 0,
                    bank ? (unsigned long long)bank->snapshot.generation : 0u, expected[i]);
        }
    });
    exit(EXIT_FAILURE);
}

#ifndef SOUNDOCK_CONTROL_MULTI_LIBRARY
static void WaitDriverMapping(SoundockDriverControlClient *driver, uint64_t generation)
{
    for (unsigned attempt = 0; attempt < 5000u; ++attempt)
    {
        __block bool ready = false;
        dispatch_sync(driver->control_queue, ^{
            SoundockRouteBank *bank = driver->routes.bank;
            ready = bank && atomic_load_explicit(&bank->valid, memory_order_acquire) &&
                    bank->snapshot.generation == generation;
        });
        if (ready)
            return;
        usleep(1000u);
    }
    fprintf(stderr, "timed out waiting for driver mapping\n");
    exit(EXIT_FAILURE);
}

static void WaitAppState(SoundockAppRingClient *app, SoundockAppRingClientState state)
{
    for (unsigned i = 0; i < 5000u; ++i)
    {
        if (SoundockAppRingClientGetState(app) == state)
            return;
        usleep(1000u);
    }
    assert(!"app state timeout");
}

static void WaitDriverRetry(SoundockDriverControlClient *driver)
{
    for (unsigned i = 0; i < 5000u; ++i)
    {
        __block bool waiting;
        dispatch_sync(driver->control_queue, ^{
            waiting = !driver->connection && driver->retry_delay_seconds > 1u;
        });
        if (waiting)
            return;
        usleep(1000u);
    }
    assert(!"driver retry timeout");
}

static void WaitClosed(SoundockRouteView *view)
{
    for (unsigned i = 0; i < 5000u; ++i)
    {
        if (atomic_load_explicit(&view->gate, memory_order_acquire) & SOUNDOCK_GATE_CLOSED)
            return;
        usleep(1000u);
    }
    assert(!"mapping did not close");
}

static void TestStopDrain(SoundockRouteView *view, dispatch_block_t stop)
{
    assert(SoundockRouteEnter(view));
    SoundockRouteBank *bank = view->bank;
    assert(bank);
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        stop();
        dispatch_semaphore_signal(done);
    });
    WaitClosed(view);
    assert(dispatch_semaphore_wait(done, DISPATCH_TIME_NOW) != 0);
    // Stop has reached Close but cannot unmap this admitted callback's bank.
    assert(bank->magic == SOUNDOCK_ROUTE_MAGIC);
    SoundockRouteLeave(view);
    assert(dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC)) == 0);
    assert(!view->bank);
    dispatch_release(done);
}

static uint64_t TestRevocationDrain(SoundockAppRingClient **apps, uint64_t generation)
{
    struct TestMapping
    {
        void *address;
        size_t size;
    } mappings[2] = {0};
    struct TestMapping *old = mappings;
    dispatch_sync(helper_queue, ^{
        for (unsigned i = 0; i < 2u; ++i)
            assert((old[i].size = xpc_shmem_map(gDevices[i].memory, &old[i].address)) > 0u);
    });
    SoundockConsumerSnapshot snapshots[2];
    uint64_t copied = 99u;
    SoundockAppRingClient *duplicate[] = {apps[0], apps[0]};
    assert(!SoundockAppRingClientCopyTopology(NULL, 2u, snapshots, &copied));
    assert(copied == 0u && snapshots[0].generation == 0u);
    assert(!SoundockAppRingClientCopyTopology(duplicate, 2u, snapshots, &copied));
    // Emulate a delayed peer without mutating metadata in the shared bank.
    SoundockAppRingClient *delayed = apps[1];
    dispatch_sync(delayed->control_queue, ^{
        SoundockConsumerSnapshot snapshot = delayed->routes.bank->snapshot;
        ++snapshot.generation;
        const size_t size = delayed->routes.size;
        void *bank = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_ANON | MAP_SHARED, -1, 0);
        assert(bank != MAP_FAILED && SoundockRouteBankInitialize(bank, size, snapshot));
        SoundockAppRingClientRevoke(delayed);
        delayed->routes.bank = bank;
        delayed->routes.size = size;
        SoundockRouteOpen(&delayed->routes);
    });
    assert(!SoundockAppRingClientCopyTopology(apps, 2u, snapshots, &copied));
    assert(copied == 0u && snapshots[0].generation == 0u && snapshots[1].generation == 0u);
    dispatch_sync(delayed->control_queue, ^{
        // A configuration revoked before mapping must preserve the manifest
        // and wait for the next generation, rather than fail the session.
        SoundockRouteBank *bank = delayed->routes.bank;
        atomic_store_explicit(&bank->valid, 0u, memory_order_release);
        xpc_object_t memory = xpc_shmem_create(bank, delayed->routes.size);
        xpc_object_t message = xpc_dictionary_create(NULL, NULL, 0u);
        xpc_dictionary_set_string(message, SOUNDOCK_CONTROL_KEY_COMMAND, SOUNDOCK_CONTROL_COMMAND_CONFIGURE);
        xpc_dictionary_set_uint64(message, SOUNDOCK_CONTROL_KEY_VERSION, SOUNDOCK_CONTROL_PROTOCOL_VERSION);
        xpc_dictionary_set_uint64(message, SOUNDOCK_CONTROL_KEY_DEVICE, delayed->device);
        xpc_dictionary_set_uint64(message, SOUNDOCK_CONTROL_KEY_GENERATION, bank->snapshot.generation);
        xpc_dictionary_set_value(message, SOUNDOCK_CONTROL_KEY_ROUTES, memory);
        SoundockAppRingClientHandleEvent(delayed, message);
        assert(atomic_load(&delayed->state) == kSoundockAppRingClientConnecting && gAppDeviceCount == 2u);
        xpc_release(message);
        xpc_release(memory);
    });
    SoundockRouteView *view = &drivers[0].routes;
    assert(SoundockRouteEnter(view));
    assert(SoundockAppRingClientRequestGenerationReset(apps[0]));
    WaitClosed(view);
    for (unsigned i = 0; i < 2u; ++i)
        assert(!atomic_load_explicit(&((SoundockRouteBank *)old[i].address)->valid, memory_order_acquire));
    assert(view->bank && view->bank->snapshot.generation == generation);
    SoundockRouteLeave(view);
    uint64_t next = WaitTopology(apps, 2u, generation, (uint32_t[]){1u, 1u});
    WaitDriverMapping(&drivers[0], next);
    WaitDriverMapping(&drivers[1], next);
    for (unsigned i = 0; i < 2u; ++i)
        assert(munmap(old[i].address, old[i].size) == 0);
    return next;
}

static void TestRejectedRoster(void)
{
    // Only malformed requests are injected. Valid configurations and mappings
    // throughout this suite are generated by the production helper over XPC.
    dispatch_sync(helper_queue, ^{
        const uint64_t generation = gGeneration;
        SoundockConsumerSnapshot roster = {
            .revision = gDevices[1].consumers.revision + 1u,
            .count = 1u, .clients = {{200u, -1, 1u}}};
        xpc_object_t message = xpc_dictionary_create(NULL, NULL, 0u);
        xpc_dictionary_set_string(message, SOUNDOCK_CONTROL_KEY_COMMAND, SOUNDOCK_CONTROL_COMMAND_CONSUMERS);
        xpc_dictionary_set_uint64(message, SOUNDOCK_CONTROL_KEY_VERSION, SOUNDOCK_CONTROL_PROTOCOL_VERSION);
        xpc_dictionary_set_uint64(message, SOUNDOCK_CONTROL_KEY_DEVICE, 2u);
        xpc_dictionary_set_data(message, SOUNDOCK_CONTROL_KEY_CONSUMERS, &roster, sizeof(roster));
        SoundockHandleMessage(gDriver, message);
        assert(gGeneration == generation && gDevices[0].bank && gDevices[1].bank);
        for (unsigned i = 0; i < 2u; ++i)
            assert(atomic_load_explicit(&((SoundockRouteBank *)gDevices[i].bank)->valid, memory_order_acquire));
        xpc_release(message);
    });
}

static uint64_t TestRejectedManifest(SoundockAppRingClient **apps, uint64_t generation)
{
    const uint64_t invalid[] = {2u, 1u};
    xpc_object_t message = xpc_dictionary_create(NULL, NULL, 0u);
    xpc_dictionary_set_string(message, SOUNDOCK_CONTROL_KEY_COMMAND, SOUNDOCK_CONTROL_COMMAND_TOPOLOGY);
    xpc_dictionary_set_uint64(message, SOUNDOCK_CONTROL_KEY_VERSION, SOUNDOCK_CONTROL_PROTOCOL_VERSION);
    xpc_dictionary_set_data(message, SOUNDOCK_CONTROL_KEY_DEVICES, invalid, sizeof(invalid));
    dispatch_sync(apps[0]->control_queue, ^{
        SoundockAppRingClientHandleEvent(apps[0], message);
    });
    assert(SoundockAppRingClientGetState(apps[0]) == kSoundockAppRingClientFailed);
    assert(SoundockAppRingClientGetState(apps[1]) == kSoundockAppRingClientFailed);
    size_t count = 99u;
    assert(!SoundockAppRingClientCopyDeviceManifest(apps[0], NULL, 0u, &count) && count == 0u);
    assert(SoundockAppRingClientStart(apps[0]));
    uint64_t next = WaitTopology(apps, 2u, generation, (uint32_t[]){1u, 1u});
    xpc_dictionary_set_uint64(message, SOUNDOCK_CONTROL_KEY_DEVICE, 1u);
    dispatch_sync(helper_queue, ^{
        SoundockHandleMessage(gDriver, message);
        assert(gDriverRejected && !gDevices[0].bank && !gDevices[1].bank);
        SoundockRebuildAll();
        assert(!gDevices[0].bank && !gDevices[1].bank);
    });
    xpc_release(message);
    return WaitTopology(apps, 2u, next, (uint32_t[]){1u, 1u});
}

static void TestStopDuringRetry(void)
{
    const uint64_t primary = 1u;
    SoundockDriverControlClient *client = calloc(1u, sizeof(*client));
    atomic_store(&service_unavailable, true);
    assert(client && SoundockDriverControlClientStartWithManifest(client, primary, &primary, 1u));
    WaitDriverRetry(client);
    SoundockDriverControlClientStop(client);
    free(client);
    const unsigned lookups = atomic_load(&hub_connection_count);
    dispatch_semaphore_t settled = dispatch_semaphore_create(0);
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 2 * NSEC_PER_SEC), helper_queue, ^{
        dispatch_semaphore_signal(settled);
    });
    assert(dispatch_semaphore_wait(settled, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC)) == 0);
    assert(atomic_load(&hub_connection_count) == lookups);
    dispatch_release(settled);
    atomic_store(&service_unavailable, false);
    // Exercise immediate free with hub events in flight after a manifest update.
    for (unsigned i = 0; i < 20u; ++i)
    {
        client = calloc(1u, sizeof(*client));
        assert(client && SoundockDriverControlClientStartWithManifest(client, primary, &primary, 1u));
        assert(SoundockDriverControlClientUpdateManifest(client, (uint64_t[]){1u, 2u}, 2u));
        SoundockDriverControlClientStop(client);
        free(client);
    }
}

int main(void)
{
    helper_queue = dispatch_queue_create("soundock.helper.multi-test", DISPATCH_QUEUE_SERIAL);
    xpc_connection_t listener = xpc_connection_create(NULL, helper_queue);
    xpc_connection_set_event_handler(listener, ^(xpc_object_t event) {
        if (xpc_get_type(event) == XPC_TYPE_CONNECTION)
            SoundockAcceptConnection((xpc_connection_t)event);
    });
    xpc_connection_activate(listener);
    endpoint = xpc_endpoint_create(listener);

    SoundockAppRingClient *apps[] = {
        SoundockAppRingClientCreateForDevice(1u),
        SoundockAppRingClientCreateForDevice(2u),
        NULL
    };
    assert(!SoundockAppRingClientCreateForDevice(0u));
    atomic_store(&service_unavailable, true);
    assert(apps[0] && apps[1] && SoundockAppRingClientStart(apps[0]));
    WaitAppState(apps[0], kSoundockAppRingClientFailed);
    atomic_store(&service_unavailable, false);
    assert(SoundockAppRingClientStart(apps[0]));
    WaitManifest(apps[0], 1u);
    const uint64_t manifest[] = {1u, 2u};
    SoundockDriverControlClient invalid = {0};
    assert(!SoundockDriverControlClientStartWithManifest(&invalid, 1u, (uint64_t[]){2u, 1u}, 2u));
    assert(!SoundockDriverControlClientStartWithManifest(&invalid, 2u, (uint64_t[]){1u, 3u}, 2u));
    const unsigned app_lookups = atomic_load(&hub_connection_count);
    atomic_store(&service_unavailable, true);
    assert(SoundockDriverControlClientStartWithManifest(&drivers[0], 1u, manifest, 2u));
    WaitDriverRetry(&drivers[0]);
    atomic_store(&service_unavailable, false);
    // Device 2 does not exist as a peer yet. The list must still arrive, and
    // no incomplete topology may be accepted.
    WaitManifest(apps[0], 2u);
    size_t required = 0u;
    assert(!SoundockAppRingClientCopyDeviceManifest(apps[0], NULL, 0u, &required) && required == 2u);
    SoundockConsumerSnapshot incomplete[2];
    uint64_t ignored = 0u;
    assert(!SoundockAppRingClientCopyTopology(apps, 2u, incomplete, &ignored));
    assert(SoundockAppRingClientStart(apps[1]));
    assert(SoundockDriverControlClientStartWithManifest(&drivers[1], 2u, manifest, 2u));
    WaitManifest(apps[1], 2u);
    uint64_t generation = WaitTopology(apps, 2u, 0u, (uint32_t[]){0u, 0u});
    // One failed driver lookup and one successful shared connection. Adding
    // device 2 does not create another transport connection.
    assert(atomic_load(&hub_connection_count) == app_lookups + 2u);

    const int32_t pid = (int32_t)getpid();
    for (unsigned i = 0; i < 2u; ++i)
    {
        SoundockDriverControlClientAdd(&drivers[i], 100u, pid);
        SoundockDriverControlClientDeviceStarted(&drivers[i]);
        SoundockDriverControlClientIO(&drivers[i], 100u, true);
    }
    generation = WaitTopology(apps, 2u, generation, (uint32_t[]){1u, 1u});
    WaitDriverMapping(&drivers[0], generation);
    WaitDriverMapping(&drivers[1], generation);
    const float first[4] = {0.25f, -0.25f, 0.25f, -0.25f};
    const float second[4] = {-0.5f, 0.5f, -0.5f, 0.5f};
    assert(SoundockAppRingClientWriteCommon(apps[0], generation, first, 2u) == 2u);
    assert(SoundockAppRingClientWriteCommon(apps[1], generation, second, 2u) == 2u);
    SoundockRouteCycleCache caches[2];
    float output[4];
    for (unsigned i = 0; i < 2u; ++i)
    {
        SoundockRouteCycleCacheInit(&caches[i]);
        assert(SoundockRouteReadCommonCycle(
            &drivers[i].routes, &caches[i], 100u, 1u, output, 2u) == 2u);
        assert(memcmp(output, i == 0u ? first : second, sizeof(output)) == 0);
    }

    // HAL registers each process on both devices, even if it only starts one.
    // An idle registration on device 1 must not make its revision disagree
    // with the helper when a device 2 change rebuilds every bank.
    SoundockDriverControlClientAdd(&drivers[0], 101u, pid);
    SoundockDriverControlClientAdd(&drivers[1], 101u, pid);
    SoundockDriverControlClientObserveProcessInput(&drivers[1], 101u);
    generation = WaitTopology(apps, 2u, generation, (uint32_t[]){1u, 2u});
    WaitDriverMapping(&drivers[0], generation);
    WaitDriverMapping(&drivers[1], generation);
    assert(SoundockAppRingClientWriteCommon(apps[0], generation, first, 2u) == 2u);
    assert(SoundockRouteReadCommonCycle(
        &drivers[0].routes, &caches[0], 100u, 2u, output, 2u) == 2u);
    assert(memcmp(output, first, sizeof(output)) == 0);
    // A later explicit StartIO balances the activation observed from RT.
    SoundockDriverControlClientIO(&drivers[1], 101u, true);
    SoundockDriverControlClientIO(&drivers[1], 101u, false);
    generation = WaitTopology(apps, 2u, generation, (uint32_t[]){1u, 1u});

    generation = TestRevocationDrain(apps, generation);
    TestRejectedRoster();
    dispatch_sync(drivers[0].control_queue, ^{
        xpc_object_t message = xpc_dictionary_create(NULL, NULL, 0u);
        xpc_dictionary_set_uint64(message, SOUNDOCK_CONTROL_KEY_VERSION, SOUNDOCK_CONTROL_PROTOCOL_VERSION);
        xpc_dictionary_set_uint64(message, SOUNDOCK_CONTROL_KEY_DEVICE, 2u);
        SoundockDriverControlClientConfigure(&drivers[0], message);
        assert(!drivers[0].routes.bank);
        xpc_release(message);
    });
    __block xpc_connection_t stale_driver;
    dispatch_sync(helper_queue, ^{ stale_driver = xpc_retain(gDriver); });
    SoundockControlHubSync(&gDriverControlHub, ^{
        SoundockControlHubResetLocked(&gDriverControlHub);
    });
    const uint64_t reconnected = WaitTopology(apps, 2u, generation, (uint32_t[]){1u, 1u});
    assert(SoundockAppRingClientWriteCommon(apps[0], generation, first, 2u) == 0u);
    generation = reconnected;
    dispatch_sync(helper_queue, ^{
        const uint64_t current = gGeneration;
        SoundockHandleMessage(stale_driver, (xpc_object_t)XPC_ERROR_CONNECTION_INVALID);
        assert(gGeneration == current && gDevices[0].bank);
        xpc_release(stale_driver);
    });
    generation = TestRejectedManifest(apps, generation);

    SoundockDriverControlClientDeviceStopped(&drivers[1], 100u);
    const uint64_t next = WaitTopology(apps, 2u, generation, (uint32_t[]){1u, 0u});
    assert(next != generation);
    assert(SoundockAppRingClientWriteCommon(apps[0], generation, first, 2u) == 0u);

    // Grow the manifest while device 1 is active, without resetting its
    // registry or racing its callback atomics. A partial manifest never opens
    // a bank, and an invalid update does not disturb the running topology.
    generation = next;
    WaitDriverMapping(&drivers[0], generation);
    assert(!SoundockDriverControlClientUpdateManifest(&drivers[0], (uint64_t[]){2u, 1u}, 2u));
    assert(SoundockAppRingClientHasGeneration(apps[0], generation));
    assert(SoundockDriverControlClientUpdateManifest(&drivers[0], manifest, 2u)); // no-op
    const uint64_t expanded[] = {1u, 2u, 3u};
    const unsigned connections_before_add = atomic_load(&hub_connection_count);
    assert(SoundockDriverControlClientUpdateManifest(&drivers[0], expanded, 3u));
    WaitManifest(apps[0], 3u);
    assert(SoundockAppRingClientWriteCommon(apps[0], generation, first, 2u) == 0u);
    apps[2] = SoundockAppRingClientCreateForDevice(3u);
    assert(apps[2] && SoundockAppRingClientStart(apps[2]));
    assert(SoundockDriverControlClientStartWithManifest(&drivers[2], 3u, expanded, 3u));
    generation = WaitTopology(apps, 3u, generation, (uint32_t[]){1u, 0u, 0u});
    assert(atomic_load(&hub_connection_count) == connections_before_add);
    SoundockDriverControlClientAdd(&drivers[2], 100u, pid);
    SoundockDriverControlClientDeviceStarted(&drivers[2]);
    SoundockDriverControlClientIO(&drivers[2], 100u, true);
    generation = WaitTopology(apps, 3u, generation, (uint32_t[]){1u, 0u, 1u});
    WaitDriverMapping(&drivers[2], generation);
    assert(SoundockAppRingClientWriteCommon(apps[2], generation, second, 2u) == 2u);
    SoundockRouteCycleCache thirdCache;
    SoundockRouteCycleCacheInit(&thirdCache);
    assert(SoundockRouteReadCommonCycle(
        &drivers[2].routes, &thirdCache, 100u, 2u, output, 2u) == 2u);
    assert(memcmp(output, second, sizeof(output)) == 0);

    // Shrink/reconnect also closes the removed app endpoint before the helper
    // publishes the new topology.
    SoundockDriverControlClientStop(&drivers[2]);
    assert(SoundockDriverControlClientUpdateManifest(&drivers[0], manifest, 2u));
    WaitManifest(apps[0], 2u);
    SoundockAppRingClientDestroy(apps[2]);
    apps[2] = NULL;
    generation = WaitTopology(apps, 2u, generation, (uint32_t[]){1u, 0u});
    assert(generation != 0u);

    SoundockAppRingClient *primary_app = apps[0];
    TestStopDrain(&primary_app->routes, ^{ SoundockAppRingClientStop(primary_app); });
    assert(SoundockAppRingClientStart(apps[0]));
    generation = WaitTopology(apps, 2u, generation, (uint32_t[]){1u, 0u});
    WaitDriverMapping(&drivers[1], generation);
    TestStopDrain(&drivers[1].routes, ^{ SoundockDriverControlClientStop(&drivers[1]); });
    assert(SoundockDriverControlClientStartWithManifest(&drivers[1], 2u, manifest, 2u));
    (void)WaitTopology(apps, 2u, generation, (uint32_t[]){1u, 0u});

    SoundockAppRingClientDestroy(apps[1]);
    SoundockAppRingClientDestroy(apps[0]);
    SoundockDriverControlClientStop(&drivers[1]);
    SoundockDriverControlClientStop(&drivers[0]);
    TestStopDuringRetry();
    xpc_connection_cancel(listener);
    xpc_release(endpoint);
    xpc_release(listener);
    puts("Multi-device XPC discovery, coherent banks, isolated PCM and reconfiguration passed");
    return 0;
}
#endif
