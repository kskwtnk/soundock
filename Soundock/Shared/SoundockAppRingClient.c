#include "SoundockAppRingClient.h"

#include "SoundockControlProtocol.h"
#include "SoundockDriverRingEndpoint.h"
#include "SoundockRingBuffer.h"

#include <dispatch/dispatch.h>
#include <sched.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <xpc/xpc.h>

struct SoundockAppRingClient {
    xpc_connection_t connection;
    dispatch_queue_t control_queue;
    _Atomic(const SoundockDriverRingMapping *) published_mapping;
    _Atomic(uint64_t) callback_gate;
    _Atomic(uint32_t) state;
    SoundockDriverRingMapping mapping;
    void *mapped_address;
    size_t mapped_size;
};

#define SOUNDOCK_APP_RING_CLIENT_CLOSED (UINT64_C(1) << 63u)
#define SOUNDOCK_APP_RING_CLIENT_ACTIVE_MASK \
    (SOUNDOCK_APP_RING_CLIENT_CLOSED - UINT64_C(1))

static void SoundockAppRingClientSendHello(xpc_connection_t connection)
{
    xpc_object_t hello = xpc_dictionary_create(NULL, NULL, 0u);
    xpc_dictionary_set_string(hello, SOUNDOCK_CONTROL_KEY_COMMAND, SOUNDOCK_CONTROL_COMMAND_HELLO);
    xpc_dictionary_set_string(hello, SOUNDOCK_CONTROL_KEY_ROLE, SOUNDOCK_CONTROL_ROLE_APP);
    xpc_dictionary_set_uint64(
        hello,
        SOUNDOCK_CONTROL_KEY_VERSION,
        SOUNDOCK_CONTROL_PROTOCOL_VERSION
    );
    xpc_connection_send_message(connection, hello);
    xpc_release(hello);
}

static void SoundockAppRingClientWaitForQuiescence(SoundockAppRingClient *client)
{
    while((atomic_load_explicit(&client->callback_gate, memory_order_acquire) &
           SOUNDOCK_APP_RING_CLIENT_ACTIVE_MASK) != 0u)
    {
        sched_yield();
    }
}

static void SoundockAppRingClientRevoke(SoundockAppRingClient *client)
{
    (void)atomic_fetch_or_explicit(
        &client->callback_gate,
        SOUNDOCK_APP_RING_CLIENT_CLOSED,
        memory_order_acq_rel
    );
    SoundockAppRingClientWaitForQuiescence(client);
    atomic_store_explicit(&client->published_mapping, NULL, memory_order_release);
    if(client->mapped_address != NULL)
    {
        (void)munmap(client->mapped_address, client->mapped_size);
    }
    client->mapped_address = NULL;
    client->mapped_size = 0u;
    memset(&client->mapping, 0, sizeof(client->mapping));
}

static void SoundockAppRingClientConfigure(
    SoundockAppRingClient *client,
    xpc_object_t event
)
{
    const uint64_t version = xpc_dictionary_get_uint64(
        event,
        SOUNDOCK_CONTROL_KEY_VERSION
    );
    const uint64_t generation = xpc_dictionary_get_uint64(
        event,
        SOUNDOCK_CONTROL_KEY_GENERATION
    );
    const uint64_t announced_size = xpc_dictionary_get_uint64(
        event,
        SOUNDOCK_CONTROL_KEY_MAPPED_SIZE
    );
    xpc_object_t object = xpc_dictionary_get_value(
        event,
        SOUNDOCK_CONTROL_KEY_SYSTEM_RING
    );
    if(version != SOUNDOCK_CONTROL_PROTOCOL_VERSION || generation == 0u ||
       announced_size == 0u || object == NULL || xpc_get_type(object) != XPC_TYPE_SHMEM)
    {
        atomic_store_explicit(&client->state, kSoundockAppRingClientFailed, memory_order_release);
        return;
    }

    void *address = NULL;
    const size_t mapped_size = xpc_shmem_map(object, &address);
    if(address == NULL || mapped_size == 0u || mapped_size != announced_size)
    {
        if(address != NULL)
        {
            (void)munmap(address, mapped_size);
        }
        atomic_store_explicit(&client->state, kSoundockAppRingClientFailed, memory_order_release);
        return;
    }

    SoundockAppRingClientRevoke(client);
    client->mapping.address = address;
    client->mapping.mapped_size = mapped_size;
    client->mapping.generation = generation;
    if(SoundockRingValidate(address, mapped_size, generation) != kSoundockRingStatusOK)
    {
        (void)munmap(address, mapped_size);
        memset(&client->mapping, 0, sizeof(client->mapping));
        atomic_store_explicit(&client->state, kSoundockAppRingClientFailed, memory_order_release);
        return;
    }
    client->mapped_address = address;
    client->mapped_size = mapped_size;
    atomic_store_explicit(&client->published_mapping, &client->mapping, memory_order_release);
    atomic_store_explicit(&client->callback_gate, UINT64_C(0), memory_order_release);
    atomic_store_explicit(&client->state, kSoundockAppRingClientConnected, memory_order_release);
}

