#include "SoundockAppRingClient.h"
#include "SoundockControlProtocol.h"
#include <dispatch/dispatch.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <xpc/xpc.h>
struct SoundockAppRingClient
{
    xpc_connection_t connection;
    dispatch_queue_t control_queue;
    dispatch_group_t cancelled;
    uint64_t last_generation;
    uint64_t device;
    uint64_t *device_manifest;
    size_t device_count;
    uint64_t *announced_manifest;
    size_t announced_count;
    SoundockRouteView routes;
    _Atomic(uint32_t) state;
};
static void SoundockAppRingClientSendHello(xpc_connection_t c, uint64_t device)
{
    xpc_object_t m = xpc_dictionary_create(NULL, NULL, 0);
    xpc_dictionary_set_string(m, SOUNDOCK_CONTROL_KEY_COMMAND, SOUNDOCK_CONTROL_COMMAND_HELLO);
    xpc_dictionary_set_string(m, SOUNDOCK_CONTROL_KEY_ROLE, SOUNDOCK_CONTROL_ROLE_APP);
    xpc_dictionary_set_uint64(m, SOUNDOCK_CONTROL_KEY_VERSION, SOUNDOCK_CONTROL_PROTOCOL_VERSION);
    xpc_dictionary_set_uint64(m, SOUNDOCK_CONTROL_KEY_DEVICE, device);
    xpc_connection_send_message(c, m);
    xpc_release(m);
}
static void SoundockAppRingClientRevoke(SoundockAppRingClient *c)
{
    SoundockRouteClose(&c->routes);
    if (c->routes.bank)
        munmap(c->routes.bank, c->routes.size);
    c->routes.bank = NULL;
    c->routes.size = 0;
    free(c->device_manifest);
    c->device_manifest = NULL;
    c->device_count = 0u;
}

static void SoundockAppRingClientClearAnnouncement(SoundockAppRingClient *c)
{
    free(c->announced_manifest);
    c->announced_manifest = NULL;
    c->announced_count = 0u;
}

// The message data may be unaligned. Validate a sorted, nonempty list before
// replacing the last announcement. It may legitimately omit this connection's
// device when that device has just been removed.
static bool SoundockAppRingClientAnnounce(SoundockAppRingClient *c, xpc_object_t m)
{
    if (xpc_dictionary_get_uint64(m, SOUNDOCK_CONTROL_KEY_VERSION) !=
            SOUNDOCK_CONTROL_PROTOCOL_VERSION ||
        xpc_dictionary_get_uint64(m, SOUNDOCK_CONTROL_KEY_DEVICE) != c->device)
        return false;
    size_t size = 0u;
    const void *data = xpc_dictionary_get_data(m, SOUNDOCK_CONTROL_KEY_DEVICES, &size);
    if (!data || !size || size % sizeof(uint64_t))
        return false;
    const size_t count = size / sizeof(uint64_t);
    uint64_t previous = 0u;
    for (size_t i = 0u; i < count; ++i)
    {
        uint64_t value;
        memcpy(&value, (const char *)data + i * sizeof(value), sizeof(value));
        if (!value || (i && value <= previous))
            return false;
        previous = value;
    }
    if (c->announced_count == count &&
        memcmp(c->announced_manifest, data, size) == 0)
        return true;
    uint64_t *copy = malloc(size);
    if (!copy)
        return false;
    memcpy(copy, data, size);
    // Do not retain a bank from a different device list while the owner opens
    // or closes the corresponding per-device connections.
    if (c->routes.bank &&
        (c->device_count != count || memcmp(c->device_manifest, data, size) != 0))
    {
        SoundockAppRingClientRevoke(c);
        atomic_store(&c->state, kSoundockAppRingClientConnecting);
    }
    SoundockAppRingClientClearAnnouncement(c);
    c->announced_manifest = copy;
    c->announced_count = count;
    return true;
}

