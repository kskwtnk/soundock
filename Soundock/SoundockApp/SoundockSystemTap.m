#import "SoundockSystemTap.h"

#import <CoreAudio/AudioHardwareTapping.h>
#import <CoreAudio/CATapDescription.h>
#import <Foundation/Foundation.h>

#include <math.h>
#include <os/log.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct SoundockSystemTap {
    SoundockTapRing *ring;
    AudioObjectID tap_id;
    float *interleaved_scratch;
    float *system_only_scratch;
    uint32_t max_callback_frames;
    bool source_interleaved;
    SoundockSystemTapState state;
    OSStatus last_error;
    _Atomic(uint64_t) callback_gate;
    SoundockRealtimeObserver *realtime_observer;
    SoundockSystemTapFrameWriter system_only_writer;
    void *system_only_writer_context;
    SoundockMixerControl *system_only_mixer_control;
};

#define SOUNDOCK_TAP_CALLBACK_CLOSED (UINT64_C(1) << 63u)
#define SOUNDOCK_TAP_CALLBACK_ACTIVE_MASK (SOUNDOCK_TAP_CALLBACK_CLOSED - UINT64_C(1))

// Non-RT PID translation uses the SDK qualifier contract; unknown is failure.
static AudioObjectID SoundockResolveProcess(int32_t pid)
{
    if (pid <= 0)
        return kAudioObjectUnknown;
    AudioObjectPropertyAddress a = {kAudioHardwarePropertyTranslatePIDToProcessObject,
                                    kAudioObjectPropertyScopeGlobal,
                                    kAudioObjectPropertyElementMain};
    AudioObjectID object = kAudioObjectUnknown;
    UInt32 size = sizeof(object);
    pid_t native_pid = pid;
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, sizeof(native_pid), &native_pid,
                                   &size, &object) != noErr)
        return kAudioObjectUnknown;
    a.mSelector = kAudioProcessPropertyPID;
    pid_t actual = 0;
    size = sizeof(actual);
    if (object == kAudioObjectUnknown ||
        AudioObjectGetPropertyData(object, &a, 0, NULL, &size, &actual) != noErr || actual != pid)
        return kAudioObjectUnknown;
    return object;
}

// AudioHardwareCreateAggregateDevice returns before the private tap-backed
// device is usable. Starting its IOProc immediately can expose a transient
// shared/zero stream while CoreAudio is still attaching the sub-tap. Keep
// this wait on the non-realtime route-configuration path; callbacks never
// call Core Audio or sleep.
static bool SoundockSystemTapWaitForAggregateAlive(AudioObjectID aggregate)
{
    if (aggregate == kAudioObjectUnknown)
        return false;
    AudioObjectPropertyAddress address = {
        kAudioDevicePropertyDeviceIsAlive,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain
    };
    for (unsigned attempt = 0; attempt < 30u; ++attempt)
    {
        UInt32 alive = 0u;
        UInt32 size = sizeof(alive);
        if (AudioObjectGetPropertyData(aggregate, &address, 0u, NULL, &size, &alive) == noErr &&
            alive != 0u)
            return true;
        usleep(100000u);
    }
    return false;
}

static uint32_t SoundockSystemTapWriteSystemOnly(SoundockSystemTap *tap, const float *source,
                                                 uint32_t frame_count)
{
    if(tap->system_only_writer == NULL ||
       tap->system_only_mixer_control == NULL || source == NULL ||
       frame_count == 0u)
    {
        return 0u;
    }
    const SoundockMixerConfiguration configuration =
        SoundockMixerControlGetConfiguration(tap->system_only_mixer_control);
    SoundockMixerProcess(&configuration, source, frame_count, NULL, 0u,
        tap->system_only_scratch, frame_count);
    return tap->system_only_writer(tap->system_only_writer_context,
        tap->system_only_scratch, frame_count);
}

static void SoundockSystemTapRecordDiagnostic(
    SoundockSystemTap *tap,
    const AudioTimeStamp *input_time,
    uint32_t frames,
    uint64_t sample_count,
    double square_sum,
    double peak,
    uint32_t written_frames
)
{
    const uint32_t timestamp_flags = input_time != NULL ? input_time->mFlags : 0u;
    SoundockRealtimeObserverRecordAudio(
        tap->realtime_observer,
        input_time != NULL && (timestamp_flags & kAudioTimeStampHostTimeValid) != 0u
            ? input_time->mHostTime : 0u,
        input_time != NULL && (timestamp_flags & kAudioTimeStampSampleTimeValid) != 0u
            ? input_time->mSampleTime : 0.0,
        frames,
        timestamp_flags,
        sample_count,
        square_sum,
        peak,
        written_frames
    );
}