static void SoundockAppRingClientHandleEvent(
    SoundockAppRingClient *client,
    xpc_object_t event
)
{
    if(event == XPC_ERROR_CONNECTION_INVALID || event == XPC_ERROR_TERMINATION_IMMINENT)
    {
        SoundockAppRingClientRevoke(client);
        atomic_store_explicit(&client->state, kSoundockAppRingClientFailed, memory_order_release);
        return;
    }
    if(event == XPC_ERROR_CONNECTION_INTERRUPTED)
    {
        SoundockAppRingClientRevoke(client);
        atomic_store_explicit(&client->state, kSoundockAppRingClientConnecting, memory_order_release);
        SoundockAppRingClientSendHello(client->connection);
        return;
    }
    if(xpc_get_type(event) != XPC_TYPE_DICTIONARY)
    {
        return;
    }
    const char *command = xpc_dictionary_get_string(
        event,
        SOUNDOCK_CONTROL_KEY_COMMAND
    );
    if(command == NULL)
    {
        return;
    }
    if(strcmp(command, SOUNDOCK_CONTROL_COMMAND_CONFIGURE) == 0)
    {
        SoundockAppRingClientConfigure(client, event);
    }
    else if(strcmp(command, SOUNDOCK_CONTROL_COMMAND_REVOKE) == 0)
    {
        SoundockAppRingClientRevoke(client);
        atomic_store_explicit(&client->state, kSoundockAppRingClientConnecting, memory_order_release);
    }
}

SoundockAppRingClient *SoundockAppRingClientCreate(void)
{
    SoundockAppRingClient *client = calloc(1u, sizeof(*client));
    if(client != NULL)
    {
        atomic_init(&client->published_mapping, NULL);
        atomic_init(&client->callback_gate, SOUNDOCK_APP_RING_CLIENT_CLOSED);
        atomic_init(&client->state, kSoundockAppRingClientStopped);
    }
    return client;
}

bool SoundockAppRingClientStart(SoundockAppRingClient *client)
{
    if(client == NULL || client->connection != NULL)
    {
        return false;
    }
    client->control_queue = dispatch_queue_create(
        "com.kskwtnk.soundock.app-control-client",
        DISPATCH_QUEUE_SERIAL
    );
    client->connection = xpc_connection_create_mach_service(
        SOUNDOCK_CONTROL_SERVICE_NAME,
        client->control_queue,
        0u
    );
    if(client->connection == NULL)
    {
        atomic_store_explicit(&client->state, kSoundockAppRingClientFailed, memory_order_release);
        return false;
    }
    atomic_store_explicit(&client->state, kSoundockAppRingClientConnecting, memory_order_release);
    xpc_connection_set_event_handler(client->connection, ^(xpc_object_t event) {
        SoundockAppRingClientHandleEvent(client, event);
    });
    xpc_connection_activate(client->connection);

    SoundockAppRingClientSendHello(client->connection);
    return true;
}