static void SoundockAppRingClientConfigure(SoundockAppRingClient *c, xpc_object_t m)
{
    uint64_t announced = xpc_dictionary_get_uint64(m, SOUNDOCK_CONTROL_KEY_GENERATION);
    if (xpc_dictionary_get_uint64(m, SOUNDOCK_CONTROL_KEY_VERSION) !=
            SOUNDOCK_CONTROL_PROTOCOL_VERSION ||
        xpc_dictionary_get_uint64(m, SOUNDOCK_CONTROL_KEY_DEVICE) != c->device)
    {
        SoundockAppRingClientRevoke(c);
        atomic_store(&c->state, kSoundockAppRingClientFailed);
        return;
    }
    if (announced && announced <= c->last_generation)
        return;
    SoundockAppRingClientRevoke(c);
    atomic_store(&c->state, kSoundockAppRingClientFailed);
    if (!SoundockAppRingClientAnnounce(c, m))
    {
        SoundockAppRingClientClearAnnouncement(c);
        return;
    }
    size_t manifest_size = 0u;
    const void *manifest = xpc_dictionary_get_data(m, SOUNDOCK_CONTROL_KEY_DEVICES,
                                                    &manifest_size);
    if (!manifest || !manifest_size || manifest_size % sizeof(uint64_t))
        return;
    const size_t count = manifest_size / sizeof(uint64_t);
    bool found = false;
    uint64_t previous = 0u;
    for (size_t i = 0u; i < count; ++i)
    {
        uint64_t value;
        memcpy(&value, (const char *)manifest + i * sizeof(value), sizeof(value));
        if (!value || (i && value <= previous))
            return;
        if (value == c->device)
            found = true;
        previous = value;
    }
    if (!found)
        return;
    xpc_object_t memory = xpc_dictionary_get_value(m, SOUNDOCK_CONTROL_KEY_ROUTES);
    if (!memory || xpc_get_type(memory) != XPC_TYPE_SHMEM)
        return;
    void *address = NULL;
    size_t size = xpc_shmem_map(memory, &address);
    if (!SoundockRouteBankValidate(address, size, announced) ||
        size != xpc_dictionary_get_uint64(m, SOUNDOCK_CONTROL_KEY_MAPPED_SIZE) ||
        ((SoundockRouteBank *)address)->snapshot.revision !=
            xpc_dictionary_get_uint64(m, SOUNDOCK_CONTROL_KEY_REVISION))
    {
        if (address)
            munmap(address, size);
        return;
    }
    uint64_t *device_manifest = malloc(manifest_size);
    if (!device_manifest)
    {
        munmap(address, size);
        return;
    }
    memcpy(device_manifest, manifest, manifest_size);
    c->device_manifest = device_manifest;
    c->device_count = count;
    c->last_generation = announced;
    c->routes.bank = address;
    c->routes.size = size;
    SoundockRouteOpen(&c->routes);
    atomic_store(&c->state, kSoundockAppRingClientConnected);
}
static void SoundockAppRingClientHandleEvent(SoundockAppRingClient *c, xpc_object_t m)
{
    if (xpc_get_type(m) == XPC_TYPE_ERROR)
    {
        SoundockAppRingClientRevoke(c);
        SoundockAppRingClientClearAnnouncement(c);
        atomic_store(&c->state, kSoundockAppRingClientFailed);
        return;
    }
    if (xpc_get_type(m) != XPC_TYPE_DICTIONARY)
        return;
    if (xpc_dictionary_get_string(m, SOUNDOCK_CONTROL_KEY_ERROR) != NULL)
    {
        SoundockAppRingClientRevoke(c);
        SoundockAppRingClientClearAnnouncement(c);
        atomic_store(&c->state, kSoundockAppRingClientFailed);
        return;
    }
    const char *cmd = xpc_dictionary_get_string(m, SOUNDOCK_CONTROL_KEY_COMMAND);
    if (!cmd)
        return;
    if (!strcmp(cmd, SOUNDOCK_CONTROL_COMMAND_TOPOLOGY))
    {
        if (!SoundockAppRingClientAnnounce(c, m))
        {
            SoundockAppRingClientRevoke(c);
            SoundockAppRingClientClearAnnouncement(c);
            atomic_store(&c->state, kSoundockAppRingClientFailed);
        }
    }
    else if (!strcmp(cmd, SOUNDOCK_CONTROL_COMMAND_CONFIGURE))
        SoundockAppRingClientConfigure(c, m);
    else if (!strcmp(cmd, SOUNDOCK_CONTROL_COMMAND_REVOKE))
    {
        SoundockAppRingClientRevoke(c);
        atomic_store(&c->state, kSoundockAppRingClientConnecting);
    }
}
SoundockAppRingClient *SoundockAppRingClientCreate(void)
{
    return SoundockAppRingClientCreateForDevice(SOUNDOCK_CONTROL_DEFAULT_DEVICE);
}
SoundockAppRingClient *SoundockAppRingClientCreateForDevice(uint64_t device)
{
    if (!device)
        return NULL;
    SoundockAppRingClient *c = calloc(1, sizeof(*c));
    if (!c)
        return NULL;
    c->device = device;
    SoundockRouteViewInit(&c->routes);
    atomic_init(&c->state, kSoundockAppRingClientStopped);
    c->cancelled = dispatch_group_create();
    c->control_queue =
        dispatch_queue_create("com.kskwtnk.soundock.app-control-client", DISPATCH_QUEUE_SERIAL);
    if (!c->cancelled || !c->control_queue)
    {
        if (c->cancelled)
            dispatch_release(c->cancelled);
        if (c->control_queue)
            dispatch_release(c->control_queue);
        free(c);
        return NULL;
    }
    return c;
}
uint64_t SoundockAppRingClientGetDeviceKey(const SoundockAppRingClient *c)
{
    return c ? c->device : 0u;
}
bool SoundockAppRingClientStart(SoundockAppRingClient *c)
{
    if (!c)
        return false;
    // Called by the UI's non-RT poll after failure. Stop drains old events first.
    if (c->connection)
        SoundockAppRingClientStop(c);
    dispatch_sync(c->control_queue, ^{
        xpc_connection_t connection =
            xpc_connection_create_mach_service(SOUNDOCK_CONTROL_SERVICE_NAME, c->control_queue,
                                               XPC_CONNECTION_MACH_SERVICE_PRIVILEGED);
        c->connection = connection;
        c->last_generation = 0;
        if (!connection)
        {
            atomic_store(&c->state, kSoundockAppRingClientFailed);
            return;
        }
        atomic_store(&c->state, kSoundockAppRingClientConnecting);
        dispatch_group_enter(c->cancelled);
        xpc_connection_set_event_handler(connection, ^(xpc_object_t m) {
            dispatch_assert_queue(c->control_queue);
            if (c->connection == connection)
                SoundockAppRingClientHandleEvent(c, m);
            if (m == XPC_ERROR_CONNECTION_INVALID)
                dispatch_group_leave(c->cancelled);
        });
        xpc_connection_activate(connection);
        SoundockAppRingClientSendHello(connection, c->device);
    });
    return c->connection != NULL;
}
bool SoundockAppRingClientRequestGenerationReset(SoundockAppRingClient *c)
{
    if (!c)
        return false;
    __block bool sent = false;
    dispatch_sync(c->control_queue, ^{
        // Immediately invalidate the backing bank, including the driver's view.
        if (c->routes.bank)
            atomic_store_explicit(&c->routes.bank->valid, 0, memory_order_release);
        SoundockAppRingClientRevoke(c);
        atomic_store(&c->state, kSoundockAppRingClientConnecting);
        if (c->connection)
        {
            xpc_object_t m = xpc_dictionary_create(NULL, NULL, 0);
            xpc_dictionary_set_string(m, SOUNDOCK_CONTROL_KEY_COMMAND,
                                      SOUNDOCK_CONTROL_COMMAND_RESET_GENERATION);
            xpc_connection_send_message(c->connection, m);
            xpc_release(m);
            sent = true;
        }
    });
    return sent;
}
bool SoundockAppRingClientRequestAddDevice(SoundockAppRingClient *c)
{
    if (!c || c->device != SOUNDOCK_CONTROL_DEFAULT_DEVICE)
        return false;
    __block bool sent = false;
    dispatch_sync(c->control_queue, ^{
        if (c->connection && atomic_load(&c->state) == kSoundockAppRingClientConnected)
        {
            xpc_object_t m = xpc_dictionary_create(NULL, NULL, 0);
            xpc_dictionary_set_string(m, SOUNDOCK_CONTROL_KEY_COMMAND,
                                      SOUNDOCK_CONTROL_COMMAND_ADD_DEVICE);
            xpc_dictionary_set_uint64(m, SOUNDOCK_CONTROL_KEY_VERSION,
                                      SOUNDOCK_CONTROL_PROTOCOL_VERSION);
            xpc_connection_send_message(c->connection, m);
            xpc_release(m);
            sent = true;
        }
    });
    return sent;
}
void SoundockAppRingClientStop(SoundockAppRingClient *c)
{
    if (!c)
        return;
    dispatch_sync(c->control_queue, ^{
        if (c->connection)
        {
            xpc_connection_t old = c->connection;
            c->connection = NULL;
            xpc_connection_cancel(old);
            xpc_release(old);
        }
        SoundockAppRingClientRevoke(c);
        SoundockAppRingClientClearAnnouncement(c);
        atomic_store(&c->state, kSoundockAppRingClientStopped);
    });
    // Drain cancellation callbacks before the owner may free the context.
    dispatch_group_wait(c->cancelled, DISPATCH_TIME_FOREVER);
}
void SoundockAppRingClientDestroy(SoundockAppRingClient *c)
{
    if (!c)
        return;
    SoundockAppRingClientStop(c);
    dispatch_release(c->control_queue);
    dispatch_release(c->cancelled);
    free(c);
}
bool SoundockAppRingClientCopyConsumers(SoundockAppRingClient *c, SoundockConsumerSnapshot *out)
{
    if (!c || !out)
        return false;
    __block bool ok = false;
    dispatch_sync(c->control_queue, ^{
        SoundockRouteBank *b = c->routes.bank;
        if (b && atomic_load_explicit(&b->valid, memory_order_acquire))
        {
            *out = b->snapshot;
            ok = true;
        }
    });
    return ok;
}