static OSStatus SoundockSystemTapIOProc(
    AudioObjectID device_id,
    const AudioTimeStamp *now,
    const AudioBufferList *input_data,
    const AudioTimeStamp *input_time,
    AudioBufferList *output_data,
    const AudioTimeStamp *output_time,
    void *context
)
{
    (void)device_id;
    (void)now;
    (void)output_data;
    (void)output_time;
    SoundockSystemTap *tap = context;
    if(tap == NULL || input_data == NULL || tap->ring == NULL)
    {
        return noErr;
    }
    uint64_t gate = atomic_load_explicit(&tap->callback_gate, memory_order_acquire);
    if(gate != 0u ||
       !atomic_compare_exchange_strong_explicit(
           &tap->callback_gate,
           &gate,
           gate + UINT64_C(1),
           memory_order_acq_rel,
           memory_order_acquire))
    {
        return noErr;
    }

    double square_sum = 0.0;
    double peak = 0.0;
    uint64_t sample_count = 0u;
    uint32_t written_frames = 0u;

    if(tap->source_interleaved)
    {
        if(input_data->mNumberBuffers < 1u ||
           input_data->mBuffers[0].mData == NULL ||
           input_data->mBuffers[0].mNumberChannels != 2u ||
           input_data->mBuffers[0].mDataByteSize % (2u * sizeof(float)) != 0u)
        {
            SoundockSystemTapRecordDiagnostic(tap, input_time, 0u, 0u, 0.0, 0.0, 0u);
            (void)atomic_fetch_sub_explicit(
                &tap->callback_gate, UINT64_C(1), memory_order_release);
            return noErr;
        }
        const uint32_t frames = input_data->mBuffers[0].mDataByteSize /
            (2u * (uint32_t)sizeof(float));
        const float *source = input_data->mBuffers[0].mData;
        sample_count = (uint64_t)frames * 2u;
        for(uint64_t sample_index = 0u; sample_index < sample_count; ++sample_index)
        {
            const double sample = source[sample_index];
            if(!isfinite(sample))
            {
                continue;
            }
            square_sum += sample * sample;
            const double magnitude = fabs(sample);
            if(magnitude > peak)
            {
                peak = magnitude;
            }
        }
        uint32_t offset = 0u;
        while(offset < frames)
        {
            const uint32_t remaining = frames - offset;
            const uint32_t chunk = remaining < tap->max_callback_frames
                ? remaining
                : tap->max_callback_frames;
            if(tap->system_only_writer == NULL)
                written_frames += SoundockTapRingWriteFrames(
                    tap->ring, source + ((size_t)offset * 2u), chunk);
            else
                written_frames += SoundockSystemTapWriteSystemOnly(
                    tap, source + ((size_t)offset * 2u), chunk);
            offset += chunk;
        }
        SoundockSystemTapRecordDiagnostic(
            tap, input_time, frames, sample_count, square_sum, peak, written_frames);
        (void)atomic_fetch_sub_explicit(
            &tap->callback_gate, UINT64_C(1), memory_order_release);
        return noErr;
    }

    if(input_data->mNumberBuffers != 2u ||
       input_data->mBuffers[0].mData == NULL ||
       input_data->mBuffers[1].mData == NULL ||
       input_data->mBuffers[0].mNumberChannels != 1u ||
       input_data->mBuffers[1].mNumberChannels != 1u ||
       input_data->mBuffers[0].mDataByteSize % sizeof(float) != 0u ||
       input_data->mBuffers[1].mDataByteSize % sizeof(float) != 0u)
    {
        SoundockSystemTapRecordDiagnostic(tap, input_time, 0u, 0u, 0.0, 0.0, 0u);
        (void)atomic_fetch_sub_explicit(
            &tap->callback_gate, UINT64_C(1), memory_order_release);
        return noErr;
    }
    uint32_t frames = input_data->mBuffers[0].mDataByteSize / sizeof(float);
    const uint32_t right_frames = input_data->mBuffers[1].mDataByteSize / sizeof(float);
    if(right_frames < frames)
    {
        frames = right_frames;
    }
    const float *left = input_data->mBuffers[0].mData;
    const float *right = input_data->mBuffers[1].mData;
    uint32_t offset = 0u;
    while(offset < frames)
    {
        const uint32_t remaining = frames - offset;
        const uint32_t chunk = remaining < tap->max_callback_frames
            ? remaining
            : tap->max_callback_frames;
        for(uint32_t frame = 0u; frame < chunk; ++frame)
        {
            const float left_sample = left[offset + frame];
            const float right_sample = right[offset + frame];
            tap->interleaved_scratch[(size_t)frame * 2u] = left_sample;
            tap->interleaved_scratch[(size_t)frame * 2u + 1u] = right_sample;
            if(isfinite(left_sample))
            {
                const double sample = left_sample;
                square_sum += sample * sample;
                const double magnitude = fabs(sample);
                if(magnitude > peak) peak = magnitude;
            }
            if(isfinite(right_sample))
            {
                const double sample = right_sample;
                square_sum += sample * sample;
                const double magnitude = fabs(sample);
                if(magnitude > peak) peak = magnitude;
            }
        }
        if(tap->system_only_writer == NULL)
            written_frames += SoundockTapRingWriteFrames(
                tap->ring, tap->interleaved_scratch, chunk);
        else
            written_frames += SoundockSystemTapWriteSystemOnly(
                tap, tap->interleaved_scratch, chunk);
        offset += chunk;
    }
    sample_count = (uint64_t)frames * 2u;
    SoundockSystemTapRecordDiagnostic(
        tap, input_time, frames, sample_count, square_sum, peak, written_frames);
    (void)atomic_fetch_sub_explicit(
        &tap->callback_gate, UINT64_C(1), memory_order_release);
    return noErr;
}

