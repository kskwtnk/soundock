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
    uint64_t host_time;
    double sample_time;
    uint32_t callback_frames;
    uint32_t timestamp_flags;
    uint32_t minimum_callback_frames;
    uint32_t maximum_callback_frames;
    uint64_t analyzed_sample_count;
    double square_sum;
    float peak;
    float callback_peak;
    float callback_rms;
    float maximum_sample_delta;
    uint64_t clipped_sample_count;
    uint64_t nonfinite_sample_count;
    uint64_t silent_frame_count;
    uint64_t maximum_silent_run_frames;
    uint64_t large_sample_delta_count;
    uint64_t diagnostic_sample_delta_count;
    uint64_t sample_time_discontinuity_count;
    double maximum_sample_time_error;
    uint64_t host_time_regression_count;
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

// Realtime-safe PCM observation for one interleaved callback. Metrics are
// accumulated with fixed-count lock-free atomics after a bounded sample scan.
// The observer must have one callback writer. No PCM is retained.
void SoundockRealtimeObserverRecordPCM(
    SoundockRealtimeObserver *observer,
    uint64_t host_time,
    double sample_time,
    uint32_t callback_frames,
    uint32_t timestamp_flags,
    const float *interleaved_samples,
    uint32_t channel_count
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