static bool SoundockAppRingClientCopyTopologyMember(
    SoundockAppRingClient *client, SoundockAppRingClient *const *clients,
    size_t count, SoundockConsumerSnapshot *out)
{
    __block bool ok = false;
    dispatch_sync(client->control_queue, ^{
        SoundockRouteBank *bank = client->routes.bank;
        if (!bank || !atomic_load_explicit(&bank->valid, memory_order_acquire) ||
            client->device_count != count || !client->device_manifest)
            return;
        for (size_t i = 0u; i < count; ++i)
        {
            bool found = false;
            for (size_t j = 0u; j < count; ++j)
                if (client->device_manifest[i] == clients[j]->device)
                    found = true;
            if (!found)
                return;
        }
        *out = bank->snapshot;
        ok = true;
    });
    return ok;
}

bool SoundockAppRingClientCopyTopology(
    SoundockAppRingClient *const *clients, size_t count,
    SoundockConsumerSnapshot *snapshots, uint64_t *generation)
{
    if (generation)
        *generation = 0u;
    if (count > SIZE_MAX / sizeof(*snapshots))
        return false;
    if (snapshots)
        memset(snapshots, 0, count * sizeof(*snapshots));
    if (!clients || !count || !snapshots || !generation)
        return false;
    for (size_t i = 0u; i < count; ++i)
    {
        if (!clients[i] || !clients[i]->device)
            goto fail;
        for (size_t j = 0u; j < i; ++j)
            if (clients[i]->device == clients[j]->device)
                goto fail;
    }
    uint64_t expected = 0u;
    for (size_t i = 0u; i < count; ++i)
    {
        if (!SoundockAppRingClientCopyTopologyMember(clients[i], clients, count, &snapshots[i]) ||
            !snapshots[i].generation)
            goto fail;
        if (!expected)
            expected = snapshots[i].generation;
        else if (snapshots[i].generation != expected)
            goto fail;
    }
    // A rebuild can happen while separate queues are being sampled. Recheck
    // all banks so an old first snapshot and new last snapshot cannot be used
    // as a complete topology.
    for (size_t i = 0u; i < count; ++i)
    {
        SoundockConsumerSnapshot current = {0};
        if (!SoundockAppRingClientCopyTopologyMember(clients[i], clients, count, &current) ||
            current.generation != expected ||
            current.revision != snapshots[i].revision ||
            current.count != snapshots[i].count ||
            memcmp(current.clients, snapshots[i].clients, sizeof(current.clients)) != 0)
            goto fail;
    }
    *generation = expected;
    return true;

fail:
    memset(snapshots, 0, count * sizeof(*snapshots));
    return false;
}