SoundockSystemTap *SoundockSystemTapCreate(
    SoundockTapRing *ring,
    uint32_t max_callback_frames
)
{
    if(ring == NULL || max_callback_frames == 0u)
    {
        return NULL;
    }
    SoundockSystemTap *tap = calloc(1u, sizeof(*tap));
    if(tap == NULL)
    {
        return NULL;
    }
    tap->interleaved_scratch = calloc(
        (size_t)max_callback_frames * 2u, sizeof(float));
    if(tap->interleaved_scratch == NULL)
    {
        free(tap);
        return NULL;
    }
    tap->system_only_scratch = calloc(
        (size_t)max_callback_frames * 2u, sizeof(float));
    if(tap->system_only_scratch == NULL)
    {
        free(tap->interleaved_scratch);
        free(tap);
        return NULL;
    }
    tap->realtime_observer = SoundockRealtimeObserverCreate();
    if(tap->realtime_observer == NULL)
    {
        free(tap->system_only_scratch);
        free(tap->interleaved_scratch);
        free(tap);
        return NULL;
    }
    tap->ring = ring;
    tap->tap_id = kAudioObjectUnknown;
    tap->max_callback_frames = max_callback_frames;
    tap->state = kSoundockSystemTapStopped;
    atomic_init(&tap->callback_gate, SOUNDOCK_TAP_CALLBACK_CLOSED);
    return tap;
}

void SoundockSystemTapStop(SoundockSystemTap *tap)
{
    if(tap == NULL)
    {
        return;
    }
    (void)atomic_fetch_or_explicit(
        &tap->callback_gate, SOUNDOCK_TAP_CALLBACK_CLOSED, memory_order_acq_rel);
    while((atomic_load_explicit(&tap->callback_gate, memory_order_acquire) &
           SOUNDOCK_TAP_CALLBACK_ACTIVE_MASK) != 0u)
    {
        (void)sched_yield();
    }
    if(tap->tap_id != kAudioObjectUnknown)
    {
        if(@available(macOS 14.2, *))
        {
            (void)AudioHardwareDestroyProcessTap(tap->tap_id);
        }
    }
    tap->tap_id = kAudioObjectUnknown;
    if(tap->ring != NULL)
    {
        // Invalidate any audio captured before the stop. The input consumer
        // is stopped by the caller before this non-realtime method.
        (void)SoundockTapRingReset(tap->ring);
    }
    tap->state = kSoundockSystemTapStopped;
}

void SoundockSystemTapDestroy(SoundockSystemTap *tap)
{
    if(tap != NULL)
    {
        SoundockSystemTapStop(tap);
        SoundockRealtimeObserverDestroy(tap->realtime_observer);
        free(tap->system_only_scratch);
        free(tap->interleaved_scratch);
        free(tap);
    }
}

static NSString *SoundockSystemTapPrepareExcludingProcess(
    SoundockSystemTap *tap,
    AudioObjectID process
) API_AVAILABLE(macos(14.2))
{
    if(tap == NULL || process == kAudioObjectUnknown)
    {
        return nil;
    }
    SoundockSystemTapStop(tap);
    SoundockRealtimeObserverReset(tap->realtime_observer);
    tap->last_error = noErr;
    if(@available(macOS 14.2, *))
    {
        // Process taps are available on this deployment path.
    }
    else
    {
        tap->last_error = kAudioHardwareUnsupportedOperationError;
        tap->state = kSoundockSystemTapUnavailable;
        return nil;
    }

    CATapDescription *description =
        [[CATapDescription alloc] initStereoGlobalTapButExcludeProcesses:@[@(process)]];
    // Keep the direction bit explicit. The initializer currently sets this,
    // but relying on that implicit default made the exclusion contract
    // invisible in diagnostics and is unsafe across SDK implementations.
    description.exclusive = YES;
    description.mixdown = YES;
    description.mono = NO;
    description.name = @"Soundock Global System Audio Tap";
    description.UUID = [NSUUID UUID];
    description.privateTap = YES;
    description.muteBehavior = CATapUnmuted;
    tap->last_error = AudioHardwareCreateProcessTap(description, &tap->tap_id);
    if(tap->last_error != noErr)
    {
        tap->state = kSoundockSystemTapFailed;
        return nil;
    }

    AudioStreamBasicDescription format = { 0 };
    AudioObjectPropertyAddress format_address = {
        kAudioTapPropertyFormat,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain
    };
    UInt32 format_size = sizeof(format);
    tap->last_error = AudioObjectGetPropertyData(
        tap->tap_id, &format_address, 0u, NULL, &format_size, &format);
    const bool is_float = (format.mFormatFlags & kAudioFormatFlagIsFloat) != 0u;
    const bool is_non_interleaved =
        (format.mFormatFlags & kAudioFormatFlagIsNonInterleaved) != 0u;
    if(tap->last_error != noErr || format.mFormatID != kAudioFormatLinearPCM ||
       !is_float || format.mBitsPerChannel != 32u ||
       format.mChannelsPerFrame != 2u || format.mFramesPerPacket != 1u ||
       format.mBytesPerFrame != (is_non_interleaved ? 4u : 8u) ||
       (format.mFormatFlags & kAudioFormatFlagIsPacked) == 0u ||
       fabs(format.mSampleRate - 48000.0) > 0.5)
    {
        tap->last_error = tap->last_error == noErr
            ? kAudioHardwareUnsupportedOperationError
            : tap->last_error;
        tap->state = kSoundockSystemTapFailed;
        SoundockSystemTapStop(tap);
        tap->state = kSoundockSystemTapFailed;
        return nil;
    }
    tap->source_interleaved = !is_non_interleaved;

    AudioObjectPropertyAddress uid_address = {
        kAudioTapPropertyUID,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain
    };
    CFStringRef tap_uid_ref = NULL;
    UInt32 uid_size = sizeof(tap_uid_ref);
    tap->last_error = AudioObjectGetPropertyData(
        tap->tap_id, &uid_address, 0u, NULL, &uid_size, &tap_uid_ref);
    if(tap->last_error != noErr || tap_uid_ref == NULL)
    {
        tap->state = kSoundockSystemTapFailed;
        SoundockSystemTapStop(tap);
        tap->state = kSoundockSystemTapFailed;
        return nil;
    }
    NSString *tap_uid = CFBridgingRelease(tap_uid_ref);
    os_log_info(OS_LOG_DEFAULT,
                "Soundock tap prepared process-object %u tap %u exclusive %d "
                "tap-uid %{public}@ description-uuid %{public}@",
                process, tap->tap_id, description.exclusive,
                tap_uid, description.UUID.UUIDString);

    if(!SoundockTapRingReset(tap->ring))
    {
        tap->last_error = kAudioHardwareUnspecifiedError;
        tap->state = kSoundockSystemTapFailed;
        SoundockSystemTapStop(tap);
        tap->state = kSoundockSystemTapFailed;
        return nil;
    }
    return tap_uid;
}

