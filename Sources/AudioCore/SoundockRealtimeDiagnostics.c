#include "SoundockRealtimeDiagnostics.h"

#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#define SOUNDOCK_DIAGNOSTIC_SQUARE_SCALE 16777216.0
#define SOUNDOCK_SAMPLE_TIME_VALID (1u << 0u)
#define SOUNDOCK_HOST_TIME_VALID (1u << 1u)
#define SOUNDOCK_LARGE_SAMPLE_DELTA 0.5f
#define SOUNDOCK_DIAGNOSTIC_SAMPLE_DELTA 0.012f

struct SoundockRealtimeObserver {
    _Atomic(uint64_t) sequence;
    _Atomic(uint64_t) callback_count;
    _Atomic(uint64_t) frame_count;
    _Atomic(uint64_t) host_time;
    _Atomic(uint64_t) sample_time_bits;
    _Atomic(uint32_t) callback_frames;
    _Atomic(uint32_t) timestamp_flags;
    _Atomic(uint32_t) minimum_callback_frames;
    _Atomic(uint32_t) maximum_callback_frames;
    _Atomic(uint64_t) analyzed_sample_count;
    _Atomic(uint64_t) square_sum_q24;
    _Atomic(uint32_t) peak_bits;
    _Atomic(uint32_t) callback_peak_bits;
    _Atomic(uint32_t) callback_rms_bits;
    _Atomic(uint32_t) maximum_sample_delta_bits;
    _Atomic(uint64_t) clipped_sample_count;
    _Atomic(uint64_t) nonfinite_sample_count;
    _Atomic(uint64_t) silent_frame_count;
    _Atomic(uint64_t) maximum_silent_run_frames;
    _Atomic(uint64_t) large_sample_delta_count;
    _Atomic(uint64_t) diagnostic_sample_delta_count;
    _Atomic(uint64_t) sample_time_discontinuity_count;
    _Atomic(uint64_t) maximum_sample_time_error_bits;
    _Atomic(uint64_t) host_time_regression_count;
    float previous_samples[2];
    uint64_t current_silent_run_frames;
    uint64_t previous_host_time;
    double previous_sample_time;
    uint32_t previous_callback_frames;
    uint32_t previous_timestamp_flags;
    bool has_previous_samples;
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

static uint32_t SoundockFloatBits(float value)
{
    uint32_t bits = 0u;
    memcpy(&bits, &value, sizeof(bits));
    return bits;
}

static float SoundockBitsFloat(uint32_t bits)
{
    float value = 0.0f;
    memcpy(&value, &bits, sizeof(value));
    return value;
}

static void SoundockAtomicMaximum32(_Atomic(uint32_t) *target, uint32_t candidate)
{
    if(candidate > atomic_load_explicit(target, memory_order_relaxed))
        atomic_store_explicit(target, candidate, memory_order_relaxed);
}

static void SoundockAtomicMaximum64(_Atomic(uint64_t) *target, uint64_t candidate)
{
    if(candidate > atomic_load_explicit(target, memory_order_relaxed))
        atomic_store_explicit(target, candidate, memory_order_relaxed);
}

static void SoundockAtomicMinimum32(_Atomic(uint32_t) *target, uint32_t candidate)
{
    if(candidate < atomic_load_explicit(target, memory_order_relaxed))
        atomic_store_explicit(target, candidate, memory_order_relaxed);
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
       atomic_is_lock_free(&observer->timestamp_flags) &&
       atomic_is_lock_free(&observer->square_sum_q24) &&
       atomic_is_lock_free(&observer->peak_bits) &&
       atomic_is_lock_free(&observer->clipped_sample_count);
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
    atomic_store_explicit(
        &observer->minimum_callback_frames, UINT32_MAX, memory_order_relaxed);
    atomic_store_explicit(&observer->maximum_callback_frames, 0u, memory_order_relaxed);
    atomic_store_explicit(&observer->analyzed_sample_count, 0u, memory_order_relaxed);
    atomic_store_explicit(&observer->square_sum_q24, 0u, memory_order_relaxed);
    atomic_store_explicit(&observer->peak_bits, 0u, memory_order_relaxed);
    atomic_store_explicit(&observer->callback_peak_bits, 0u, memory_order_relaxed);
    atomic_store_explicit(&observer->callback_rms_bits, 0u, memory_order_relaxed);
    atomic_store_explicit(&observer->maximum_sample_delta_bits, 0u, memory_order_relaxed);
    atomic_store_explicit(&observer->clipped_sample_count, 0u, memory_order_relaxed);
    atomic_store_explicit(&observer->nonfinite_sample_count, 0u, memory_order_relaxed);
    atomic_store_explicit(&observer->silent_frame_count, 0u, memory_order_relaxed);
    atomic_store_explicit(&observer->maximum_silent_run_frames, 0u, memory_order_relaxed);
    atomic_store_explicit(&observer->large_sample_delta_count, 0u, memory_order_relaxed);
    atomic_store_explicit(&observer->diagnostic_sample_delta_count, 0u, memory_order_relaxed);
    atomic_store_explicit(
        &observer->sample_time_discontinuity_count, 0u, memory_order_relaxed);
    atomic_store_explicit(
        &observer->maximum_sample_time_error_bits, 0u, memory_order_relaxed);
    atomic_store_explicit(&observer->host_time_regression_count, 0u, memory_order_relaxed);
    observer->previous_samples[0] = 0.0f;
    observer->previous_samples[1] = 0.0f;
    observer->current_silent_run_frames = 0u;
    observer->previous_host_time = 0u;
    observer->previous_sample_time = 0.0;
    observer->previous_callback_frames = 0u;
    observer->previous_timestamp_flags = 0u;
    observer->has_previous_samples = false;
}

void SoundockRealtimeObserverRecord(
    SoundockRealtimeObserver *observer,
    uint64_t host_time,
    double sample_time,
    uint32_t callback_frames,
    uint32_t timestamp_flags
)
{
    SoundockRealtimeObserverRecordPCM(
        observer, host_time, sample_time, callback_frames, timestamp_flags, NULL, 0u);
}

void SoundockRealtimeObserverRecordPCM(
    SoundockRealtimeObserver *observer,
    uint64_t host_time,
    double sample_time,
    uint32_t callback_frames,
    uint32_t timestamp_flags,
    const float *interleaved_samples,
    uint32_t channel_count
)
{
    if(observer == NULL)
    {
        return;
    }
    uint64_t finite_samples = 0u;
    uint64_t clipped_samples = 0u;
    uint64_t nonfinite_samples = 0u;
    uint64_t silent_frames = 0u;
    uint64_t large_deltas = 0u;
    uint64_t diagnostic_deltas = 0u;
    long double square_sum = 0.0;
    float callback_peak = 0.0f;
    float maximum_delta = 0.0f;
    uint64_t maximum_silent_run = observer->current_silent_run_frames;
    if(interleaved_samples != NULL && (channel_count == 1u || channel_count == 2u))
    {
        for(uint32_t frame = 0u; frame < callback_frames; ++frame)
        {
            bool silent = true;
            for(uint32_t channel = 0u; channel < channel_count; ++channel)
            {
                const size_t index = (size_t)frame * channel_count + channel;
                const float sample = interleaved_samples[index];
                if(!isfinite(sample))
                {
                    nonfinite_samples++;
                    silent = false;
                    continue;
                }
                const float magnitude = fabsf(sample);
                finite_samples++;
                square_sum += (long double)sample * (long double)sample;
                if(magnitude > callback_peak)
                    callback_peak = magnitude;
                if(magnitude >= 1.0f)
                    clipped_samples++;
                if(sample != 0.0f)
                    silent = false;
                if(observer->has_previous_samples || frame > 0u)
                {
                    const float previous = frame > 0u
                        ? interleaved_samples[index - channel_count]
                        : observer->previous_samples[channel];
                    if(isfinite(previous))
                    {
                        const float delta = fabsf(sample - previous);
                        if(delta > maximum_delta)
                            maximum_delta = delta;
                        if(delta > SOUNDOCK_LARGE_SAMPLE_DELTA)
                            large_deltas++;
                        if(delta > SOUNDOCK_DIAGNOSTIC_SAMPLE_DELTA)
                            diagnostic_deltas++;
                    }
                }
            }
            if(silent)
            {
                silent_frames++;
                observer->current_silent_run_frames++;
                if(observer->current_silent_run_frames > maximum_silent_run)
                    maximum_silent_run = observer->current_silent_run_frames;
            }
            else
            {
                observer->current_silent_run_frames = 0u;
            }
        }
        if(callback_frames > 0u)
        {
            for(uint32_t channel = 0u; channel < channel_count; ++channel)
            {
                observer->previous_samples[channel] = interleaved_samples[
                    ((size_t)callback_frames - 1u) * channel_count + channel];
            }
            observer->has_previous_samples = true;
        }
    }
    const float callback_rms = finite_samples > 0u
        ? (float)sqrt((double)(square_sum / (long double)finite_samples))
        : 0.0f;
    long double scaled_square_sum = square_sum * SOUNDOCK_DIAGNOSTIC_SQUARE_SCALE;
    if(scaled_square_sum > (long double)UINT64_MAX)
        scaled_square_sum = (long double)UINT64_MAX;
    const uint64_t square_sum_q24 = (uint64_t)scaled_square_sum;

    (void)atomic_fetch_add_explicit(&observer->sequence, 1u, memory_order_seq_cst);
    atomic_store_explicit(&observer->host_time, host_time, memory_order_seq_cst);
    atomic_store_explicit(
        &observer->sample_time_bits, SoundockDoubleBits(sample_time), memory_order_seq_cst);
    atomic_store_explicit(
        &observer->callback_frames, callback_frames, memory_order_seq_cst);
    atomic_store_explicit(
        &observer->timestamp_flags, timestamp_flags, memory_order_seq_cst);
    SoundockAtomicMinimum32(&observer->minimum_callback_frames, callback_frames);
    SoundockAtomicMaximum32(&observer->maximum_callback_frames, callback_frames);
    atomic_fetch_add_explicit(
        &observer->analyzed_sample_count, finite_samples, memory_order_relaxed);
    atomic_fetch_add_explicit(
        &observer->square_sum_q24, square_sum_q24, memory_order_relaxed);
    SoundockAtomicMaximum32(&observer->peak_bits, SoundockFloatBits(callback_peak));
    atomic_store_explicit(
        &observer->callback_peak_bits, SoundockFloatBits(callback_peak), memory_order_relaxed);
    atomic_store_explicit(
        &observer->callback_rms_bits, SoundockFloatBits(callback_rms), memory_order_relaxed);
    SoundockAtomicMaximum32(
        &observer->maximum_sample_delta_bits, SoundockFloatBits(maximum_delta));
    atomic_fetch_add_explicit(
        &observer->clipped_sample_count, clipped_samples, memory_order_relaxed);
    atomic_fetch_add_explicit(
        &observer->nonfinite_sample_count, nonfinite_samples, memory_order_relaxed);
    atomic_fetch_add_explicit(
        &observer->silent_frame_count, silent_frames, memory_order_relaxed);
    SoundockAtomicMaximum64(&observer->maximum_silent_run_frames, maximum_silent_run);
    atomic_fetch_add_explicit(
        &observer->large_sample_delta_count, large_deltas, memory_order_relaxed);
    atomic_fetch_add_explicit(
        &observer->diagnostic_sample_delta_count, diagnostic_deltas, memory_order_relaxed);
    if((timestamp_flags & SOUNDOCK_SAMPLE_TIME_VALID) != 0u &&
       (observer->previous_timestamp_flags & SOUNDOCK_SAMPLE_TIME_VALID) != 0u)
    {
        const double expected = observer->previous_sample_time +
            (double)observer->previous_callback_frames;
        const double error = fabs(sample_time - expected);
        if(error > 0.5)
        {
            atomic_fetch_add_explicit(
                &observer->sample_time_discontinuity_count, 1u, memory_order_relaxed);
            SoundockAtomicMaximum64(
                &observer->maximum_sample_time_error_bits, SoundockDoubleBits(error));
        }
    }
    if((timestamp_flags & SOUNDOCK_HOST_TIME_VALID) != 0u &&
       (observer->previous_timestamp_flags & SOUNDOCK_HOST_TIME_VALID) != 0u &&
       host_time <= observer->previous_host_time)
    {
        atomic_fetch_add_explicit(
            &observer->host_time_regression_count, 1u, memory_order_relaxed);
    }
    observer->previous_host_time = host_time;
    observer->previous_sample_time = sample_time;
    observer->previous_callback_frames = callback_frames;
    observer->previous_timestamp_flags = timestamp_flags;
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
                &observer->timestamp_flags, memory_order_seq_cst),
            .minimum_callback_frames = atomic_load_explicit(
                &observer->minimum_callback_frames, memory_order_relaxed),
            .maximum_callback_frames = atomic_load_explicit(
                &observer->maximum_callback_frames, memory_order_relaxed),
            .analyzed_sample_count = atomic_load_explicit(
                &observer->analyzed_sample_count, memory_order_relaxed),
            .square_sum = (double)atomic_load_explicit(
                &observer->square_sum_q24, memory_order_relaxed) /
                SOUNDOCK_DIAGNOSTIC_SQUARE_SCALE,
            .peak = SoundockBitsFloat(atomic_load_explicit(
                &observer->peak_bits, memory_order_relaxed)),
            .callback_peak = SoundockBitsFloat(atomic_load_explicit(
                &observer->callback_peak_bits, memory_order_relaxed)),
            .callback_rms = SoundockBitsFloat(atomic_load_explicit(
                &observer->callback_rms_bits, memory_order_relaxed)),
            .maximum_sample_delta = SoundockBitsFloat(atomic_load_explicit(
                &observer->maximum_sample_delta_bits, memory_order_relaxed)),
            .clipped_sample_count = atomic_load_explicit(
                &observer->clipped_sample_count, memory_order_relaxed),
            .nonfinite_sample_count = atomic_load_explicit(
                &observer->nonfinite_sample_count, memory_order_relaxed),
            .silent_frame_count = atomic_load_explicit(
                &observer->silent_frame_count, memory_order_relaxed),
            .maximum_silent_run_frames = atomic_load_explicit(
                &observer->maximum_silent_run_frames, memory_order_relaxed),
            .large_sample_delta_count = atomic_load_explicit(
                &observer->large_sample_delta_count, memory_order_relaxed),
            .diagnostic_sample_delta_count = atomic_load_explicit(
                &observer->diagnostic_sample_delta_count, memory_order_relaxed),
            .sample_time_discontinuity_count = atomic_load_explicit(
                &observer->sample_time_discontinuity_count, memory_order_relaxed),
            .maximum_sample_time_error = SoundockBitsDouble(atomic_load_explicit(
                &observer->maximum_sample_time_error_bits, memory_order_relaxed)),
            .host_time_regression_count = atomic_load_explicit(
                &observer->host_time_regression_count, memory_order_relaxed)
        };
        if(candidate.minimum_callback_frames == UINT32_MAX)
            candidate.minimum_callback_frames = 0u;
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
