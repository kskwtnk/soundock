#ifndef SOUNDOCK_RING_BUFFER_H
#define SOUNDOCK_RING_BUFFER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdatomic.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SOUNDOCK_RING_MAGIC UINT32_C(0x53444F43)
#define SOUNDOCK_RING_ABI_VERSION UINT16_C(1)
#define SOUNDOCK_RING_CACHE_LINE_SIZE 128u
#define SOUNDOCK_RING_CHANNELS 2u

typedef enum SoundockRingSampleFormat {
    kSoundockRingSampleFormatFloat32Interleaved = 1
} SoundockRingSampleFormat;

typedef enum SoundockRingStatus {
    kSoundockRingStatusOK = 0,
    kSoundockRingStatusInvalidArgument,
    kSoundockRingStatusMappingTooSmall,
    kSoundockRingStatusABIMismatch,
    kSoundockRingStatusGenerationMismatch,
    kSoundockRingStatusAtomicNotLockFree,
    kSoundockRingStatusCorruptIndices,
    kSoundockRingStatusInsufficientSpace
} SoundockRingStatus;

typedef struct SoundockRingMetadata {
    uint32_t magic;
    uint16_t abi_version;
    uint16_t header_size;
    uint32_t capacity_frames;
    uint16_t channels;
    uint16_t sample_format;
    uint32_t bytes_per_frame;
    uint32_t reserved0;
    uint64_t generation;
    uint64_t payload_offset;
    uint64_t mapped_size;
    uint8_t reserved[80];
} SoundockRingMetadata;

typedef struct SoundockRingProducerState {
    _Alignas(SOUNDOCK_RING_CACHE_LINE_SIZE) _Atomic(uint64_t) write_frame_index;
    _Atomic(uint64_t) overrun_frames;
    uint8_t reserved[112];
} SoundockRingProducerState;

typedef struct SoundockRingConsumerState {
    _Alignas(SOUNDOCK_RING_CACHE_LINE_SIZE) _Atomic(uint64_t) read_frame_index;
    _Atomic(uint64_t) underrun_frames;
    _Atomic(uint64_t) discarded_frames;
    uint8_t reserved[104];
} SoundockRingConsumerState;

typedef struct SoundockRingHeader {
    SoundockRingMetadata metadata;
    SoundockRingProducerState producer;
    SoundockRingConsumerState consumer;
} SoundockRingHeader;

typedef struct SoundockRingResult {
    SoundockRingStatus status;
    uint32_t frames;
} SoundockRingResult;

