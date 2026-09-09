#ifndef SOUNDOCK_REALTIME_DIAGNOSTICS_H
#define SOUNDOCK_REALTIME_DIAGNOSTICS_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct SoundockRealtimeObserver SoundockRealtimeObserver;

typedef struct SoundockRealtimeSnapshot {
    uint64_t callback_count;
    uint64_t frame_count;
    uint64_t written_frame_count;
    uint64_t host_time;
    double sample_time;
    double input_rms;
    double input_peak;
    uint32_t callback_frames;
    uint32_t timestamp_flags;
} SoundockRealtimeSnapshot;

SoundockRealtimeObserver *SoundockRealtimeObserverCreate(void);
void SoundockRealtimeObserverDestroy(SoundockRealtimeObserver *observer);
void SoundockRealtimeObserverReset(SoundockRealtimeObserver *observer);

// Realtime-safe: fixed-count lock-free atomic operations only. Callers pass
// zero for timestamp fields that Core Audio did not mark valid.
void SoundockRealtimeObserverRecord(
    SoundockRealtimeObserver *observer,
    uint64_t host_time,
    double sample_time,
    uint32_t callback_frames,
    uint32_t timestamp_flags
);

// Realtime-safe audio observation. square_sum is the sum of sample^2 across
// both channels and sample_count is the number of scalar samples measured.
// The caller computes these values while it already walks the input buffers.
void SoundockRealtimeObserverRecordAudio(
    SoundockRealtimeObserver *observer,
    uint64_t host_time,
    double sample_time,
    uint32_t callback_frames,
    uint32_t timestamp_flags,
    uint64_t sample_count,
    double square_sum,
    double peak,
    uint32_t written_frames
);

// Non-realtime snapshot. Returns false only for a null observer or when a
// consistent sample cannot be obtained within the bounded retry count.
bool SoundockRealtimeObserverGetSnapshot(
    const SoundockRealtimeObserver *observer,
    SoundockRealtimeSnapshot *snapshot
);

#ifdef __cplusplus
}
#endif

#endif
