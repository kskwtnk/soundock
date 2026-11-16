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
static xpc_connection_t TestConnection(const char *name, dispatch_queue_t queue, uint64_t flags)
{
    (void)name;
    assert(flags == XPC_CONNECTION_MACH_SERVICE_PRIVILEGED);
    atomic_fetch_add(&hub_connection_count, 1u);
    xpc_connection_t connection = xpc_connection_create_from_endpoint(endpoint);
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
    assert(apps[0] && apps[1] && SoundockAppRingClientStart(apps[0]));
    WaitManifest(apps[0], 1u);
    const uint64_t manifest[] = {1u, 2u};
    assert(SoundockDriverControlClientStartWithManifest(&drivers[0], 1u, manifest, 2u));
    // Device 2 does not exist as a peer yet. The list must still arrive, and
    // no incomplete topology may be accepted.
    WaitManifest(apps[0], 2u);
    SoundockConsumerSnapshot incomplete[2];
    uint64_t ignored = 0u;
    assert(!SoundockAppRingClientCopyTopology(apps, 2u, incomplete, &ignored));
    assert(SoundockAppRingClientStart(apps[1]));
    assert(SoundockDriverControlClientStartWithManifest(&drivers[1], 2u, manifest, 2u));
    WaitManifest(apps[1], 2u);
    uint64_t generation = WaitTopology(apps, 2u, 0u, (uint32_t[]){0u, 0u});
    assert(atomic_load(&hub_connection_count) == 2u); // One connection per role.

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
    SoundockDriverControlClientIO(&drivers[1], 101u, true);
    generation = WaitTopology(apps, 2u, generation, (uint32_t[]){1u, 2u});
    WaitDriverMapping(&drivers[0], generation);
    WaitDriverMapping(&drivers[1], generation);
    assert(SoundockAppRingClientWriteCommon(apps[0], generation, first, 2u) == 2u);
    assert(SoundockRouteReadCommonCycle(
        &drivers[0].routes, &caches[0], 100u, 2u, output, 2u) == 2u);
    assert(memcmp(output, first, sizeof(output)) == 0);
    SoundockDriverControlClientIO(&drivers[1], 101u, false);
    generation = WaitTopology(apps, 2u, generation, (uint32_t[]){1u, 1u});

    SoundockControlHubSync(&gDriverControlHub, ^{
        SoundockControlHubResetLocked(&gDriverControlHub);
    });
    const uint64_t reconnected = WaitTopology(apps, 2u, generation, (uint32_t[]){1u, 1u});
    assert(SoundockAppRingClientWriteCommon(apps[0], generation, first, 2u) == 0u);
    generation = reconnected;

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

    SoundockAppRingClientDestroy(apps[1]);
    SoundockAppRingClientDestroy(apps[0]);
    SoundockDriverControlClientStop(&drivers[1]);
    SoundockDriverControlClientStop(&drivers[0]);
    xpc_connection_cancel(listener);
    xpc_release(endpoint);
    xpc_release(listener);
    puts("Multi-device XPC discovery, coherent banks, isolated PCM and reconfiguration passed");
    return 0;
}
#endif