void SoundockSystemTapSetSystemOnlyWriter(
    SoundockSystemTap *tap,
    SoundockSystemTapFrameWriter writer,
    void *writer_context,
    SoundockMixerControl *mixer_control
)
{
    if(tap == NULL)
    {
        return;
    }
    if(tap->state == kSoundockSystemTapRunning) return;
    tap->system_only_writer = writer;
    tap->system_only_writer_context = writer_context;
    tap->system_only_mixer_control = mixer_control;
}

SoundockSystemTapState SoundockSystemTapGetState(const SoundockSystemTap *tap)
{
    return tap == NULL ? kSoundockSystemTapFailed : tap->state;
}
OSStatus SoundockSystemTapGetLastError(const SoundockSystemTap *tap)
{
    return tap == NULL ? kAudioHardwareUnspecifiedError : tap->last_error;
}
bool SoundockSystemTapGetRealtimeSnapshot(
    const SoundockSystemTap *tap,
    SoundockRealtimeSnapshot *snapshot)
{
    return tap != NULL &&
        SoundockRealtimeObserverGetSnapshot(tap->realtime_observer, snapshot);
}

// Immutable while callbacks run. One tap per process, one SPSC per HAL client.
typedef struct SoundockCaptureRoute
{
    SoundockAppRingClient *client;
    int32_t pid;
    AudioObjectID process;
    uint64_t generation;
    SoundockSystemTap *tap;
    SoundockTapRing *ring;
    SoundockMixerControl *control;
    float system[4096 * 2];
    float mixed[4096 * 2];
    uint64_t logged_callback_count;
    uint64_t logged_written_frame_count;
    bool running;
} SoundockCaptureRoute;
struct SoundockCaptureRoutes
{
    SoundockRouteView microphone_gate;
    SoundockAppRingClient *client;
    SoundockConsumerSnapshot snapshot;
    AudioObjectID aggregate_id;
    AudioDeviceIOProcID io_proc_id;
    _Atomic(uint64_t) aggregate_callback_gate;
    _Atomic(uint64_t) aggregate_callback_count;
    _Atomic(uint64_t) aggregate_unmapped_count;
    _Atomic(uint32_t) aggregate_buffer_count;
    _Atomic(uint32_t) aggregate_channel_count;
    uint64_t logged_aggregate_callback_count;
    uint64_t logged_aggregate_unmapped_count;
    uint32_t active_route_count;
    uint32_t active_route_indices[SOUNDOCK_MAX_CLIENTS];
    uint32_t count;
    bool has_unresolved_process;
    bool microphone;
    uint32_t retry_ticks;
    uint32_t failure_flags;
    OSStatus last_error;
    SoundockCaptureRoute routes[SOUNDOCK_MAX_CLIENTS];
};

typedef struct SoundockStereoPlanarBufferList
{
    UInt32 mNumberBuffers;
    AudioBuffer mBuffers[2];
} SoundockStereoPlanarBufferList;

static void SoundockCaptureRoutesStopAggregate(SoundockCaptureRoutes *r)
{
    if(r == NULL)
        return;
    (void)atomic_fetch_or_explicit(
        &r->aggregate_callback_gate, SOUNDOCK_TAP_CALLBACK_CLOSED, memory_order_acq_rel);
    if(r->aggregate_id != kAudioObjectUnknown && r->io_proc_id != NULL)
    {
        (void)AudioDeviceStop(r->aggregate_id, r->io_proc_id);
        (void)AudioDeviceDestroyIOProcID(r->aggregate_id, r->io_proc_id);
    }
    r->io_proc_id = NULL;
    while((atomic_load_explicit(&r->aggregate_callback_gate, memory_order_acquire) &
           SOUNDOCK_TAP_CALLBACK_ACTIVE_MASK) != 0u)
    {
        (void)sched_yield();
    }
    if(r->aggregate_id != kAudioObjectUnknown)
        (void)AudioHardwareDestroyAggregateDevice(r->aggregate_id);
    r->aggregate_id = kAudioObjectUnknown;
    for(unsigned i = 0u; i < r->active_route_count; ++i)
    {
        SoundockSystemTap *tap = r->routes[r->active_route_indices[i]].tap;
        if(tap != NULL)
        {
            (void)atomic_fetch_or_explicit(
                &tap->callback_gate, SOUNDOCK_TAP_CALLBACK_CLOSED, memory_order_acq_rel);
            tap->state = kSoundockSystemTapStopped;
        }
    }
    r->active_route_count = 0u;
}

