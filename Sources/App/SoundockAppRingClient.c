#include "SoundockAppRingClient.h"
#include "SoundockControlProtocol.h"
#include "SoundockControlHub.h"
#include <dispatch/dispatch.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <xpc/xpc.h>
struct SoundockAppRingClient
{
    xpc_connection_t connection;
    dispatch_queue_t control_queue;
    uint64_t last_generation;
    uint64_t device;
    SoundockRouteView routes;
    _Atomic(uint32_t) state;
};
static SoundockControlHub gAppControlHub;
static uint64_t gAppDevices[SOUNDOCK_MAX_INPUTS];
static size_t gAppDeviceCount;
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
}

static void SoundockAppRingClientClearAnnouncement(SoundockAppRingClient *c)
{
    (void)c;
    gAppDeviceCount = 0u;
}

// The message data may be unaligned. Validate a sorted, nonempty list before
// replacing the last announcement. It may legitimately omit this connection's
// device when that device has just been removed.
static bool SoundockAppRingClientAnnounce(SoundockAppRingClient *c, xpc_object_t m)
{
    const uint64_t device = xpc_dictionary_get_uint64(m, SOUNDOCK_CONTROL_KEY_DEVICE);
    if (xpc_dictionary_get_uint64(m, SOUNDOCK_CONTROL_KEY_VERSION) !=
            SOUNDOCK_CONTROL_PROTOCOL_VERSION ||
        (device && device != c->device))
        return false;
    size_t size = 0u;
    const void *data = xpc_dictionary_get_data(m, SOUNDOCK_CONTROL_KEY_DEVICES, &size);
    if (!data || !size || size % sizeof(uint64_t) ||
        size / sizeof(uint64_t) > SOUNDOCK_MAX_INPUTS)
        return false;
    const size_t count = size / sizeof(uint64_t);
    uint64_t previous = 0u;
    for (size_t i = 0u; i < count; ++i)
    {
        uint64_t value;
        memcpy(&value, (const char *)data + i * sizeof(value), sizeof(value));
        if (!value || value > SOUNDOCK_MAX_INPUTS || (i && value <= previous))
            return false;
        previous = value;
    }
    if (gAppDeviceCount == count && memcmp(gAppDevices, data, size) == 0)
        return true;
    // The list belongs to the connection, not to individual device clients.
    // Close every old bank before publishing a different list.
    for (size_t i = 0u; i < SOUNDOCK_MAX_INPUTS; ++i)
    {
        SoundockAppRingClient *client = gAppControlHub.slots[i].owner;
        if (client && client->routes.bank)
        {
            SoundockAppRingClientRevoke(client);
            atomic_store(&client->state, kSoundockAppRingClientConnecting);
        }
    }
    memcpy(gAppDevices, data, size);
    gAppDeviceCount = count;
    return true;
}

static bool SoundockAppRingClientConfigure(SoundockAppRingClient *c, xpc_object_t m)
{
    uint64_t announced = xpc_dictionary_get_uint64(m, SOUNDOCK_CONTROL_KEY_GENERATION);
    if (xpc_dictionary_get_uint64(m, SOUNDOCK_CONTROL_KEY_VERSION) !=
            SOUNDOCK_CONTROL_PROTOCOL_VERSION ||
        xpc_dictionary_get_uint64(m, SOUNDOCK_CONTROL_KEY_DEVICE) != c->device)
    {
        SoundockAppRingClientRevoke(c);
        atomic_store(&c->state, kSoundockAppRingClientFailed);
        return false;
    }
    if (announced && announced <= c->last_generation)
        return true;
    SoundockAppRingClientRevoke(c);
    atomic_store(&c->state, kSoundockAppRingClientConnecting);
    xpc_object_t memory = xpc_dictionary_get_value(m, SOUNDOCK_CONTROL_KEY_ROUTES);
    if (!memory || xpc_get_type(memory) != XPC_TYPE_SHMEM)
        return false;
    void *address = NULL;
    size_t size = xpc_shmem_map(memory, &address);
    if (!SoundockRouteBankValidate(address, size, announced) ||
        size != xpc_dictionary_get_uint64(m, SOUNDOCK_CONTROL_KEY_MAPPED_SIZE) ||
        ((SoundockRouteBank *)address)->snapshot.revision !=
            xpc_dictionary_get_uint64(m, SOUNDOCK_CONTROL_KEY_REVISION))
    {
        bool revoked = address && size >= sizeof(SoundockRouteBank) &&
            !atomic_load_explicit(&((SoundockRouteBank *)address)->valid, memory_order_acquire);
        if (address)
            munmap(address, size);
        return revoked;
    }
    size_t manifest_size = 0u;
    const void *manifest = xpc_dictionary_get_data(m, SOUNDOCK_CONTROL_KEY_DEVICES,
                                                    &manifest_size);
    bool found = false;
    for (size_t i = 0u; i < gAppDeviceCount; ++i)
        if (gAppDevices[i] == c->device)
            found = true;
    if (!found || !manifest || manifest_size != gAppDeviceCount * sizeof(*gAppDevices) ||
        memcmp(manifest, gAppDevices, manifest_size) != 0)
    {
        bool revoked = !atomic_load_explicit(&((SoundockRouteBank *)address)->valid,
                                             memory_order_acquire);
        munmap(address, size);
        return revoked;
    }
    c->last_generation = announced;
    c->routes.bank = address;
    c->routes.size = size;
    SoundockRouteOpen(&c->routes);
    atomic_store(&c->state, kSoundockAppRingClientConnected);
    return true;
}

