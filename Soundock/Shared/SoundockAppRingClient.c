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
    _Atomic(const SoundockDriverRingMapping *) published_system_mapping;
    _Atomic(const SoundockDriverRingMapping *) published_mixed_mapping;
    _Atomic(uint64_t) system_callback_gate;
    _Atomic(uint64_t) mixed_callback_gate;
    _Atomic(uint32_t) state;
    _Atomic(uint64_t) driver_ready_generation;
    SoundockDriverRingMapping system_mapping;
    SoundockDriverRingMapping mixed_mapping;
    void *system_mapped_address;
    void *mixed_mapped_address;
    size_t mapped_size;
    void *system_fanout_ring;
    size_t system_fanout_ring_size;
    uint64_t system_fanout_generation;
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

static void SoundockAppRingClientWaitForQuiescence(_Atomic(uint64_t) *gate)
{
    while((atomic_load_explicit(gate, memory_order_acquire) &
           SOUNDOCK_APP_RING_CLIENT_ACTIVE_MASK) != 0u)
    {
        sched_yield();
    }
}

static void SoundockAppRingClientRevoke(SoundockAppRingClient *client)
{
    atomic_store_explicit(&client->driver_ready_generation, UINT64_MAX, memory_order_release);
    (void)atomic_fetch_or_explicit(
        &client->system_callback_gate,
        SOUNDOCK_APP_RING_CLIENT_CLOSED,
        memory_order_acq_rel
    );
    (void)atomic_fetch_or_explicit(
        &client->mixed_callback_gate,
        SOUNDOCK_APP_RING_CLIENT_CLOSED,
        memory_order_acq_rel
    );
    SoundockAppRingClientWaitForQuiescence(&client->system_callback_gate);
    SoundockAppRingClientWaitForQuiescence(&client->mixed_callback_gate);
    atomic_store_explicit(&client->published_system_mapping, NULL, memory_order_release);
    atomic_store_explicit(&client->published_mixed_mapping, NULL, memory_order_release);
    if(client->system_mapped_address != NULL)
    {
        (void)munmap(client->system_mapped_address, client->mapped_size);
    }
    if(client->mixed_mapped_address != NULL)
    {
        (void)munmap(client->mixed_mapped_address, client->mapped_size);
    }
    client->system_mapped_address = NULL;
    client->mixed_mapped_address = NULL;
    client->mapped_size = 0u;
    memset(&client->system_mapping, 0, sizeof(client->system_mapping));
    memset(&client->mixed_mapping, 0, sizeof(client->mixed_mapping));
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
    xpc_object_t system_object = xpc_dictionary_get_value(
        event,
        SOUNDOCK_CONTROL_KEY_SYSTEM_RING
    );
    xpc_object_t mixed_object = xpc_dictionary_get_value(
        event,
        SOUNDOCK_CONTROL_KEY_MIXED_RING
    );
    if(version != SOUNDOCK_CONTROL_PROTOCOL_VERSION || generation == 0u ||
       announced_size == 0u || system_object == NULL || mixed_object == NULL ||
       xpc_get_type(system_object) != XPC_TYPE_SHMEM ||
       xpc_get_type(mixed_object) != XPC_TYPE_SHMEM)
    {
        SoundockAppRingClientRevoke(client);
        atomic_store_explicit(&client->state, kSoundockAppRingClientFailed, memory_order_release);
        return;
    }

    void *system_address = NULL;
    void *mixed_address = NULL;
    const size_t system_size = xpc_shmem_map(system_object, &system_address);
    const size_t mixed_size = xpc_shmem_map(mixed_object, &mixed_address);
    if(system_address == NULL || mixed_address == NULL || system_size == 0u ||
       system_size != announced_size || mixed_size != announced_size)
    {
        SoundockAppRingClientRevoke(client);
        if(system_address != NULL)
        {
            (void)munmap(system_address, system_size);
        }
        if(mixed_address != NULL)
        {
            (void)munmap(mixed_address, mixed_size);
        }
        atomic_store_explicit(&client->state, kSoundockAppRingClientFailed, memory_order_release);
        return;
    }

    SoundockAppRingClientRevoke(client);
    client->system_mapping.address = system_address;
    client->system_mapping.mapped_size = system_size;
    client->system_mapping.generation = generation;
    client->mixed_mapping.address = mixed_address;
    client->mixed_mapping.mapped_size = mixed_size;
    client->mixed_mapping.generation = generation;
    if(SoundockRingValidate(system_address, system_size, generation) != kSoundockRingStatusOK ||
       SoundockRingValidate(mixed_address, mixed_size, generation) != kSoundockRingStatusOK ||
       SoundockRingInitialize(
           client->system_fanout_ring,
           client->system_fanout_ring_size,
           SOUNDOCK_CONTROL_RING_CAPACITY_FRAMES,
           generation
       ) != kSoundockRingStatusOK)
    {
        (void)munmap(system_address, system_size);
        (void)munmap(mixed_address, mixed_size);
        memset(&client->system_mapping, 0, sizeof(client->system_mapping));
        memset(&client->mixed_mapping, 0, sizeof(client->mixed_mapping));
        atomic_store_explicit(&client->state, kSoundockAppRingClientFailed, memory_order_release);
        return;
    }
    client->system_mapped_address = system_address;
    client->mixed_mapped_address = mixed_address;
    client->mapped_size = system_size;
    client->system_fanout_generation = generation;
    atomic_store_explicit(
        &client->published_system_mapping, &client->system_mapping, memory_order_release);
    atomic_store_explicit(
        &client->published_mixed_mapping, &client->mixed_mapping, memory_order_release);
    atomic_store_explicit(&client->system_callback_gate, UINT64_C(0), memory_order_release);
    atomic_store_explicit(&client->mixed_callback_gate, UINT64_C(0), memory_order_release);
    xpc_object_t driver_generation = xpc_dictionary_get_value(
        event, SOUNDOCK_CONTROL_KEY_DRIVER_READY_GENERATION);
    atomic_store_explicit(&client->driver_ready_generation,
        driver_generation != NULL && xpc_get_type(driver_generation) == XPC_TYPE_UINT64
            ? xpc_uint64_get_value(driver_generation) : UINT64_MAX, memory_order_release);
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
    if(strcmp(command, SOUNDOCK_CONTROL_COMMAND_DRIVER_STATUS) == 0)
    {
        xpc_object_t generation = xpc_dictionary_get_value(event, SOUNDOCK_CONTROL_KEY_DRIVER_READY_GENERATION);
        if(generation != NULL && xpc_get_type(generation) == XPC_TYPE_UINT64)
        {
            atomic_store_explicit(&client->driver_ready_generation,
                xpc_uint64_get_value(generation), memory_order_release);
        }
    }
    else if(strcmp(command, SOUNDOCK_CONTROL_COMMAND_CONFIGURE) == 0)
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
        client->system_fanout_ring_size = SoundockRingRequiredSize(
            SOUNDOCK_CONTROL_RING_CAPACITY_FRAMES);
        if(client->system_fanout_ring_size == 0u || posix_memalign(
            &client->system_fanout_ring,
            _Alignof(SoundockRingHeader),
            client->system_fanout_ring_size
        ) != 0)
        {
            free(client);
            return NULL;
        }
        atomic_init(&client->published_system_mapping, NULL);
        atomic_init(&client->published_mixed_mapping, NULL);
        atomic_init(&client->system_callback_gate, SOUNDOCK_APP_RING_CLIENT_CLOSED);
        atomic_init(&client->mixed_callback_gate, SOUNDOCK_APP_RING_CLIENT_CLOSED);
        atomic_init(&client->driver_ready_generation, UINT64_MAX);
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
        XPC_CONNECTION_MACH_SERVICE_PRIVILEGED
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

bool SoundockAppRingClientRequestGenerationReset(SoundockAppRingClient *client)
{
    if(client == NULL || client->connection == NULL)
    {
        return false;
    }
    atomic_store_explicit(
        &client->state, kSoundockAppRingClientConnecting, memory_order_release);
    dispatch_async(client->control_queue, ^{
        xpc_object_t message = xpc_dictionary_create(NULL, NULL, 0u);
        xpc_dictionary_set_string(
            message, SOUNDOCK_CONTROL_KEY_COMMAND,
            SOUNDOCK_CONTROL_COMMAND_RESET_GENERATION);
        xpc_connection_send_message(client->connection, message);
        xpc_release(message);
    });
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
        free(client->system_fanout_ring);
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
    uint64_t gate = atomic_load_explicit(&client->system_callback_gate, memory_order_acquire);
    if((gate & SOUNDOCK_APP_RING_CLIENT_CLOSED) != 0u ||
       (gate & SOUNDOCK_APP_RING_CLIENT_ACTIVE_MASK) == SOUNDOCK_APP_RING_CLIENT_ACTIVE_MASK ||
       !atomic_compare_exchange_strong_explicit(
           &client->system_callback_gate,
           &gate,
           gate + UINT64_C(1),
           memory_order_acq_rel,
           memory_order_acquire
       ))
    {
        return 0u;
    }
    const SoundockDriverRingMapping *mapping = atomic_load_explicit(
        &client->published_system_mapping,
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
        if(frames > 0u)
        {
            (void)SoundockRingWrite(
                client->system_fanout_ring,
                client->system_fanout_ring_size,
                client->system_fanout_generation,
                destination,
                frames
            );
        }
    }
    (void)atomic_fetch_sub_explicit(
        &client->system_callback_gate, UINT64_C(1), memory_order_release);
    return frames;
}

uint32_t SoundockAppRingClientReadSystemForMix(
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
    uint64_t gate = atomic_load_explicit(&client->mixed_callback_gate, memory_order_acquire);
    if((gate & SOUNDOCK_APP_RING_CLIENT_CLOSED) != 0u ||
       (gate & SOUNDOCK_APP_RING_CLIENT_ACTIVE_MASK) == SOUNDOCK_APP_RING_CLIENT_ACTIVE_MASK ||
       !atomic_compare_exchange_strong_explicit(
           &client->mixed_callback_gate,
           &gate,
           gate + UINT64_C(1),
           memory_order_acq_rel,
           memory_order_acquire
       ))
    {
        return 0u;
    }
    const SoundockRingResult result = SoundockRingRead(
        client->system_fanout_ring,
        client->system_fanout_ring_size,
        client->system_fanout_generation,
        destination,
        frame_count
    );
    (void)atomic_fetch_sub_explicit(
        &client->mixed_callback_gate, UINT64_C(1), memory_order_release);
    return result.frames;
}

uint32_t SoundockAppRingClientWriteFrames(
    void *context,
    const float *source,
    uint32_t frame_count
)
{
    SoundockAppRingClient *client = context;
    if(client == NULL || (frame_count > 0u && source == NULL))
    {
        return 0u;
    }
    uint64_t gate = atomic_load_explicit(&client->mixed_callback_gate, memory_order_acquire);
    if((gate & SOUNDOCK_APP_RING_CLIENT_CLOSED) != 0u ||
       (gate & SOUNDOCK_APP_RING_CLIENT_ACTIVE_MASK) == SOUNDOCK_APP_RING_CLIENT_ACTIVE_MASK ||
       !atomic_compare_exchange_strong_explicit(
           &client->mixed_callback_gate,
           &gate,
           gate + UINT64_C(1),
           memory_order_acq_rel,
           memory_order_acquire
       ))
    {
        return 0u;
    }
    const SoundockDriverRingMapping *mapping = atomic_load_explicit(
        &client->published_mixed_mapping,
        memory_order_acquire
    );
    uint32_t frames = 0u;
    if(mapping != NULL)
    {
        const SoundockRingResult result = SoundockRingWrite(
            mapping->address,
            mapping->mapped_size,
            mapping->generation,
            source,
            frame_count
        );
        frames = result.frames;
    }
    (void)atomic_fetch_sub_explicit(
        &client->mixed_callback_gate, UINT64_C(1), memory_order_release);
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
    SoundockAppRingStats stats = { 0 };
    if(client == NULL)
    {
        return stats;
    }
    uint64_t gate = atomic_load_explicit(&client->system_callback_gate, memory_order_acquire);
    if((gate & SOUNDOCK_APP_RING_CLIENT_CLOSED) != 0u ||
       !atomic_compare_exchange_strong_explicit(
           &client->system_callback_gate,
           &gate,
           gate + UINT64_C(1),
           memory_order_acq_rel,
           memory_order_acquire
       ))
    {
        return stats;
    }
    const SoundockDriverRingMapping *mapping = atomic_load_explicit(
        &client->published_system_mapping,
        memory_order_acquire
    );
    if(mapping == NULL)
    {
        (void)atomic_fetch_sub_explicit(
            &client->system_callback_gate, UINT64_C(1), memory_order_release);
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
    stats.write_frame_index = atomic_load_explicit(
        &header->producer.write_frame_index, memory_order_relaxed);
    stats.read_frame_index = atomic_load_explicit(
        &header->consumer.read_frame_index, memory_order_relaxed);
    stats.discarded_frames = atomic_load_explicit(
        &header->consumer.discarded_frames, memory_order_relaxed);
    (void)atomic_fetch_sub_explicit(
        &client->system_callback_gate, UINT64_C(1), memory_order_release);
    return stats;
}

SoundockAppRingStats SoundockAppRingClientGetMixedStats(SoundockAppRingClient *client)
{
    SoundockAppRingStats stats = { 0 };
    if(client == NULL)
    {
        return stats;
    }
    uint64_t gate = atomic_load_explicit(&client->mixed_callback_gate, memory_order_acquire);
    if((gate & SOUNDOCK_APP_RING_CLIENT_CLOSED) != 0u ||
       !atomic_compare_exchange_strong_explicit(
           &client->mixed_callback_gate,
           &gate,
           gate + UINT64_C(1),
           memory_order_acq_rel,
           memory_order_acquire
       ))
    {
        return stats;
    }
    const SoundockDriverRingMapping *mapping = atomic_load_explicit(
        &client->published_mixed_mapping, memory_order_acquire);
    if(mapping != NULL)
    {
        const SoundockRingHeader *header = mapping->address;
        stats.generation = header->metadata.generation;
        stats.fill_frames = SoundockRingFillFrames(header);
        stats.underrun_frames = atomic_load_explicit(
            &header->consumer.underrun_frames, memory_order_relaxed);
        stats.overrun_frames = atomic_load_explicit(
            &header->producer.overrun_frames, memory_order_relaxed);
        stats.write_frame_index = atomic_load_explicit(
            &header->producer.write_frame_index, memory_order_relaxed);
        stats.read_frame_index = atomic_load_explicit(
            &header->consumer.read_frame_index, memory_order_relaxed);
        stats.discarded_frames = atomic_load_explicit(
            &header->consumer.discarded_frames, memory_order_relaxed);
    }
    (void)atomic_fetch_sub_explicit(
        &client->mixed_callback_gate, UINT64_C(1), memory_order_release);
    return stats;
}

SoundockAppRingStats SoundockAppRingClientGetSystemFanoutStats(
    SoundockAppRingClient *client
)
{
    SoundockAppRingStats stats = { 0 };
    if(client == NULL)
    {
        return stats;
    }
    uint64_t gate = atomic_load_explicit(&client->mixed_callback_gate, memory_order_acquire);
    if((gate & SOUNDOCK_APP_RING_CLIENT_CLOSED) != 0u ||
       !atomic_compare_exchange_strong_explicit(
           &client->mixed_callback_gate,
           &gate,
           gate + UINT64_C(1),
           memory_order_acq_rel,
           memory_order_acquire
       ))
    {
        return stats;
    }
    const SoundockRingHeader *header = client->system_fanout_ring;
    if(header != NULL)
    {
        stats.generation = header->metadata.generation;
        stats.fill_frames = SoundockRingFillFrames(header);
        stats.underrun_frames = atomic_load_explicit(
            &header->consumer.underrun_frames, memory_order_relaxed);
        stats.overrun_frames = atomic_load_explicit(
            &header->producer.overrun_frames, memory_order_relaxed);
    }
    (void)atomic_fetch_sub_explicit(
        &client->mixed_callback_gate, UINT64_C(1), memory_order_release);
    return stats;
}

uint64_t SoundockAppRingClientGetDriverReadyGeneration(const SoundockAppRingClient *client)
{
    return client == NULL ? UINT64_MAX : atomic_load_explicit(
        &client->driver_ready_generation, memory_order_acquire);
}
