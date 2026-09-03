#ifndef SOUNDOCK_DRIVER_RING_ENDPOINT_H
#define SOUNDOCK_DRIVER_RING_ENDPOINT_H

#include "SoundockRingBuffer.h"

#include <stdatomic.h>

#ifdef __cplusplus
extern "C" {
#endif

// A control-plane owner supplies an immutable descriptor for a validated shared mapping.
// It must keep both the descriptor and its mapping alive until it has unpublished the
// descriptor and every driver callback that could have loaded it is quiescent.
typedef struct SoundockDriverRingMapping {
    void *address;
    size_t mapped_size;
    uint64_t generation;
} SoundockDriverRingMapping;

typedef struct SoundockDriverRingEndpoint {
    _Atomic(const SoundockDriverRingMapping *) published_mapping;
    _Atomic(uint64_t) callback_gate;
} SoundockDriverRingEndpoint;

void SoundockDriverRingEndpointInitialize(SoundockDriverRingEndpoint *endpoint);

// Publish, Unpublish, and WaitForQuiescence are control-plane operations. Publish requires a
// closed, drained endpoint. Unpublish first closes the endpoint to new callbacks; the owner
// must then call WaitForQuiescence before modifying or unmapping the descriptor's memory.
SoundockRingStatus SoundockDriverRingEndpointPublish(
    SoundockDriverRingEndpoint *endpoint,
    const SoundockDriverRingMapping *mapping
);
void SoundockDriverRingEndpointUnpublish(SoundockDriverRingEndpoint *endpoint);

// Control-plane only. Call after Unpublish before changing or releasing the descriptor or
// mapping that was previously published. This clears the published descriptor after draining.
void SoundockDriverRingEndpointWaitForQuiescence(SoundockDriverRingEndpoint *endpoint);

// This is safe for the realtime callback: it uses a bounded atomic gate, then invokes the
// bounded SPSC write. No mapping or a closed endpoint means that frames are dropped.
SoundockRingResult SoundockDriverRingEndpointWrite(
    SoundockDriverRingEndpoint *endpoint,
    const float *interleaved_frames,
    uint32_t frame_count
);

// Reuses the same callback gate for the Driver-side consumer. The caller owns
// zero-filling any unread tail so the generic ring operation stays direction-neutral.
SoundockRingResult SoundockDriverRingEndpointRead(
    SoundockDriverRingEndpoint *endpoint,
    float *interleaved_frames,
    uint32_t frame_count
);

// Driver ReadInput helper. Clears the complete destination before attempting
// a read, so no mapping, validation failure, empty ring, and short read all
// leave the unavailable portion as silence.
SoundockRingResult SoundockDriverRingEndpointReadWithSilence(
    SoundockDriverRingEndpoint *endpoint,
    float *interleaved_frames,
    uint32_t frame_count
);

// Input-only latency control. Before reading, discards stale queued audio down
// to target_fill_frames so a consumer that starts after an idle period leaves
// headroom for the realtime producer. The effective target is never smaller
// than the current read request.
SoundockRingResult SoundockDriverRingEndpointReadWithSilenceAndTargetFill(
    SoundockDriverRingEndpoint *endpoint,
    float *interleaved_frames,
    uint32_t frame_count,
    uint32_t target_fill_frames
);

#ifdef __cplusplus
}
#endif

#endif