bool SoundockAppRingClientHasGeneration(SoundockAppRingClient *c, uint64_t generation)
{
    if (!c || !generation || !SoundockRouteEnter(&c->routes))
        return false;
    SoundockRouteBank *bank = c->routes.bank;
    const bool ready = bank && atomic_load_explicit(&bank->valid, memory_order_acquire) &&
        bank->snapshot.generation == generation && bank->snapshot.count > 0u;
    SoundockRouteLeave(&c->routes);
    return ready;
}

uint32_t SoundockAppRingClientWriteCommon(SoundockAppRingClient *c, uint64_t gen,
                                          const float *in, uint32_t n)
{
    return c ? SoundockRouteWriteCommon(&c->routes, gen, in, n) : 0;
}

SoundockAppRingClientState SoundockAppRingClientGetState(const SoundockAppRingClient *c)
{
    return c ? (SoundockAppRingClientState)atomic_load(&c->state) : kSoundockAppRingClientFailed;
}

bool SoundockAppRingClientCopyDeviceManifest(
    SoundockAppRingClient *c, uint64_t *devices, size_t capacity, size_t *count)
{
    if (!count)
        return false;
    *count = 0u;
    if (!c)
        return false;
    __block bool ok = false;
    dispatch_sync(c->control_queue, ^{
        *count = c->announced_count;
        if (!c->announced_count || !devices || capacity < c->announced_count)
            return;
        memcpy(devices, c->announced_manifest,
               c->announced_count * sizeof(*devices));
        ok = true;
    });
    return ok;
}

