#include "SoundockDriverRingEndpoint.h"

#include <sched.h>
#include <string.h>

#define SOUNDOCK_DRIVER_RING_ENDPOINT_CLOSED (UINT64_C(1) << 63u)
#define SOUNDOCK_DRIVER_RING_ENDPOINT_ACTIVE_MASK \
    (SOUNDOCK_DRIVER_RING_ENDPOINT_CLOSED - UINT64_C(1))

void SoundockDriverRingEndpointInitialize(SoundockDriverRingEndpoint *endpoint)
{
    if(endpoint != NULL)
    {
        atomic_init(&endpoint->published_mapping, NULL);
        atomic_init(&endpoint->callback_gate, SOUNDOCK_DRIVER_RING_ENDPOINT_CLOSED);
    }
}

void SoundockDriverRingEndpointWaitForQuiescence(
    SoundockDriverRingEndpoint *endpoint
)
{
    if(endpoint == NULL)
    {
        return;
    }
    while((atomic_load_explicit(&endpoint->callback_gate, memory_order_acquire) &
           SOUNDOCK_DRIVER_RING_ENDPOINT_ACTIVE_MASK) != 0u)
    {
        (void)sched_yield();
    }
    atomic_store_explicit(&endpoint->published_mapping, NULL, memory_order_release);
}

SoundockRingStatus SoundockDriverRingEndpointPublish(
    SoundockDriverRingEndpoint *endpoint,
    const SoundockDriverRingMapping *mapping
)
{
    if(endpoint == NULL || mapping == NULL)
    {
        return kSoundockRingStatusInvalidArgument;
    }

    const SoundockRingStatus status = SoundockRingValidate(
        mapping->address,
        mapping->mapped_size,
        mapping->generation
    );
    if(status != kSoundockRingStatusOK)
    {
        return status;
    }
    if(atomic_load_explicit(&endpoint->published_mapping, memory_order_acquire) != NULL)
    {
        return kSoundockRingStatusInvalidArgument;
    }

    uint64_t expected = SOUNDOCK_DRIVER_RING_ENDPOINT_CLOSED;
    if(!atomic_compare_exchange_strong_explicit(
        &endpoint->callback_gate,
        &expected,
        UINT64_C(0),
        memory_order_release,
        memory_order_acquire
    ))
    {
        return kSoundockRingStatusInvalidArgument;
    }

    atomic_store_explicit(
        &endpoint->published_mapping,
        mapping,
        memory_order_release
    );
    return kSoundockRingStatusOK;
}

void SoundockDriverRingEndpointUnpublish(SoundockDriverRingEndpoint *endpoint)
{
    if(endpoint != NULL)
    {
        (void)atomic_fetch_or_explicit(
            &endpoint->callback_gate,
            SOUNDOCK_DRIVER_RING_ENDPOINT_CLOSED,
            memory_order_acq_rel
        );
    }
}

SoundockRingResult SoundockDriverRingEndpointWrite(
    SoundockDriverRingEndpoint *endpoint,
    const float *interleaved_frames,
    uint32_t frame_count
)
{
    SoundockRingResult result = { kSoundockRingStatusInvalidArgument, 0u };
    if(endpoint == NULL)
    {
        return result;
    }

    uint64_t gate = atomic_load_explicit(
        &endpoint->callback_gate,
        memory_order_acquire
    );
    if((gate & SOUNDOCK_DRIVER_RING_ENDPOINT_CLOSED) != 0u ||
       (gate & SOUNDOCK_DRIVER_RING_ENDPOINT_ACTIVE_MASK) ==
           SOUNDOCK_DRIVER_RING_ENDPOINT_ACTIVE_MASK)
    {
        return result;
    }
    if(!atomic_compare_exchange_strong_explicit(
        &endpoint->callback_gate,
        &gate,
        gate + UINT64_C(1),
        memory_order_acq_rel,
        memory_order_acquire
    ))
    {
        return result;
    }

    const SoundockDriverRingMapping *mapping = atomic_load_explicit(
        &endpoint->published_mapping,
        memory_order_acquire
    );
    if(mapping == NULL)
    {
        (void)atomic_fetch_sub_explicit(
            &endpoint->callback_gate,
            UINT64_C(1),
            memory_order_release
        );
        return result;
    }

    result = SoundockRingWrite(
        mapping->address,
        mapping->mapped_size,
        mapping->generation,
        interleaved_frames,
        frame_count
    );
    (void)atomic_fetch_sub_explicit(
        &endpoint->callback_gate,
        UINT64_C(1),
        memory_order_release
    );
    return result;
}