static void SoundockAppRingClientFailSession(SoundockAppRingClient *origin)
{
    SoundockAppRingClientRevoke(origin);
    atomic_store(&origin->state, kSoundockAppRingClientFailed);
    for (size_t i = 0u; i < SOUNDOCK_MAX_INPUTS; ++i)
    {
        SoundockAppRingClient *client = gAppControlHub.slots[i].owner;
        if (client && client != origin)
        {
            SoundockAppRingClientRevoke(client);
            atomic_store(&client->state, kSoundockAppRingClientFailed);
        }
    }
    SoundockAppRingClientClearAnnouncement(origin);
}

static void SoundockAppRingClientHandleEvent(SoundockAppRingClient *c, xpc_object_t m)
{
    if (xpc_get_type(m) == XPC_TYPE_ERROR)
    {
        SoundockAppRingClientFailSession(c);
        return;
    }
    if (xpc_get_type(m) != XPC_TYPE_DICTIONARY)
        return;
    if (xpc_dictionary_get_string(m, SOUNDOCK_CONTROL_KEY_ERROR) != NULL)
    {
        SoundockAppRingClientFailSession(c);
        return;
    }
    const char *cmd = xpc_dictionary_get_string(m, SOUNDOCK_CONTROL_KEY_COMMAND);
    if (!cmd)
        return;
    if (!strcmp(cmd, SOUNDOCK_CONTROL_COMMAND_TOPOLOGY))
    {
        if (!SoundockAppRingClientAnnounce(c, m))
        {
            SoundockAppRingClientFailSession(c);
        }
    }
    else if (!strcmp(cmd, SOUNDOCK_CONTROL_COMMAND_CONFIGURE))
    {
        if (!SoundockAppRingClientConfigure(c, m))
            SoundockAppRingClientFailSession(c);
    }
    else if (!strcmp(cmd, SOUNDOCK_CONTROL_COMMAND_REVOKE))
    {
        SoundockAppRingClientRevoke(c);
        atomic_store(&c->state, kSoundockAppRingClientConnecting);
    }
}

static void SoundockAppRingClientHubEvent(
    void *owner, xpc_connection_t connection, xpc_object_t event)
{
    SoundockAppRingClient *client = owner;
    if (client->connection == connection)
        SoundockAppRingClientHandleEvent(client, event);
}