_Static_assert(sizeof(_Atomic(uint64_t)) == sizeof(uint64_t), "64-bit atomics must have a fixed ABI size");
_Static_assert(_Alignof(_Atomic(uint64_t)) == _Alignof(uint64_t), "64-bit atomic alignment is ABI");
_Static_assert(offsetof(SoundockRingMetadata, magic) == 0u, "magic offset is ABI");
_Static_assert(offsetof(SoundockRingMetadata, abi_version) == 4u, "ABI version offset is ABI");
_Static_assert(offsetof(SoundockRingMetadata, header_size) == 6u, "header size offset is ABI");
_Static_assert(offsetof(SoundockRingMetadata, capacity_frames) == 8u, "capacity offset is ABI");
_Static_assert(offsetof(SoundockRingMetadata, channels) == 12u, "channels offset is ABI");
_Static_assert(offsetof(SoundockRingMetadata, sample_format) == 14u, "sample format offset is ABI");
_Static_assert(offsetof(SoundockRingMetadata, bytes_per_frame) == 16u, "bytes per frame offset is ABI");
_Static_assert(offsetof(SoundockRingMetadata, generation) == 24u, "generation offset is ABI");
_Static_assert(offsetof(SoundockRingMetadata, payload_offset) == 32u, "payload offset is ABI");
_Static_assert(offsetof(SoundockRingMetadata, mapped_size) == 40u, "mapped size offset is ABI");
_Static_assert(offsetof(SoundockRingProducerState, write_frame_index) == 0u, "write index offset is ABI");
_Static_assert(offsetof(SoundockRingProducerState, overrun_frames) == 8u, "overrun counter offset is ABI");
_Static_assert(offsetof(SoundockRingConsumerState, read_frame_index) == 0u, "read index offset is ABI");
_Static_assert(offsetof(SoundockRingConsumerState, underrun_frames) == 8u, "underrun counter offset is ABI");
_Static_assert(offsetof(SoundockRingConsumerState, discarded_frames) == 16u, "discard counter offset is ABI");
_Static_assert(_Alignof(SoundockRingMetadata) == 8u, "metadata alignment is ABI");
_Static_assert(_Alignof(SoundockRingProducerState) == SOUNDOCK_RING_CACHE_LINE_SIZE, "producer alignment is ABI");
_Static_assert(_Alignof(SoundockRingConsumerState) == SOUNDOCK_RING_CACHE_LINE_SIZE, "consumer alignment is ABI");
_Static_assert(_Alignof(SoundockRingHeader) == SOUNDOCK_RING_CACHE_LINE_SIZE, "header alignment is ABI");
_Static_assert(sizeof(SoundockRingMetadata) == SOUNDOCK_RING_CACHE_LINE_SIZE, "metadata must occupy one cache line");
_Static_assert(sizeof(SoundockRingProducerState) == SOUNDOCK_RING_CACHE_LINE_SIZE, "producer state must occupy one cache line");
_Static_assert(sizeof(SoundockRingConsumerState) == SOUNDOCK_RING_CACHE_LINE_SIZE, "consumer state must occupy one cache line");
_Static_assert(offsetof(SoundockRingHeader, producer) == SOUNDOCK_RING_CACHE_LINE_SIZE, "producer state offset is ABI");
_Static_assert(offsetof(SoundockRingHeader, consumer) == 2u * SOUNDOCK_RING_CACHE_LINE_SIZE, "consumer state offset is ABI");
_Static_assert(sizeof(SoundockRingHeader) == 3u * SOUNDOCK_RING_CACHE_LINE_SIZE, "header size is ABI");

size_t SoundockRingRequiredSize(uint32_t capacity_frames);

// Mapping lifecycle contract:
// - Initialize and Validate run off the realtime path. Validate checks that the five shared
//   uint64 atomics are lock-free; Read and Write deliberately omit that runtime query.
// - Metadata is immutable after a validated mapping is published to either endpoint.
// - A published mapping must remain mapped until every callback that could hold its address is
//   quiescent. Replacing an atomic mapping pointer alone is not permission to unmap the old region.
// - A generation change uses a newly initialized mapping, or reinitializes only after callbacks
//   using the existing mapping have stopped. Read and Write safely reject stale generations.
SoundockRingStatus SoundockRingInitialize(
    void *mapping,
    size_t mapped_size,
    uint32_t capacity_frames,
    uint64_t generation
);

// Call this off the realtime path before publishing a mapping to either endpoint.
SoundockRingStatus SoundockRingValidate(
    const void *mapping,
    size_t mapped_size,
    uint64_t expected_generation
);

// The producer either writes the complete request or drops it without changing read_frame_index.
SoundockRingResult SoundockRingWrite(
    void *mapping,
    size_t mapped_size,
    uint64_t expected_generation,
    const float *interleaved_frames,
    uint32_t frame_count
);

// The consumer returns the number of frames copied. It never fills the missing tail with silence.
// A fully empty read is treated as idle and does not increment underrun_frames;
// only a partial read increments that diagnostic counter.
SoundockRingResult SoundockRingRead(
    void *mapping,
    size_t mapped_size,
    uint64_t expected_generation,
    float *interleaved_frames,
    uint32_t requested_frames
);

// Consumer-only latency control. Advances the read index when the queued audio
// exceeds max_fill_frames, discarding the oldest frames and retaining the most
// recent audio. This is realtime-safe and must only be called by the ring's
// single consumer.
SoundockRingResult SoundockRingTrimToFill(
    void *mapping,
    size_t mapped_size,
    uint64_t expected_generation,
    uint32_t max_fill_frames
);

uint64_t SoundockRingFillFrames(const SoundockRingHeader *header);

#ifdef __cplusplus
}
#endif

#endif
