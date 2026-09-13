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
    SoundockRouteView routes;
    _Atomic(uint32_t) state;
    _Atomic(uint64_t) driver_ready_generation;
};
static void SoundockAppRingClientSendHello(xpc_connection_t c)
{
    xpc_object_t m = xpc_dictionary_create(NULL, NULL, 0);
    xpc_dictionary_set_string(m, SOUNDOCK_CONTROL_KEY_COMMAND, SOUNDOCK_CONTROL_COMMAND_HELLO);
    xpc_dictionary_set_string(m, SOUNDOCK_CONTROL_KEY_ROLE, SOUNDOCK_CONTROL_ROLE_APP);
    xpc_dictionary_set_uint64(m, SOUNDOCK_CONTROL_KEY_VERSION, SOUNDOCK_CONTROL_PROTOCOL_VERSION);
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
    atomic_store(&c->driver_ready_generation, UINT64_MAX);
}
static void SoundockAppRingClientConfigure(SoundockAppRingClient *c, xpc_object_t m)
{
    uint64_t announced = xpc_dictionary_get_uint64(m, SOUNDOCK_CONTROL_KEY_GENERATION);
    if (xpc_dictionary_get_uint64(m, SOUNDOCK_CONTROL_KEY_VERSION) !=
        SOUNDOCK_CONTROL_PROTOCOL_VERSION)
    {
        SoundockAppRingClientRevoke(c);
        atomic_store(&c->state, kSoundockAppRingClientFailed);
        return;
    }
    if (announced && announced <= c->last_generation)
        return;
    SoundockAppRingClientRevoke(c);
    atomic_store(&c->state, kSoundockAppRingClientFailed);
    xpc_object_t memory = xpc_dictionary_get_value(m, SOUNDOCK_CONTROL_KEY_ROUTES);
    if (xpc_dictionary_get_uint64(m, SOUNDOCK_CONTROL_KEY_VERSION) !=
            SOUNDOCK_CONTROL_PROTOCOL_VERSION ||
        !memory || xpc_get_type(memory) != XPC_TYPE_SHMEM)
        return;
    void *address = NULL;
    size_t size = xpc_shmem_map(memory, &address);
    uint64_t gen = xpc_dictionary_get_uint64(m, SOUNDOCK_CONTROL_KEY_GENERATION);
    if (!SoundockRouteBankValidate(address, size, gen) ||
        size != xpc_dictionary_get_uint64(m, SOUNDOCK_CONTROL_KEY_MAPPED_SIZE) ||
        ((SoundockRouteBank *)address)->snapshot.revision !=
            xpc_dictionary_get_uint64(m, SOUNDOCK_CONTROL_KEY_REVISION))
    {
        if (address)
            munmap(address, size);
        return;
    }
    c->last_generation = gen;
    c->routes.bank = address;
    c->routes.size = size;
    atomic_store_explicit(&c->routes.gate, 0, memory_order_release);
    atomic_store(&c->driver_ready_generation,
                 xpc_dictionary_get_uint64(m, SOUNDOCK_CONTROL_KEY_DRIVER_READY_GENERATION));
    atomic_store(&c->state, kSoundockAppRingClientConnected);
}
static void SoundockAppRingClientHandleEvent(SoundockAppRingClient *c, xpc_object_t m)
{
    if (xpc_get_type(m) == XPC_TYPE_ERROR)
    {
        SoundockAppRingClientRevoke(c);
        atomic_store(&c->state, kSoundockAppRingClientFailed);
        return;
    }
    if (xpc_get_type(m) != XPC_TYPE_DICTIONARY)
        return;
    const char *cmd = xpc_dictionary_get_string(m, SOUNDOCK_CONTROL_KEY_COMMAND);
    if (!cmd)
        return;
    if (!strcmp(cmd, SOUNDOCK_CONTROL_COMMAND_CONFIGURE))
        SoundockAppRingClientConfigure(c, m);
    else if (!strcmp(cmd, SOUNDOCK_CONTROL_COMMAND_REVOKE))
    {
        SoundockAppRingClientRevoke(c);
        atomic_store(&c->state, kSoundockAppRingClientConnecting);
    }
    else if (!strcmp(cmd, SOUNDOCK_CONTROL_COMMAND_DRIVER_STATUS))
    {
        uint64_t gen = xpc_dictionary_get_uint64(m, SOUNDOCK_CONTROL_KEY_DRIVER_READY_GENERATION);
        if (!gen || (c->routes.bank && c->routes.bank->snapshot.generation == gen))
            atomic_store(&c->driver_ready_generation, gen);
    }
}
SoundockAppRingClient *SoundockAppRingClientCreate(void)
{
    SoundockAppRingClient *c = calloc(1, sizeof(*c));
    if (!c)
        return NULL;
    SoundockRouteViewInit(&c->routes);
    atomic_init(&c->state, kSoundockAppRingClientStopped);
    atomic_init(&c->driver_ready_generation, UINT64_MAX);
    c->cancelled = dispatch_group_create();
    c->control_queue =
        dispatch_queue_create("com.kskwtnk.soundock.app-control-client", DISPATCH_QUEUE_SERIAL);
    return c;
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
            if (c->connection == connection)
                SoundockAppRingClientHandleEvent(c, m);
            if (m == XPC_ERROR_CONNECTION_INVALID)
                dispatch_group_leave(c->cancelled);
        });
        xpc_connection_activate(connection);
        SoundockAppRingClientSendHello(connection);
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
uint32_t SoundockAppRingClientWriteAll(SoundockAppRingClient *c, uint64_t gen,
                                       const float *in, uint32_t n)
{
    return c ? SoundockRouteWriteAll(&c->routes, gen, in, n) : 0;
}
SoundockAppRingClientState SoundockAppRingClientGetState(const SoundockAppRingClient *c)
{
    return c ? (SoundockAppRingClientState)atomic_load(&c->state) : kSoundockAppRingClientFailed;
}
uint64_t SoundockAppRingClientGetDriverReadyGeneration(const SoundockAppRingClient *c)
{
    return c ? atomic_load(&c->driver_ready_generation) : UINT64_MAX;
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