SoundockAppRingClient *SoundockAppRingClientCreate(void)
{
    return SoundockAppRingClientCreateForDevice(SOUNDOCK_CONTROL_DEFAULT_DEVICE);
}
SoundockAppRingClient *SoundockAppRingClientCreateForDevice(uint64_t device)
{
    if (!device || device > SOUNDOCK_MAX_INPUTS)
        return NULL;
    SoundockAppRingClient *c = calloc(1, sizeof(*c));
    if (!c)
        return NULL;
    c->device = device;
    SoundockRouteViewInit(&c->routes);
    atomic_init(&c->state, kSoundockAppRingClientStopped);
    SoundockControlHubInit(&gAppControlHub);
    c->control_queue = gAppControlHub.queue;
    if (!c->control_queue)
    {
        free(c);
        return NULL;
    }
    dispatch_retain(c->control_queue);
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
        xpc_connection_t connection = SoundockControlHubAttach(
            &gAppControlHub, c, c->device, c->control_queue, SoundockAppRingClientHubEvent);
        c->connection = connection;
        c->last_generation = 0;
        if (!connection)
        {
            atomic_store(&c->state, kSoundockAppRingClientFailed);
            return;
        }
        atomic_store(&c->state, kSoundockAppRingClientConnecting);
        if (c->device == SOUNDOCK_CONTROL_DEFAULT_DEVICE)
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
            xpc_dictionary_set_uint64(m, SOUNDOCK_CONTROL_KEY_DEVICE, c->device);
            xpc_connection_send_message(c->connection, m);
            xpc_release(m);
            sent = true;
        }
    });
    return sent;
}
static bool SoundockAppRingClientRequestDeviceChange(SoundockAppRingClient *c, const char *command)
{
    if (!c || c->device != SOUNDOCK_CONTROL_DEFAULT_DEVICE)
        return false;
    __block bool sent = false;
    dispatch_sync(c->control_queue, ^{
        if (c->connection && atomic_load(&c->state) == kSoundockAppRingClientConnected)
        {
            xpc_object_t m = xpc_dictionary_create(NULL, NULL, 0);
            xpc_dictionary_set_string(m, SOUNDOCK_CONTROL_KEY_COMMAND, command);
            xpc_dictionary_set_uint64(m, SOUNDOCK_CONTROL_KEY_VERSION,
                                      SOUNDOCK_CONTROL_PROTOCOL_VERSION);
            xpc_dictionary_set_uint64(m, SOUNDOCK_CONTROL_KEY_DEVICE, c->device);
            xpc_connection_send_message(c->connection, m);
            xpc_release(m);
            sent = true;
        }
    });
    return sent;
}
bool SoundockAppRingClientRequestAddDevice(SoundockAppRingClient *c)
{
    return SoundockAppRingClientRequestDeviceChange(c, SOUNDOCK_CONTROL_COMMAND_ADD_DEVICE);
}
bool SoundockAppRingClientRequestRemoveLastDevice(SoundockAppRingClient *c)
{
    return SoundockAppRingClientRequestDeviceChange(c, SOUNDOCK_CONTROL_COMMAND_REMOVE_LAST_DEVICE);
}
void SoundockAppRingClientStop(SoundockAppRingClient *c)
{
    if (!c)
        return;
    dispatch_sync(c->control_queue, ^{
        if (c->connection && c->device == SOUNDOCK_CONTROL_DEFAULT_DEVICE)
        {
            xpc_object_t message = xpc_dictionary_create(NULL, NULL, 0u);
            xpc_dictionary_set_string(message, SOUNDOCK_CONTROL_KEY_COMMAND,
                                      SOUNDOCK_CONTROL_COMMAND_GOODBYE);
            xpc_dictionary_set_uint64(message, SOUNDOCK_CONTROL_KEY_DEVICE, c->device);
            xpc_connection_send_message(c->connection, message);
            xpc_release(message);
        }
        SoundockControlHubDetach(&gAppControlHub, c, c->device);
        if (c->connection)
        {
            xpc_connection_t old = c->connection;
            c->connection = NULL;
            xpc_release(old);
        }
        SoundockAppRingClientRevoke(c);
        bool any = false;
        for (size_t i = 0u; i < SOUNDOCK_MAX_INPUTS; ++i)
            if (gAppControlHub.slots[i].owner)
                any = true;
        if (!any)
            SoundockAppRingClientClearAnnouncement(c);
        atomic_store(&c->state, kSoundockAppRingClientStopped);
    });
    // Hub delivery is asynchronous; drain any event queued before detachment.
    dispatch_sync(c->control_queue, ^{});
}
void SoundockAppRingClientDestroy(SoundockAppRingClient *c)
{
    if (!c)
        return;
    SoundockAppRingClientStop(c);
    dispatch_release(c->control_queue);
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
    __block bool ok = true;
    for (size_t i = 0u; i < count; ++i)
    {
        if (!clients[i] || !clients[i]->device)
            goto fail;
        for (size_t j = 0u; j < i; ++j)
            if (clients[i]->device == clients[j]->device)
                goto fail;
    }
    dispatch_sync(gAppControlHub.queue, ^{
        uint64_t expected = 0u;
        if (gAppDeviceCount != count)
        {
            ok = false;
            return;
        }
        for (size_t i = 0u; i < count; ++i)
        {
            bool found = false;
            for (size_t j = 0u; j < count; ++j)
                if (gAppDevices[i] == clients[j]->device)
                    found = true;
            if (!found)
            {
                ok = false;
                return;
            }
        }
        for (size_t i = 0u; i < count; ++i)
        {
            SoundockAppRingClient *client = clients[i];
            SoundockRouteBank *bank = client->routes.bank;
            if (!bank || !atomic_load_explicit(&bank->valid, memory_order_acquire))
            {
                ok = false;
                return;
            }
            snapshots[i] = bank->snapshot;
            if (!snapshots[i].generation || (expected && snapshots[i].generation != expected))
            {
                ok = false;
                return;
            }
            expected = snapshots[i].generation;
        }
        *generation = expected;
    });
    if (ok)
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
        *count = gAppDeviceCount;
        if (!gAppDeviceCount || !devices || capacity < gAppDeviceCount)
            return;
        memcpy(devices, gAppDevices, gAppDeviceCount * sizeof(*devices));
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