SoundockAppRingStats SoundockAppRingClientGetMixedStats(SoundockAppRingClient *c)
{
    SoundockAppRingStats s = {0};
    if (!c || !SoundockRouteEnter(&c->routes))
        return s;
    SoundockRouteBank *b = c->routes.bank;
    if (b && atomic_load_explicit(&b->valid, memory_order_acquire))
    {
        s.generation = b->snapshot.generation;
        for (unsigned i = 0; i < b->snapshot.count; i++)
        {
            SoundockRingHeader *h = SoundockRouteRing(b, i);
            s.fill_frames += SoundockRingFillFrames(h);
            s.underrun_frames += atomic_load(&h->consumer.underrun_frames);
            s.overrun_frames += atomic_load(&h->producer.overrun_frames);
            s.read_frame_index += atomic_load(&h->consumer.read_frame_index);
            s.write_frame_index += atomic_load(&h->producer.write_frame_index);
            s.discarded_frames += atomic_load(&h->consumer.discarded_frames);
        }
    }
    SoundockRouteLeave(&c->routes);
    return s;
}

uint32_t SoundockAppRingClientCopyClientStats(
    SoundockAppRingClient *c,
    SoundockAppClientRingStats *stats,
    uint32_t capacity)
{
    if (!c || !stats || capacity == 0u || !SoundockRouteEnter(&c->routes))
        return 0u;
    uint32_t count = 0u;
    SoundockRouteBank *b = c->routes.bank;
    if (b && atomic_load_explicit(&b->valid, memory_order_acquire))
    {
        count = b->snapshot.count < capacity ? b->snapshot.count : capacity;
        for (uint32_t i = 0u; i < count; ++i)
        {
            const SoundockConsumer consumer = b->snapshot.clients[i];
            SoundockRingHeader *h = SoundockRouteRing(b, i);
            stats[i].client_id = consumer.client_id;
            stats[i].pid = consumer.pid;
            stats[i].incarnation = consumer.incarnation;
            stats[i].ring.generation = b->snapshot.generation;
            stats[i].ring.fill_frames = SoundockRingFillFrames(h);
            stats[i].ring.underrun_frames = atomic_load_explicit(
                &h->consumer.underrun_frames, memory_order_relaxed);
            stats[i].ring.overrun_frames = atomic_load_explicit(
                &h->producer.overrun_frames, memory_order_relaxed);
            stats[i].ring.write_frame_index = atomic_load_explicit(
                &h->producer.write_frame_index, memory_order_relaxed);
            stats[i].ring.read_frame_index = atomic_load_explicit(
                &h->consumer.read_frame_index, memory_order_relaxed);
            stats[i].ring.discarded_frames = atomic_load_explicit(
                &h->consumer.discarded_frames, memory_order_relaxed);
        }
    }
    SoundockRouteLeave(&c->routes);
    return count;
}
