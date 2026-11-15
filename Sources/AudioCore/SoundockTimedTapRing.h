#ifndef SOUNDOCK_TIMED_TAP_RING_H
#define SOUNDOCK_TIMED_TAP_RING_H

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

// One producer and one consumer. Packets carry the host time of their first
// 48 kHz stereo frame. Allocation, reset and destruction are non-RT and must
// happen only after both endpoints have stopped.
typedef struct SoundockTimedTapPacket {
    uint64_t host_time;
    uint32_t frames;
    float samples[];
} SoundockTimedTapPacket;

typedef struct SoundockTimedTapRing {
    uint32_t capacity;
    uint32_t max_frames;
    size_t stride;
    double ticks_per_frame;
    unsigned char *storage;
    _Atomic(uint64_t) write_index;
    _Atomic(uint64_t) read_index;
    _Atomic(uint64_t) dropped_frames;
    _Atomic(uint64_t) missing_timestamp_frames;
    // Producer-owned and consumer-owned state respectively.
    uint64_t producer_end;
    uint64_t consumer_end;
    uint32_t consumer_offset;
} SoundockTimedTapRing;

_Static_assert(ATOMIC_LLONG_LOCK_FREE == 2, "timed tap indices must be lock-free");

static inline bool SoundockTimedTapAdvance(
    const SoundockTimedTapRing *ring, uint64_t host, uint32_t frames, uint64_t *result)
{
    if (!ring || !host || !result)
        return false;
    const long double offset = (long double)ring->ticks_per_frame * (long double)frames;
    if (!isfinite(offset) || offset > (long double)(UINT64_MAX - host) - 0.5L)
        return false;
    *result = host + (uint64_t)(offset + 0.5L);
    return true;
}

static inline SoundockTimedTapRing *SoundockTimedTapRingCreate(
    uint32_t capacity, uint32_t max_frames, double ticks_per_frame)
{
    if (capacity < 2u || !max_frames || max_frames > 4096u ||
        !isfinite(ticks_per_frame) || ticks_per_frame < 1.0)
        return NULL;
    const size_t sample_bytes = (size_t)max_frames * 2u * sizeof(float);
    const size_t alignment = _Alignof(SoundockTimedTapPacket);
    const size_t unaligned = offsetof(SoundockTimedTapPacket, samples) + sample_bytes;
    const size_t stride = (unaligned + alignment - 1u) & ~(alignment - 1u);
    if (capacity > SIZE_MAX / stride)
        return NULL;
    SoundockTimedTapRing *ring = calloc(1u, sizeof(*ring));
    if (!ring)
        return NULL;
    ring->storage = calloc(capacity, stride);
    if (!ring->storage)
    {
        free(ring);
        return NULL;
    }
    ring->capacity = capacity;
    ring->max_frames = max_frames;
    ring->stride = stride;
    ring->ticks_per_frame = ticks_per_frame;
    atomic_init(&ring->write_index, 0u);
    atomic_init(&ring->read_index, 0u);
    atomic_init(&ring->dropped_frames, 0u);
    atomic_init(&ring->missing_timestamp_frames, 0u);
    return ring;
}

static inline void SoundockTimedTapRingDestroy(SoundockTimedTapRing *ring)
{
    if (ring)
    {
        free(ring->storage);
        free(ring);
    }
}

static inline void SoundockTimedTapRingReset(SoundockTimedTapRing *ring)
{
    if (!ring)
        return;
    atomic_store_explicit(&ring->write_index, 0u, memory_order_relaxed);
    atomic_store_explicit(&ring->read_index, 0u, memory_order_relaxed);
    atomic_store_explicit(&ring->dropped_frames, 0u, memory_order_relaxed);
    atomic_store_explicit(&ring->missing_timestamp_frames, 0u, memory_order_relaxed);
    ring->producer_end = 0u;
    ring->consumer_end = 0u;
    ring->consumer_offset = 0u;
}

