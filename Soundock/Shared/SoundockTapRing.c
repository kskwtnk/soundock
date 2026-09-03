#include "SoundockTapRing.h"

#include "SoundockRingBuffer.h"

#include <stdlib.h>

struct SoundockTapRing {
    void *mapping;
    size_t mapped_size;
    uint32_t capacity_frames;
    uint64_t generation;
};

SoundockTapRing *SoundockTapRingCreate(uint32_t capacity_frames)
{
    const size_t mapped_size = SoundockRingRequiredSize(capacity_frames);
    if(mapped_size == 0u)
    {
        return NULL;
    }
    SoundockTapRing *ring = calloc(1u, sizeof(*ring));
    if(ring == NULL)
    {
        return NULL;
    }
    if(posix_memalign(&ring->mapping, _Alignof(SoundockRingHeader), mapped_size) != 0)
    {
        free(ring);
        return NULL;
    }
    ring->mapped_size = mapped_size;
    ring->capacity_frames = capacity_frames;
    ring->generation = 1u;
    if(SoundockRingInitialize(
        ring->mapping, mapped_size, capacity_frames, ring->generation) !=
       kSoundockRingStatusOK)
    {
        free(ring->mapping);
        free(ring);
        return NULL;
    }
    return ring;
}

void SoundockTapRingDestroy(SoundockTapRing *ring)
{
    if(ring != NULL)
    {
        free(ring->mapping);
        free(ring);
    }
}

bool SoundockTapRingReset(SoundockTapRing *ring)
{
    if(ring == NULL || ring->generation == UINT64_MAX)
    {
        return false;
    }
    ++ring->generation;
    return SoundockRingInitialize(
        ring->mapping,
        ring->mapped_size,
        ring->capacity_frames,
        ring->generation) == kSoundockRingStatusOK;
}

uint32_t SoundockTapRingWriteFrames(void *context, const float *source, uint32_t frame_count)
{
    SoundockTapRing *ring = context;
    if(ring == NULL)
    {
        return 0u;
    }
    return SoundockRingWrite(
        ring->mapping, ring->mapped_size, ring->generation, source, frame_count).frames;
}

uint32_t SoundockTapRingReadFrames(void *context, float *destination, uint32_t frame_count)
{
    SoundockTapRing *ring = context;
    if(ring == NULL)
    {
        return 0u;
    }
    uint32_t target_fill = ring->capacity_frames < 4096u
        ? ring->capacity_frames
        : 4096u;
    if(frame_count > target_fill)
    {
        target_fill = frame_count < ring->capacity_frames
            ? frame_count
            : ring->capacity_frames;
    }
    const SoundockRingResult trim = SoundockRingTrimToFill(
        ring->mapping,
        ring->mapped_size,
        ring->generation,
        target_fill);
    if(trim.status != kSoundockRingStatusOK)
    {
        return 0u;
    }
    return SoundockRingRead(
        ring->mapping, ring->mapped_size, ring->generation, destination, frame_count).frames;
}

SoundockAppRingStats SoundockTapRingGetStats(const SoundockTapRing *ring)
{
    SoundockAppRingStats stats = { 0 };
    if(ring == NULL)
    {
        return stats;
    }
    const SoundockRingHeader *header = ring->mapping;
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
    return stats;
}