SoundockRingResult SoundockDriverRingEndpointRead(
    SoundockDriverRingEndpoint *endpoint,
    float *interleaved_frames,
    uint32_t frame_count
)
{
    SoundockRingResult result = { kSoundockRingStatusInvalidArgument, 0u };
    if(endpoint == NULL)
    {
        return result;
    }

    uint64_t gate = atomic_load_explicit(
        &endpoint->callback_gate,
        memory_order_acquire
    );
    if((gate & SOUNDOCK_DRIVER_RING_ENDPOINT_CLOSED) != 0u ||
       (gate & SOUNDOCK_DRIVER_RING_ENDPOINT_ACTIVE_MASK) ==
           SOUNDOCK_DRIVER_RING_ENDPOINT_ACTIVE_MASK)
    {
        return result;
    }
    if(!atomic_compare_exchange_strong_explicit(
        &endpoint->callback_gate,
        &gate,
        gate + UINT64_C(1),
        memory_order_acq_rel,
        memory_order_acquire
    ))
    {
        return result;
    }

    const SoundockDriverRingMapping *mapping = atomic_load_explicit(
        &endpoint->published_mapping,
        memory_order_acquire
    );
    if(mapping != NULL)
    {
        result = SoundockRingRead(
            mapping->address,
            mapping->mapped_size,
            mapping->generation,
            interleaved_frames,
            frame_count
        );
    }
    (void)atomic_fetch_sub_explicit(
        &endpoint->callback_gate,
        UINT64_C(1),
        memory_order_release
    );
    return result;
}

SoundockRingResult SoundockDriverRingEndpointReadWithSilence(
    SoundockDriverRingEndpoint *endpoint,
    float *interleaved_frames,
    uint32_t frame_count
)
{
    if(interleaved_frames == NULL && frame_count > 0u)
    {
        SoundockRingResult result = { kSoundockRingStatusInvalidArgument, 0u };
        return result;
    }
    if(frame_count > 0u)
    {
        memset(
            interleaved_frames,
            0,
            (size_t)frame_count * SOUNDOCK_RING_CHANNELS * sizeof(float)
        );
    }
    return SoundockDriverRingEndpointRead(endpoint, interleaved_frames, frame_count);
}

SoundockRingResult SoundockDriverRingEndpointReadWithSilenceAndTargetFill(
    SoundockDriverRingEndpoint *endpoint,
    float *interleaved_frames,
    uint32_t frame_count,
    uint32_t target_fill_frames
)
{
    if(interleaved_frames == NULL && frame_count > 0u)
    {
        SoundockRingResult result = { kSoundockRingStatusInvalidArgument, 0u };
        return result;
    }
    if(frame_count > 0u)
    {
        memset(
            interleaved_frames,
            0,
            (size_t)frame_count * SOUNDOCK_RING_CHANNELS * sizeof(float)
        );
    }
    if(endpoint == NULL)
    {
        SoundockRingResult result = { kSoundockRingStatusInvalidArgument, 0u };
        return result;
    }

    uint64_t gate = atomic_load_explicit(&endpoint->callback_gate, memory_order_acquire);
    if((gate & SOUNDOCK_DRIVER_RING_ENDPOINT_CLOSED) != 0u ||
       (gate & SOUNDOCK_DRIVER_RING_ENDPOINT_ACTIVE_MASK) ==
           SOUNDOCK_DRIVER_RING_ENDPOINT_ACTIVE_MASK ||
       !atomic_compare_exchange_strong_explicit(
           &endpoint->callback_gate,
           &gate,
           gate + UINT64_C(1),
           memory_order_acq_rel,
           memory_order_acquire))
    {
        SoundockRingResult result = { kSoundockRingStatusInvalidArgument, 0u };
        return result;
    }

    SoundockRingResult result = { kSoundockRingStatusInvalidArgument, 0u };
    const SoundockDriverRingMapping *mapping = atomic_load_explicit(
        &endpoint->published_mapping, memory_order_acquire);
    if(mapping != NULL)
    {
        const SoundockRingHeader *header = mapping->address;
        const uint32_t capacity = header->metadata.capacity_frames;
        const uint32_t requested_target = target_fill_frames > frame_count
            ? target_fill_frames
            : frame_count;
        const uint32_t effective_target = requested_target < capacity
            ? requested_target
            : capacity;
        const SoundockRingResult trim = SoundockRingTrimToFill(
            mapping->address,
            mapping->mapped_size,
            mapping->generation,
            effective_target);
        if(trim.status == kSoundockRingStatusOK)
        {
            result = SoundockRingRead(
                mapping->address,
                mapping->mapped_size,
                mapping->generation,
                interleaved_frames,
                frame_count);
        }
        else
        {
            result = trim;
            result.frames = 0u;
        }
    }
    (void)atomic_fetch_sub_explicit(
        &endpoint->callback_gate, UINT64_C(1), memory_order_release);
    return result;
}