static OSStatus SoundockCaptureRoutesIOProc(
    AudioObjectID device_id,
    const AudioTimeStamp *now,
    const AudioBufferList *input_data,
    const AudioTimeStamp *input_time,
    AudioBufferList *output_data,
    const AudioTimeStamp *output_time,
    void *context)
{
    SoundockCaptureRoutes *r = context;
    if(r == NULL || input_data == NULL)
        return noErr;
    uint64_t gate = atomic_load_explicit(
        &r->aggregate_callback_gate, memory_order_acquire);
    if(gate >= SOUNDOCK_TAP_CALLBACK_CLOSED - 1u ||
       !atomic_compare_exchange_strong_explicit(
           &r->aggregate_callback_gate, &gate, gate + 1u,
           memory_order_acq_rel, memory_order_acquire))
        return noErr;

    uint32_t expected_buffers = 0u;
    bool all_interleaved = true;
    uint32_t total_channels = 0u;
    for(UInt32 i = 0u; i < input_data->mNumberBuffers; ++i)
        total_channels += input_data->mBuffers[i].mNumberChannels;
    atomic_store_explicit(
        &r->aggregate_buffer_count, input_data->mNumberBuffers, memory_order_relaxed);
    atomic_store_explicit(
        &r->aggregate_channel_count, total_channels, memory_order_relaxed);
    bool mapped = false;
    for(unsigned i = 0u; i < r->active_route_count; ++i)
    {
        SoundockSystemTap *tap = r->routes[r->active_route_indices[i]].tap;
        expected_buffers += tap->source_interleaved ? 1u : 2u;
        all_interleaved = all_interleaved && tap->source_interleaved;
    }

    if(input_data->mNumberBuffers == expected_buffers)
    {
        uint32_t buffer_index = 0u;
        bool layout_valid = true;
        for(unsigned i = 0u; i < r->active_route_count; ++i)
        {
            SoundockSystemTap *tap = r->routes[r->active_route_indices[i]].tap;
            if(tap->source_interleaved)
            {
                layout_valid = layout_valid &&
                    input_data->mBuffers[buffer_index].mNumberChannels == 2u;
                buffer_index += 1u;
            }
            else
            {
                layout_valid = layout_valid &&
                    input_data->mBuffers[buffer_index].mNumberChannels == 1u &&
                    input_data->mBuffers[buffer_index + 1u].mNumberChannels == 1u;
                buffer_index += 2u;
            }
        }
        if(layout_valid)
        {
            mapped = true;
            buffer_index = 0u;
            for(unsigned i = 0u; i < r->active_route_count; ++i)
            {
                SoundockSystemTap *tap = r->routes[r->active_route_indices[i]].tap;
                if(tap->source_interleaved)
                {
                    AudioBufferList one = {
                        .mNumberBuffers = 1u,
                        .mBuffers = { input_data->mBuffers[buffer_index++] }
                    };
                    (void)SoundockSystemTapIOProc(
                        device_id, now, &one, input_time, output_data, output_time, tap);
                }
                else
                {
                    SoundockStereoPlanarBufferList two = {
                        .mNumberBuffers = 2u,
                        .mBuffers = {
                            input_data->mBuffers[buffer_index],
                            input_data->mBuffers[buffer_index + 1u]
                        }
                    };
                    buffer_index += 2u;
                    (void)SoundockSystemTapIOProc(
                        device_id, now, (const AudioBufferList *)&two, input_time,
                        output_data, output_time, tap);
                }
            }
        }
    }
    else if(all_interleaved && input_data->mNumberBuffers == 1u &&
            input_data->mBuffers[0].mData != NULL &&
            input_data->mBuffers[0].mNumberChannels == r->active_route_count * 2u)
    {
        const AudioBuffer *flat = &input_data->mBuffers[0];
        const uint32_t channels = flat->mNumberChannels;
        const uint32_t bytes_per_frame = channels * (uint32_t)sizeof(float);
        if(bytes_per_frame != 0u && flat->mDataByteSize % bytes_per_frame == 0u)
        {
            mapped = true;
            const uint32_t frames = flat->mDataByteSize / bytes_per_frame;
            const float *source = flat->mData;
            uint32_t offset = 0u;
            while(offset < frames)
            {
                uint32_t chunk = frames - offset;
                if(chunk > 4096u) chunk = 4096u;
                for(unsigned i = 0u; i < r->active_route_count; ++i)
                {
                    SoundockSystemTap *tap = r->routes[r->active_route_indices[i]].tap;
                    for(uint32_t frame = 0u; frame < chunk; ++frame)
                    {
                        const size_t source_index =
                            ((size_t)offset + frame) * channels + i * 2u;
                        tap->interleaved_scratch[(size_t)frame * 2u] =
                            source[source_index];
                        tap->interleaved_scratch[(size_t)frame * 2u + 1u] =
                            source[source_index + 1u];
                    }
                    AudioBufferList one = {
                        .mNumberBuffers = 1u,
                        .mBuffers = {{
                            .mNumberChannels = 2u,
                            .mDataByteSize = chunk * 2u * (uint32_t)sizeof(float),
                            .mData = tap->interleaved_scratch
                        }}
                    };
                    (void)SoundockSystemTapIOProc(
                        device_id, now, &one, input_time, output_data, output_time, tap);
                }
                offset += chunk;
            }
        }
    }

    if(!mapped)
        (void)atomic_fetch_add_explicit(
            &r->aggregate_unmapped_count, 1u, memory_order_relaxed);
    (void)atomic_fetch_add_explicit(
        &r->aggregate_callback_count, 1u, memory_order_release);

    (void)atomic_fetch_sub_explicit(
        &r->aggregate_callback_gate, 1u, memory_order_release);
    return noErr;
}