// Writes a whole packet or drops it. A missing timestamp, overlapping packet,
// full ring or overflow is never replaced with untimed audio.
static inline uint32_t SoundockTimedTapRingWrite(
    SoundockTimedTapRing *ring, const float *samples, uint32_t frames, uint64_t host_time)
{
    if (!ring || !samples || !frames || frames > ring->max_frames)
        return 0u;
    if (!host_time)
    {
        atomic_fetch_add_explicit(&ring->missing_timestamp_frames, frames, memory_order_relaxed);
        return 0u;
    }
    uint64_t end = 0u;
    const uint64_t write = atomic_load_explicit(&ring->write_index, memory_order_relaxed);
    const uint64_t read = atomic_load_explicit(&ring->read_index, memory_order_acquire);
    if (!SoundockTimedTapAdvance(ring, host_time, frames, &end) ||
        (ring->producer_end && host_time < ring->producer_end &&
         (ring->producer_end - host_time > 1u || ring->ticks_per_frame <= 2.0)) ||
        write < read || write == UINT64_MAX || write - read >= ring->capacity)
    {
        atomic_fetch_add_explicit(&ring->dropped_frames, frames, memory_order_relaxed);
        return 0u;
    }
    SoundockTimedTapPacket *packet =
        (SoundockTimedTapPacket *)(ring->storage + (write % ring->capacity) * ring->stride);
    packet->host_time = host_time;
    packet->frames = frames;
    memcpy(packet->samples, samples, (size_t)frames * 2u * sizeof(float));
    ring->producer_end = end;
    atomic_store_explicit(&ring->write_index, write + 1u, memory_order_release);
    return frames;
}

// Copies the portion of each packet that falls in [host_time, host_time +
// frames), zero-filling gaps. Windows must be contiguous or advance forward;
// an overlapping/reversed window is rejected with silence. One call consumes
// each source only once; the resulting block can then be mixed to many inputs.
// Sample positions are rounded to the nearest frame. This is not a drift
// compensator; callers must handle clock drift separately.
static inline bool SoundockTimedTapRingCanReadWindow(
    const SoundockTimedTapRing *ring, uint64_t host_time, uint32_t frames)
{
    uint64_t end = 0u;
    if (!ring || !frames || frames > 4096u ||
        !SoundockTimedTapAdvance(ring, host_time, frames, &end) ||
        (ring->consumer_end && host_time < ring->consumer_end &&
         (ring->consumer_end - host_time > 1u || ring->ticks_per_frame <= 2.0)))
        return false;
    const uint64_t read = atomic_load_explicit(&ring->read_index, memory_order_relaxed);
    const uint64_t write = atomic_load_explicit(&ring->write_index, memory_order_acquire);
    return write >= read && write - read <= ring->capacity;
}

static inline uint32_t SoundockTimedTapRingReadWindow(
    SoundockTimedTapRing *ring, uint64_t host_time, float *output, uint32_t frames)
{
    if (!ring || !output || !frames || frames > 4096u)
        return 0u;
    memset(output, 0, (size_t)frames * 2u * sizeof(float));
    uint64_t end = 0u;
    if (!SoundockTimedTapRingCanReadWindow(ring, host_time, frames) ||
        !SoundockTimedTapAdvance(ring, host_time, frames, &end))
        return 0u;
    ring->consumer_end = end;
    uint32_t copied = 0u;
    uint64_t read = atomic_load_explicit(&ring->read_index, memory_order_relaxed);
    const uint64_t write = atomic_load_explicit(&ring->write_index, memory_order_acquire);
    if (write < read || write - read > ring->capacity)
        return 0u;
    while (read < write)
    {
        const SoundockTimedTapPacket *packet =
            (const SoundockTimedTapPacket *)(ring->storage + (read % ring->capacity) * ring->stride);
        const long double delta = packet->host_time >= host_time
            ? (long double)(packet->host_time - host_time)
            : -(long double)(host_time - packet->host_time);
        const long double position = delta / (long double)ring->ticks_per_frame;
        if (position > (long double)INT64_MAX / 2.0L)
            break;
        if (position < -(long double)INT64_MAX / 2.0L)
        {
            ++read;
            ring->consumer_offset = 0u;
            atomic_store_explicit(&ring->read_index, read, memory_order_release);
            continue;
        }
        const int64_t start = (int64_t)llroundl(position);
        int64_t first = (int64_t)ring->consumer_offset;
        if (start + first >= (int64_t)frames)
            break;
        if (start + first < 0)
            first = -start;
        int64_t last = (int64_t)packet->frames;
        if (last > (int64_t)frames - start)
            last = (int64_t)frames - start;
        if (first < last)
        {
            const size_t destination = (size_t)(start + first) * 2u;
            const size_t source = (size_t)first * 2u;
            const size_t count = (size_t)(last - first);
            memcpy(output + destination, packet->samples + source, count * 2u * sizeof(float));
            copied += (uint32_t)count;
        }
        if (last >= (int64_t)packet->frames || first >= (int64_t)packet->frames)
        {
            ++read;
            ring->consumer_offset = 0u;
            atomic_store_explicit(&ring->read_index, read, memory_order_release);
        }
        else
        {
            ring->consumer_offset = (uint32_t)last;
            break;
        }
    }
    return copied;
}

#endif