void SoundockAppRingClientStop(SoundockAppRingClient *client)
{
    if(client == NULL)
    {
        return;
    }
    if(client->connection != NULL)
    {
        xpc_connection_cancel(client->connection);
        dispatch_sync(client->control_queue, ^{
            SoundockAppRingClientRevoke(client);
        });
        xpc_release(client->connection);
        client->connection = NULL;
    }
    else
    {
        SoundockAppRingClientRevoke(client);
    }
    atomic_store_explicit(&client->state, kSoundockAppRingClientStopped, memory_order_release);
}

void SoundockAppRingClientDestroy(SoundockAppRingClient *client)
{
    if(client != NULL)
    {
        SoundockAppRingClientStop(client);
        free(client);
    }
}

uint32_t SoundockAppRingClientReadFrames(
    void *context,
    float *destination,
    uint32_t frame_count
)
{
    SoundockAppRingClient *client = context;
    if(client == NULL || destination == NULL)
    {
        return 0u;
    }
    uint64_t gate = atomic_load_explicit(&client->callback_gate, memory_order_acquire);
    if((gate & SOUNDOCK_APP_RING_CLIENT_CLOSED) != 0u ||
       (gate & SOUNDOCK_APP_RING_CLIENT_ACTIVE_MASK) == SOUNDOCK_APP_RING_CLIENT_ACTIVE_MASK ||
       !atomic_compare_exchange_strong_explicit(
           &client->callback_gate,
           &gate,
           gate + UINT64_C(1),
           memory_order_acq_rel,
           memory_order_acquire
       ))
    {
        return 0u;
    }
    const SoundockDriverRingMapping *mapping = atomic_load_explicit(
        &client->published_mapping,
        memory_order_acquire
    );
    uint32_t frames = 0u;
    if(mapping != NULL)
    {
        const SoundockRingResult result = SoundockRingRead(
            mapping->address,
            mapping->mapped_size,
            mapping->generation,
            destination,
            frame_count
        );
        frames = result.frames;
    }
    (void)atomic_fetch_sub_explicit(&client->callback_gate, UINT64_C(1), memory_order_release);
    return frames;
}

SoundockAppRingClientState SoundockAppRingClientGetState(
    const SoundockAppRingClient *client
)
{
    if(client == NULL)
    {
        return kSoundockAppRingClientFailed;
    }
    return (SoundockAppRingClientState)atomic_load_explicit(
        &client->state,
        memory_order_acquire
    );
}

SoundockAppRingStats SoundockAppRingClientGetStats(SoundockAppRingClient *client)
{
    SoundockAppRingStats stats = { 0u, 0u, 0u, 0u };
    if(client == NULL)
    {
        return stats;
    }
    uint64_t gate = atomic_load_explicit(&client->callback_gate, memory_order_acquire);
    if((gate & SOUNDOCK_APP_RING_CLIENT_CLOSED) != 0u ||
       !atomic_compare_exchange_strong_explicit(
           &client->callback_gate,
           &gate,
           gate + UINT64_C(1),
           memory_order_acq_rel,
           memory_order_acquire
       ))
    {
        return stats;
    }
    const SoundockDriverRingMapping *mapping = atomic_load_explicit(
        &client->published_mapping,
        memory_order_acquire
    );
    if(mapping == NULL)
    {
        (void)atomic_fetch_sub_explicit(&client->callback_gate, UINT64_C(1), memory_order_release);
        return stats;
    }
    const SoundockRingHeader *header = mapping->address;
    stats.generation = header->metadata.generation;
    stats.fill_frames = SoundockRingFillFrames(header);
    stats.underrun_frames = atomic_load_explicit(
        &header->consumer.underrun_frames,
        memory_order_relaxed
    );
    stats.overrun_frames = atomic_load_explicit(
        &header->producer.overrun_frames,
        memory_order_relaxed
    );
    (void)atomic_fetch_sub_explicit(&client->callback_gate, UINT64_C(1), memory_order_release);
    return stats;
}