static bool SoundockCaptureRoutesStartAggregate(
    SoundockCaptureRoutes *r,
    NSArray<NSDictionary *> *tap_list)
{
    if(r == NULL || r->active_route_count == 0u ||
       tap_list.count != r->active_route_count)
        return false;
    NSString *tap_namespace = NSBundle.mainBundle.bundleIdentifier
        ?: @"com.kskwtnk.soundock";
    NSString *aggregate_uid = [NSString stringWithFormat:
        @"%@.taps.%@", tap_namespace, [NSUUID UUID].UUIDString];
    NSDictionary *aggregate_description = @{
        [NSString stringWithUTF8String:kAudioAggregateDeviceNameKey]:
            @"Soundock Private Tap Device",
        [NSString stringWithUTF8String:kAudioAggregateDeviceUIDKey]: aggregate_uid,
        [NSString stringWithUTF8String:kAudioAggregateDeviceIsPrivateKey]: @YES,
        // Keep each process tap as an independent aggregate input stream.
        // The non-stacked form may feed the same stream data to every stream,
        // which collapses all per-process exclusions into one PCM source.
        [NSString stringWithUTF8String:kAudioAggregateDeviceIsStackedKey]: @YES,
        [NSString stringWithUTF8String:kAudioAggregateDeviceTapAutoStartKey]: @NO,
        [NSString stringWithUTF8String:kAudioAggregateDeviceTapListKey]: tap_list
    };
    r->last_error = AudioHardwareCreateAggregateDevice(
        (__bridge CFDictionaryRef)aggregate_description, &r->aggregate_id);
    if(r->last_error != noErr || !SoundockSystemTapWaitForAggregateAlive(r->aggregate_id))
    {
        if(r->last_error == noErr) r->last_error = kAudioHardwareNotReadyError;
        SoundockCaptureRoutesStopAggregate(r);
        return false;
    }
    r->last_error = AudioDeviceCreateIOProcID(
        r->aggregate_id, SoundockCaptureRoutesIOProc, r, &r->io_proc_id);
    if(r->last_error == noErr)
    {
        atomic_store_explicit(&r->aggregate_callback_count, 0u, memory_order_relaxed);
        atomic_store_explicit(&r->aggregate_unmapped_count, 0u, memory_order_relaxed);
        atomic_store_explicit(&r->aggregate_buffer_count, 0u, memory_order_relaxed);
        atomic_store_explicit(&r->aggregate_channel_count, 0u, memory_order_relaxed);
        r->logged_aggregate_callback_count = 0u;
        r->logged_aggregate_unmapped_count = 0u;
        atomic_store_explicit(&r->aggregate_callback_gate, 0u, memory_order_release);
        for(unsigned i = 0u; i < r->active_route_count; ++i)
        {
            SoundockSystemTap *tap = r->routes[r->active_route_indices[i]].tap;
            atomic_store_explicit(&tap->callback_gate, 0u, memory_order_release);
        }
        r->last_error = AudioDeviceStart(r->aggregate_id, r->io_proc_id);
    }
    if(r->last_error != noErr)
    {
        SoundockCaptureRoutesStopAggregate(r);
        return false;
    }
    for(unsigned i = 0u; i < r->active_route_count; ++i)
        r->routes[r->active_route_indices[i]].tap->state = kSoundockSystemTapRunning;
    os_log_info(OS_LOG_DEFAULT,
                "Soundock tap aggregate ready aggregate %u taps %u uid %{public}@",
                r->aggregate_id, r->active_route_count, aggregate_uid);
    return true;
}
static uint32_t SoundockCaptureWrite(void *context, const float *source, uint32_t frames)
{
    SoundockCaptureRoute *r = context;
    return SoundockAppRingClientWriteProcess(r->client, r->generation, r->pid, source, frames);
}
SoundockCaptureRoutes *SoundockCaptureRoutesCreate(SoundockAppRingClient *client)
{
    SoundockCaptureRoutes *r = calloc(1, sizeof(*r));
    if (r)
    {
        r->client = client;
        r->aggregate_id = kAudioObjectUnknown;
        SoundockRouteViewInit(&r->microphone_gate);
        atomic_init(&r->aggregate_callback_gate, SOUNDOCK_TAP_CALLBACK_CLOSED);
        atomic_init(&r->aggregate_callback_count, 0u);
        atomic_init(&r->aggregate_unmapped_count, 0u);
        atomic_init(&r->aggregate_buffer_count, 0u);
        atomic_init(&r->aggregate_channel_count, 0u);
    }
    return r;
}
void SoundockCaptureRoutesStop(SoundockCaptureRoutes *r)
{
    if (!r)
        return;
    const bool had_routes = r->count > 0 || r->snapshot.count > 0;
    SoundockCaptureRoutesStopAggregate(r);
    SoundockRouteClose(&r->microphone_gate);
    // Also gate/drain the C fan-out before mutating the route snapshot.
    for (unsigned i = 0; i < r->count; i++)
    {
        SoundockSystemTapDestroy(r->routes[i].tap);
        SoundockTapRingDestroy(r->routes[i].ring);
        SoundockMixerControlDestroy(r->routes[i].control);
        memset(&r->routes[i], 0, sizeof(r->routes[i]));
    }
    r->count = 0;
    r->has_unresolved_process = false;
    memset(&r->snapshot, 0, sizeof(r->snapshot));
    r->failure_flags = 0;
    r->last_error = noErr;
    if (had_routes)
        os_log_info(OS_LOG_DEFAULT, "Soundock routes: clients 0, processes 0 (stopped)");
}
void SoundockCaptureRoutesDestroy(SoundockCaptureRoutes *r)
{
    if (r)
    {
        SoundockCaptureRoutesStop(r);
        free(r);
    }
}
bool SoundockCaptureRoutesConfigure(SoundockCaptureRoutes *r, bool microphone)
{
    if (!r)
        return false;
    SoundockCaptureRoutesStop(r);
    r->microphone = microphone;
    if (!SoundockAppRingClientCopyConsumers(r->client, &r->snapshot))
    {
        r->failure_flags = SOUNDOCK_CAPTURE_ROUTES_FAILURE_MAPPING;
        r->last_error = kAudioHardwareNotReadyError;
        os_log_error(OS_LOG_DEFAULT,
                     "Soundock routes configure failed: consumer mapping unavailable error %d",
                     (int)r->last_error);
        return false;
    }
    bool ok = true;
    NSMutableArray<NSDictionary *> *tap_list = [NSMutableArray array];
    for (unsigned i = 0; i < r->snapshot.count; i++)
    {
        int32_t pid = r->snapshot.clients[i].pid;
        bool exists = false;
        for (unsigned j = 0; j < r->count; j++)
            if (r->routes[j].pid == pid)
                exists = true;
        if (exists)
            continue;
        // A client with no live AudioObjectID cannot be given a tap. Keep it
        // out of the route count so a dead HAL registration does not make the
        // UI report a tap/permission failure for an otherwise valid route.
        SoundockCaptureRoute *route = &r->routes[r->count];
        route->client = r->client;
        route->pid = pid;
        route->generation = r->snapshot.generation;
        route->process = SoundockResolveProcess(pid);
        // Never create a global tap with an empty exclusion after failed resolution.
        if (route->process == kAudioObjectUnknown)
        {
            r->has_unresolved_process = true;
            r->failure_flags |= SOUNDOCK_CAPTURE_ROUTES_FAILURE_PROCESS;
            os_log_error(OS_LOG_DEFAULT,
                         "Soundock route process unavailable pid %d client %u",
                         pid, r->snapshot.clients[i].client_id);
            memset(route, 0, sizeof(*route));
            ok = false;
            continue;
        }
        const uint32_t route_index = r->count++;
        route->ring = SoundockTapRingCreate(SOUNDOCK_ROUTE_FRAMES);
        route->tap = SoundockSystemTapCreate(route->ring, 4096);
        route->control = SoundockMixerControlCreate();
        if (!route->ring || !route->tap || !route->control)
        {
            r->failure_flags |= SOUNDOCK_CAPTURE_ROUTES_FAILURE_ALLOCATION;
            r->last_error = kAudioHardwareUnspecifiedError;
            ok = false;
            continue;
        }
        SoundockMixerControlSetSources(route->control, true, microphone);
        if (!microphone)
            SoundockSystemTapSetSystemOnlyWriter(route->tap, SoundockCaptureWrite, route,
                                                 route->control);
        os_log_info(OS_LOG_DEFAULT,
                    "Soundock route prepare client %u pid %d process-object %u generation %llu",
                    r->snapshot.clients[i].client_id, pid, route->process,
                    route->generation);
        NSString *tap_uid = nil;
        if (@available(macOS 14.2, *))
            tap_uid = SoundockSystemTapPrepareExcludingProcess(route->tap, route->process);
        else
            route->tap->last_error = kAudioHardwareUnsupportedOperationError;
        if (tap_uid != nil)
        {
            [tap_list addObject:@{
                [NSString stringWithUTF8String:kAudioSubTapUIDKey]: tap_uid,
                [NSString stringWithUTF8String:kAudioSubTapDriftCompensationKey]: @NO
            }];
            r->active_route_indices[r->active_route_count++] = route_index;
        }
        else
        {
            r->failure_flags |= SOUNDOCK_CAPTURE_ROUTES_FAILURE_TAP;
            if (r->last_error == noErr)
                r->last_error = SoundockSystemTapGetLastError(route->tap);
            os_log_error(OS_LOG_DEFAULT,
                         "Soundock route tap unavailable pid %d client %u error %d",
                         pid, r->snapshot.clients[i].client_id,
                         (int)SoundockSystemTapGetLastError(route->tap));
            ok = false;
        }
    }
    if(r->active_route_count > 0u)
    {
        const uint32_t aggregate_tap_count = r->active_route_count;
        if(!SoundockCaptureRoutesStartAggregate(r, tap_list))
        {
            r->failure_flags |= SOUNDOCK_CAPTURE_ROUTES_FAILURE_TAP;
            os_log_error(OS_LOG_DEFAULT,
                         "Soundock route aggregate unavailable taps %u error %d",
                         aggregate_tap_count, (int)r->last_error);
            ok = false;
        }
        else
        {
            for(unsigned i = 0u; i < r->active_route_count; ++i)
                r->routes[r->active_route_indices[i]].running = true;
        }
    }
    atomic_store_explicit(&r->microphone_gate.gate, 0, memory_order_release);
    os_log_info(OS_LOG_DEFAULT,
                "Soundock routes: clients %u, processes %u, ready %d failures 0x%x error %d",
                r->snapshot.count, r->count, ok, r->failure_flags, (int)r->last_error);
    return ok;
}
bool SoundockCaptureRoutesChanged(SoundockCaptureRoutes *r)
{
    if (!r)
        return false;
    SoundockConsumerSnapshot snapshot = {0};
    if (!SoundockAppRingClientCopyConsumers(r->client, &snapshot))
        return r->snapshot.generation != 0;
    if (snapshot.generation != r->snapshot.generation ||
        snapshot.revision != r->snapshot.revision ||
        snapshot.count != r->snapshot.count ||
        memcmp(snapshot.clients, r->snapshot.clients, sizeof(snapshot.clients)) != 0)
        return true;
    for (unsigned i = 0; i < r->count; i++)
        if (SoundockResolveProcess(r->routes[i].pid) != r->routes[i].process)
            return true;
    if (++r->retry_ticks >= 5)
    {
        r->retry_ticks = 0;
        if (r->has_unresolved_process)
        {
            // Unresolved identities are omitted from r->count. Retry only
            // when HAL now exposes one of those process objects; otherwise a
            // permanent stale PID would cause a rebuild every five seconds.
            for (unsigned i = 0; i < snapshot.count; i++)
            {
                bool represented = false;
                for (unsigned j = 0; j < r->count; j++)
                    if (r->routes[j].pid == snapshot.clients[i].pid)
                    {
                        represented = true;
                        break;
                    }
                if (!represented && SoundockResolveProcess(snapshot.clients[i].pid) !=
                                     kAudioObjectUnknown)
                    return true;
            }
        }
        for (unsigned i = 0; i < r->count; i++)
            if (!r->routes[i].running)
                return true;
    }
    return false;
}
uint32_t SoundockCaptureRoutesProcessCount(SoundockCaptureRoutes *r) { return r ? r->count : 0; }
uint32_t SoundockCaptureRoutesGetFailureFlags(const SoundockCaptureRoutes *r)
{
    return r ? r->failure_flags : SOUNDOCK_CAPTURE_ROUTES_FAILURE_MAPPING;
}
OSStatus SoundockCaptureRoutesGetLastError(const SoundockCaptureRoutes *r)
{
    return r ? r->last_error : kAudioHardwareUnspecifiedError;
}
void SoundockCaptureRoutesLogDiagnostics(SoundockCaptureRoutes *r)
{
    if(r == NULL)
        return;
    const uint64_t aggregate_callbacks = atomic_load_explicit(
        &r->aggregate_callback_count, memory_order_acquire);
    if(aggregate_callbacks != r->logged_aggregate_callback_count)
    {
        const uint64_t aggregate_unmapped = atomic_load_explicit(
            &r->aggregate_unmapped_count, memory_order_relaxed);
        os_log_info(OS_LOG_DEFAULT,
                    "Soundock tap aggregate diagnostic aggregate %u buffers %u channels %u "
                    "callbacks %llu delta %llu unmapped %llu unmapped-delta %llu",
                    r->aggregate_id,
                    atomic_load_explicit(&r->aggregate_buffer_count, memory_order_relaxed),
                    atomic_load_explicit(&r->aggregate_channel_count, memory_order_relaxed),
                    aggregate_callbacks,
                    aggregate_callbacks - r->logged_aggregate_callback_count,
                    aggregate_unmapped,
                    aggregate_unmapped - r->logged_aggregate_unmapped_count);
        r->logged_aggregate_callback_count = aggregate_callbacks;
        r->logged_aggregate_unmapped_count = aggregate_unmapped;
    }
    for(unsigned i = 0u; i < r->count; ++i)
    {
        SoundockCaptureRoute *route = &r->routes[i];
        SoundockRealtimeSnapshot snapshot = { 0 };
        if(!SoundockSystemTapGetRealtimeSnapshot(route->tap, &snapshot) ||
           snapshot.callback_count == route->logged_callback_count)
            continue;
        const uint64_t callback_delta =
            snapshot.callback_count - route->logged_callback_count;
        const uint64_t written_delta =
            snapshot.written_frame_count - route->logged_written_frame_count;
        route->logged_callback_count = snapshot.callback_count;
        route->logged_written_frame_count = snapshot.written_frame_count;
        os_log_info(OS_LOG_DEFAULT,
                    "Soundock tap diagnostic pid %d process-object %u callbacks %llu "
                    "delta %llu input-frames %llu written-frames %llu written-delta %llu "
                    "rms %.6f peak %.6f",
                    route->pid, route->process,
                    snapshot.callback_count, callback_delta, snapshot.frame_count,
                    snapshot.written_frame_count, written_delta,
                    snapshot.input_rms, snapshot.input_peak);
    }
}
uint32_t SoundockCaptureRoutesWriteMicrophone(void *context, const float *source, uint32_t frames)
{
    SoundockCaptureRoutes *r = context;
    if (!r || !source || frames > 4096 || !SoundockRouteEnter(&r->microphone_gate))
        return 0;
    if (atomic_exchange_explicit(&r->microphone_gate.readers[0], true, memory_order_acquire))
    {
        SoundockRouteLeave(&r->microphone_gate);
        return 0;
    }
    for (unsigned i = 0; i < r->count; i++)
    {
        SoundockCaptureRoute *route = &r->routes[i];
        // Unresolved identity or unavailable tap fails closed, including mic.
        if (!route->running)
            continue;
        uint32_t got = SoundockTapRingReadFrames(route->ring, route->system, frames);
        const SoundockMixerConfiguration config =
            SoundockMixerControlGetConfiguration(route->control);
        SoundockMixerProcess(&config, route->system, got, source, frames, route->mixed, frames);
        SoundockCaptureWrite(route, route->mixed, frames);
    }
    atomic_store_explicit(&r->microphone_gate.readers[0], false, memory_order_release);
    SoundockRouteLeave(&r->microphone_gate);
    return frames;
}
