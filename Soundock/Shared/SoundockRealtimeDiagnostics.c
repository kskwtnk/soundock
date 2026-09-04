#include "SoundockRealtimeDiagnostics.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

struct SoundockRealtimeObserver {
    _Atomic(uint64_t) sequence;
    _Atomic(uint64_t) callback_count;
    _Atomic(uint64_t) frame_count;
    _Atomic(uint64_t) host_time;
    _Atomic(uint64_t) sample_time_bits;
    _Atomic(uint32_t) callback_frames;
    _Atomic(uint32_t) timestamp_flags;
};

static uint64_t SoundockDoubleBits(double value)
{
    uint64_t bits = 0u;
    memcpy(&bits, &value, sizeof(bits));
    return bits;
}

static double SoundockBitsDouble(uint64_t bits)
{
    double value = 0.0;
    memcpy(&value, &bits, sizeof(value));
    return value;
}

SoundockRealtimeObserver *SoundockRealtimeObserverCreate(void)
{
    SoundockRealtimeObserver *observer = calloc(1u, sizeof(*observer));
    if(observer == NULL)
    {
        return NULL;
    }
    const volatile bool atomics_lock_free =
       atomic_is_lock_free(&observer->sequence) &&
       atomic_is_lock_free(&observer->callback_count) &&
       atomic_is_lock_free(&observer->frame_count) &&
       atomic_is_lock_free(&observer->host_time) &&
       atomic_is_lock_free(&observer->sample_time_bits) &&
       atomic_is_lock_free(&observer->callback_frames) &&
       atomic_is_lock_free(&observer->timestamp_flags);
    if(!atomics_lock_free)
    {
        free(observer);
        return NULL;
    }
    SoundockRealtimeObserverReset(observer);
    return observer;
}

void SoundockRealtimeObserverDestroy(SoundockRealtimeObserver *observer)
{
    free(observer);
}

void SoundockRealtimeObserverReset(SoundockRealtimeObserver *observer)
{
    if(observer == NULL)
    {
        return;
    }
    atomic_store_explicit(&observer->sequence, 0u, memory_order_relaxed);
    atomic_store_explicit(&observer->callback_count, 0u, memory_order_relaxed);
    atomic_store_explicit(&observer->frame_count, 0u, memory_order_relaxed);
    atomic_store_explicit(&observer->host_time, 0u, memory_order_relaxed);
    atomic_store_explicit(
        &observer->sample_time_bits, SoundockDoubleBits(0.0), memory_order_relaxed);
    atomic_store_explicit(&observer->callback_frames, 0u, memory_order_relaxed);
    atomic_store_explicit(&observer->timestamp_flags, 0u, memory_order_relaxed);
}

void SoundockRealtimeObserverRecord(
    SoundockRealtimeObserver *observer,
    uint64_t host_time,
    double sample_time,
    uint32_t callback_frames,
    uint32_t timestamp_flags
)
{
    if(observer == NULL)
    {
        return;
    }
    (void)atomic_fetch_add_explicit(&observer->sequence, 1u, memory_order_seq_cst);
    atomic_store_explicit(&observer->host_time, host_time, memory_order_seq_cst);
    atomic_store_explicit(
        &observer->sample_time_bits, SoundockDoubleBits(sample_time), memory_order_seq_cst);
    atomic_store_explicit(
        &observer->callback_frames, callback_frames, memory_order_seq_cst);
    atomic_store_explicit(
        &observer->timestamp_flags, timestamp_flags, memory_order_seq_cst);
    (void)atomic_fetch_add_explicit(
        &observer->callback_count, 1u, memory_order_seq_cst);
    (void)atomic_fetch_add_explicit(
        &observer->frame_count, callback_frames, memory_order_seq_cst);
    (void)atomic_fetch_add_explicit(&observer->sequence, 1u, memory_order_seq_cst);
}

bool SoundockRealtimeObserverGetSnapshot(
    const SoundockRealtimeObserver *observer,
    SoundockRealtimeSnapshot *snapshot
)
{
    if(observer == NULL || snapshot == NULL)
    {
        return false;
    }
    for(uint32_t attempt = 0u; attempt < 8u; ++attempt)
    {
        const uint64_t before = atomic_load_explicit(
            &observer->sequence, memory_order_seq_cst);
        if((before & 1u) != 0u)
        {
            continue;
        }
        SoundockRealtimeSnapshot candidate = {
            .callback_count = atomic_load_explicit(
                &observer->callback_count, memory_order_seq_cst),
            .frame_count = atomic_load_explicit(
                &observer->frame_count, memory_order_seq_cst),
            .host_time = atomic_load_explicit(
                &observer->host_time, memory_order_seq_cst),
            .sample_time = SoundockBitsDouble(atomic_load_explicit(
                &observer->sample_time_bits, memory_order_seq_cst)),
            .callback_frames = atomic_load_explicit(
                &observer->callback_frames, memory_order_seq_cst),
            .timestamp_flags = atomic_load_explicit(
                &observer->timestamp_flags, memory_order_seq_cst)
        };
        const uint64_t after = atomic_load_explicit(
            &observer->sequence, memory_order_seq_cst);
        if(before == after && (after & 1u) == 0u)
        {
            *snapshot = candidate;
            return true;
        }
    }
    memset(snapshot, 0, sizeof(*snapshot));
    return false;
}
