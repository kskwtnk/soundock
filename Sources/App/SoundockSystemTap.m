#import "SoundockSystemTap.h"

#import <CoreAudio/AudioHardwareTapping.h>
#import <CoreAudio/CATapDescription.h>
#import <Foundation/Foundation.h>

#include <math.h>
#include <mach/mach_time.h>
#include <os/log.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct SoundockSystemTap {
    SoundockTapRing *ring;
    AudioObjectID tap_id;
    AudioObjectID aggregate_id;
    AudioDeviceIOProcID io_proc_id;
    float *interleaved_scratch;
    float *system_only_scratch;
    uint32_t max_callback_frames;
    bool source_interleaved;
    OSStatus last_error;
    _Atomic(uint64_t) callback_gate;
    SoundockRealtimeObserver *realtime_observer;
    SoundockSystemTapFrameWriter system_only_writer;
    void *system_only_writer_context;
    SoundockMixerControl *system_only_mixer_control;
};

#define SOUNDOCK_TAP_CALLBACK_CLOSED (UINT64_C(1) << 63u)
#define SOUNDOCK_TAP_CALLBACK_ACTIVE_MASK (SOUNDOCK_TAP_CALLBACK_CLOSED - UINT64_C(1))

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

static void SoundockSystemTapWriteSystemOnly(SoundockSystemTap *tap, const float *source,
                                             uint32_t frame_count)
{
    if(tap->system_only_writer == NULL ||
       tap->system_only_mixer_control == NULL || source == NULL ||
       frame_count == 0u)
    {
        return;
    }
    const SoundockMixerConfiguration configuration =
        SoundockMixerControlGetConfiguration(tap->system_only_mixer_control);
    SoundockMixerProcess(&configuration, source, frame_count, NULL, 0u,
        tap->system_only_scratch, frame_count);
    (void)tap->system_only_writer(tap->system_only_writer_context,
        tap->system_only_scratch, frame_count);
}

static void SoundockSystemTapWriteFrames(
    SoundockSystemTap *tap, const float *source, uint32_t frames,
    const AudioTimeStamp *input_time, uint32_t offset)
{
    (void)input_time;
    (void)offset;
    if(tap->system_only_writer == NULL)
        (void)SoundockTapRingWriteFrames(tap->ring, source, frames);
    SoundockSystemTapWriteSystemOnly(tap, source, frames);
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

    if(tap->source_interleaved)
    {
        if(input_data->mNumberBuffers < 1u ||
           input_data->mBuffers[0].mData == NULL ||
           input_data->mBuffers[0].mNumberChannels != 2u ||
           input_data->mBuffers[0].mDataByteSize % (2u * sizeof(float)) != 0u)
        {
            (void)atomic_fetch_sub_explicit(
                &tap->callback_gate, UINT64_C(1), memory_order_release);
            return noErr;
        }
        const uint32_t frames = input_data->mBuffers[0].mDataByteSize /
            (2u * (uint32_t)sizeof(float));
        const uint32_t timestamp_flags = input_time != NULL ? input_time->mFlags : 0u;
#if DEBUG
        SoundockRealtimeObserverRecordPCM(
            tap->realtime_observer,
            input_time != NULL && (timestamp_flags & kAudioTimeStampHostTimeValid) != 0u
                ? input_time->mHostTime : 0u,
            input_time != NULL && (timestamp_flags & kAudioTimeStampSampleTimeValid) != 0u
                ? input_time->mSampleTime : 0.0,
            frames,
            timestamp_flags,
            input_data->mBuffers[0].mData,
            2u
        );
#else
        SoundockRealtimeObserverRecord(
            tap->realtime_observer,
            input_time != NULL && (timestamp_flags & kAudioTimeStampHostTimeValid) != 0u
                ? input_time->mHostTime : 0u,
            input_time != NULL && (timestamp_flags & kAudioTimeStampSampleTimeValid) != 0u
                ? input_time->mSampleTime : 0.0,
            frames,
            timestamp_flags);
#endif
        const float *source = input_data->mBuffers[0].mData;
        uint32_t offset = 0u;
        while(offset < frames)
        {
            const uint32_t remaining = frames - offset;
            const uint32_t chunk = remaining < tap->max_callback_frames
                ? remaining
                : tap->max_callback_frames;
            SoundockSystemTapWriteFrames(
                tap, source + ((size_t)offset * 2u), chunk, input_time, offset);
            offset += chunk;
        }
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
    const uint32_t timestamp_flags = input_time != NULL ? input_time->mFlags : 0u;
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
            tap->interleaved_scratch[(size_t)frame * 2u] = left[offset + frame];
            tap->interleaved_scratch[(size_t)frame * 2u + 1u] = right[offset + frame];
        }
#if DEBUG
        SoundockRealtimeObserverRecordPCM(
            tap->realtime_observer,
            input_time != NULL && (timestamp_flags & kAudioTimeStampHostTimeValid) != 0u
                ? input_time->mHostTime : 0u,
            input_time != NULL && (timestamp_flags & kAudioTimeStampSampleTimeValid) != 0u
                ? input_time->mSampleTime + (double)offset : 0.0,
            chunk,
            timestamp_flags,
            tap->interleaved_scratch,
            2u);
#else
        SoundockRealtimeObserverRecord(
            tap->realtime_observer,
            input_time != NULL && (timestamp_flags & kAudioTimeStampHostTimeValid) != 0u
                ? input_time->mHostTime : 0u,
            input_time != NULL && (timestamp_flags & kAudioTimeStampSampleTimeValid) != 0u
                ? input_time->mSampleTime + (double)offset : 0.0,
            chunk,
            timestamp_flags);
#endif
        SoundockSystemTapWriteFrames(tap, tap->interleaved_scratch, chunk, input_time, offset);
        offset += chunk;
    }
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
    tap->aggregate_id = kAudioObjectUnknown;
    tap->max_callback_frames = max_callback_frames;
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
    if(tap->aggregate_id != kAudioObjectUnknown && tap->io_proc_id != NULL)
    {
        (void)AudioDeviceStop(tap->aggregate_id, tap->io_proc_id);
        (void)AudioDeviceDestroyIOProcID(tap->aggregate_id, tap->io_proc_id);
    }
    tap->io_proc_id = NULL;
    while((atomic_load_explicit(&tap->callback_gate, memory_order_acquire) &
           SOUNDOCK_TAP_CALLBACK_ACTIVE_MASK) != 0u)
    {
        (void)sched_yield();
    }
    if(tap->aggregate_id != kAudioObjectUnknown)
    {
        (void)AudioHardwareDestroyAggregateDevice(tap->aggregate_id);
    }
    tap->aggregate_id = kAudioObjectUnknown;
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

bool SoundockSystemTapStart(
    SoundockSystemTap *tap,
    const AudioObjectID *processes,
    uint32_t process_count,
    SoundockSystemTapSelection selection
) API_AVAILABLE(macos(14.2))
{
    if(tap == NULL)
        return false;
    // A rejected reconfiguration must not leave an older, potentially broader
    // capture running when the caller expected a new exclusion list.
    SoundockSystemTapStop(tap);
    if((selection != SoundockSystemTapIncludeProcesses &&
        selection != SoundockSystemTapExcludeProcesses) ||
       (process_count > 0u && processes == NULL) ||
       (selection == SoundockSystemTapIncludeProcesses && process_count == 0u))
    {
        tap->last_error = kAudioHardwareIllegalOperationError;
        return false;
    }
    SoundockRealtimeObserverReset(tap->realtime_observer);
    tap->last_error = noErr;
    if(@available(macOS 14.2, *))
    {
        // Process taps are available on this deployment path.
    }
    else
    {
        tap->last_error = kAudioHardwareUnsupportedOperationError;
        return false;
    }

    NSMutableArray<NSNumber *> *process_objects =
        [NSMutableArray arrayWithCapacity:process_count];
    for(uint32_t index = 0u; index < process_count; ++index)
    {
        if(processes[index] == kAudioObjectUnknown)
        {
            tap->last_error = kAudioHardwareBadObjectError;
            return false;
        }
        [process_objects addObject:@(processes[index])];
    }
    const bool exclusive = selection == SoundockSystemTapExcludeProcesses;
    CATapDescription *description = exclusive
        ? [[CATapDescription alloc] initStereoGlobalTapButExcludeProcesses:process_objects]
        : [[CATapDescription alloc] initStereoMixdownOfProcesses:process_objects];
    description.exclusive = exclusive;
    description.mixdown = YES;
    description.mono = NO;
    description.name = exclusive
        ? @"Soundock Global Mix Tap" : @"Soundock Active Consumer Mix Tap";
    description.UUID = [NSUUID UUID];
    description.privateTap = YES;
    description.muteBehavior = CATapUnmuted;
    tap->last_error = AudioHardwareCreateProcessTap(description, &tap->tap_id);
    if(tap->last_error != noErr)
    {
        return false;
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
        SoundockSystemTapStop(tap);
        return false;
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
        SoundockSystemTapStop(tap);
        return false;
    }
    NSString *tap_uid = CFBridgingRelease(tap_uid_ref);
    NSString *tap_namespace = NSBundle.mainBundle.bundleIdentifier
        ?: @"com.kskwtnk.soundock";
    NSString *aggregate_uid = [NSString stringWithFormat:
        @"%@.tap.%@", tap_namespace, [NSUUID UUID].UUIDString];
    NSDictionary *aggregate_description = @{
        [NSString stringWithUTF8String:kAudioAggregateDeviceNameKey]:
            @"Soundock Private Tap Device",
        [NSString stringWithUTF8String:kAudioAggregateDeviceUIDKey]: aggregate_uid,
        [NSString stringWithUTF8String:kAudioAggregateDeviceIsPrivateKey]: @YES,
        [NSString stringWithUTF8String:kAudioAggregateDeviceIsStackedKey]: @NO,
        // Start the aggregate explicitly after its alive state is confirmed.
        // TapAutoStart=YES makes AudioDeviceStart wait for the first tapped
        // sample, which can deadlock route construction while the system is
        // silent. It is not required when the tap is started explicitly.
        [NSString stringWithUTF8String:kAudioAggregateDeviceTapAutoStartKey]: @NO,
        [NSString stringWithUTF8String:kAudioAggregateDeviceTapListKey]: @[
            @{
                [NSString stringWithUTF8String:kAudioSubTapUIDKey]: tap_uid,
                [NSString stringWithUTF8String:kAudioSubTapDriftCompensationKey]: @NO
            }
        ]
    };
    tap->last_error = AudioHardwareCreateAggregateDevice(
        (__bridge CFDictionaryRef)aggregate_description, &tap->aggregate_id);
    if(tap->last_error != noErr)
    {
        SoundockSystemTapStop(tap);
        return false;
    }

    if (!SoundockSystemTapWaitForAggregateAlive(tap->aggregate_id))
    {
        tap->last_error = kAudioHardwareNotReadyError;
        SoundockSystemTapStop(tap);
        return false;
    }

    os_log_info(OS_LOG_DEFAULT,
                "Soundock tap ready processes %u tap %u aggregate %u exclusive %d "
                "tap-uid %{public}@ description-uuid %{public}@",
                process_count, tap->tap_id, tap->aggregate_id, description.exclusive,
                tap_uid, description.UUID.UUIDString);

    if(!SoundockTapRingReset(tap->ring))
    {
        tap->last_error = kAudioHardwareUnspecifiedError;
        SoundockSystemTapStop(tap);
        return false;
    }
    tap->last_error = AudioDeviceCreateIOProcID(
        tap->aggregate_id, SoundockSystemTapIOProc, tap, &tap->io_proc_id);
    if(tap->last_error == noErr)
    {
        atomic_store_explicit(&tap->callback_gate, UINT64_C(0), memory_order_release);
        tap->last_error = AudioDeviceStart(tap->aggregate_id, tap->io_proc_id);
    }
    if(tap->last_error != noErr)
    {
        SoundockSystemTapStop(tap);
        return false;
    }
    return true;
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
    if(tap->io_proc_id != NULL) return;
    tap->system_only_writer = writer;
    tap->system_only_writer_context = writer_context;
    tap->system_only_mixer_control = mixer_control;
}

OSStatus SoundockSystemTapGetLastError(const SoundockSystemTap *tap)
{
    return tap == NULL ? kAudioHardwareUnspecifiedError : tap->last_error;
}

// Immutable while callbacks run. One inclusive tap produces one common mix;
// the driver copies its canonical ring block to every client in the cycle.
typedef struct SoundockCommonCaptureRoute
{
    SoundockAppRingClient *client;
    uint64_t generation;
    SoundockSystemTap *tap;
    SoundockTapRing *ring;
    SoundockMixerControl *control;
    SoundockRealtimeObserver *mix_observer;
    float system[4096 * 2];
    float mixed[4096 * 2];
    bool running;
} SoundockCommonCaptureRoute;
struct SoundockCaptureRoutes
{
    SoundockRouteView microphone_gate;
    SoundockAppRingClient *client;
    SoundockConsumerSnapshot snapshot;
    uint32_t count;
    int32_t pids[SOUNDOCK_MAX_CLIENTS];
    AudioObjectID processes[SOUNDOCK_MAX_CLIENTS];
    SoundockCommonCaptureRoute common;
};
static uint32_t SoundockCaptureForwardCommonMix(
    void *context,
    const float *source,
    uint32_t frames)
{
    SoundockCommonCaptureRoute *route = context;
#if DEBUG
    SoundockRealtimeObserverRecordPCM(
        route->mix_observer,
        mach_absolute_time(),
        0.0,
        frames,
        kAudioTimeStampHostTimeValid,
        source,
        2u);
#endif
    return SoundockAppRingClientWriteCommon(
        route->client, route->generation, source, frames);
}
SoundockCaptureRoutes *SoundockCaptureRoutesCreate(SoundockAppRingClient *client)
{
    SoundockCaptureRoutes *r = calloc(1, sizeof(*r));
    if (r)
    {
        r->client = client;
        SoundockRouteViewInit(&r->microphone_gate);
    }
    return r;
}
void SoundockCaptureRoutesStop(SoundockCaptureRoutes *r)
{
    if (!r)
        return;
    const bool had_routes = r->snapshot.count > 0;
    SoundockRouteClose(&r->microphone_gate);
    SoundockSystemTapDestroy(r->common.tap);
    SoundockTapRingDestroy(r->common.ring);
    SoundockMixerControlDestroy(r->common.control);
    SoundockRealtimeObserverDestroy(r->common.mix_observer);
    memset(&r->common, 0, sizeof(r->common));
    memset(&r->snapshot, 0, sizeof(r->snapshot));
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
bool SoundockCaptureRoutesGetDiagnostics(
    SoundockCaptureRoutes *r,
    SoundockCaptureDiagnosticsSnapshot *snapshot)
{
    if(!r || !snapshot)
        return false;
    memset(snapshot, 0, sizeof(*snapshot));
    snapshot->consumers = r->snapshot;
    snapshot->process_count = r->count;
    memcpy(snapshot->process_pids, r->pids, sizeof(r->pids));
    memcpy(snapshot->process_object_ids, r->processes, sizeof(r->processes));
    snapshot->tap_to_microphone_ring = SoundockTapRingGetStats(r->common.ring);
    snapshot->app_to_driver_rings = SoundockAppRingClientGetMixedStats(r->client);
    snapshot->app_to_driver_client_ring_count = SoundockAppRingClientCopyClientStats(
        r->client,
        snapshot->app_to_driver_client_rings,
        SOUNDOCK_MAX_CLIENTS);
    const bool tap_ready = r->common.tap != NULL &&
        SoundockRealtimeObserverGetSnapshot(
            r->common.tap->realtime_observer, &snapshot->process_tap);
    const bool mix_ready = r->common.mix_observer != NULL &&
        SoundockRealtimeObserverGetSnapshot(
            r->common.mix_observer, &snapshot->common_mix);
    return tap_ready && mix_ready;
}

uint32_t SoundockCaptureMixDestinations(
    const SoundockCaptureMixDestination *destinations, uint32_t destination_count,
    uint64_t generation, const SoundockMixerConfiguration *configuration,
    const SoundockMixerSource *sources, uint32_t source_count,
    const float *microphone, uint32_t microphone_frames,
    float *scratch, uint32_t frame_count)
{
    if (!destinations || !destination_count || !generation || !configuration ||
        !scratch || !frame_count || frame_count > 4096u || (source_count && !sources))
        return 0u;
    // Reject incomplete plans before writing any destination.
    for (uint32_t i = 0u; i < destination_count; ++i)
        if (!destinations[i].client || (source_count && !destinations[i].selected_sources) ||
            !SoundockAppRingClientHasGeneration(destinations[i].client, generation))
            return 0u;
    uint32_t written = frame_count;
    for (uint32_t i = 0u; i < destination_count; ++i)
    {
        if (!SoundockMixerProcessSelectedSources(
                configuration, sources, destinations[i].selected_sources, source_count,
                microphone, microphone_frames, scratch, frame_count))
            return 0u;
#if DEBUG
        SoundockRealtimeObserverRecordPCM(
            destinations[i].mix_observer, mach_absolute_time(), 0.0, frame_count,
            kAudioTimeStampHostTimeValid, scratch, 2u);
#endif
        const uint32_t current = SoundockAppRingClientWriteCommon(
            destinations[i].client, generation, scratch, frame_count);
        if (current < written)
            written = current;
    }
    return written;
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
    SoundockCommonCaptureRoute *route = &r->common;
    if(!route->running)
    {
        atomic_store_explicit(&r->microphone_gate.readers[0], false, memory_order_release);
        SoundockRouteLeave(&r->microphone_gate);
        return 0;
    }
    const uint32_t got = SoundockTapRingReadFrames(route->ring, route->system, frames);
    const SoundockMixerConfiguration config =
        SoundockMixerControlGetConfiguration(route->control);
    const SoundockMixerSource system = {got > 0u ? route->system : NULL, got};
    const bool selected = true;
    const SoundockCaptureMixDestination destination = {
        route->client, &selected, route->mix_observer};
    const uint32_t written = SoundockCaptureMixDestinations(
        &destination, 1u, route->generation, &config, &system, 1u,
        source, frames, route->mixed, frames);
    atomic_store_explicit(&r->microphone_gate.readers[0], false, memory_order_release);
    SoundockRouteLeave(&r->microphone_gate);
    return written;
}

struct SoundockInputCaptureGraph
{
    SoundockCaptureRoutes **routes;
    AudioObjectID *processes;
    bool *selection;
    uint32_t destination_count;
    uint32_t process_count;
    uint64_t generation;
    bool microphone;
};

static uint32_t SoundockInputCaptureForward(void *context, const float *source, uint32_t frames)
{
    SoundockCaptureRoutes *routes = context;
    if (!SoundockRouteEnter(&routes->microphone_gate))
        return 0u;
    const uint32_t written = SoundockCaptureForwardCommonMix(&routes->common, source, frames);
    SoundockRouteLeave(&routes->microphone_gate);
    return written;
}

SoundockInputCaptureGraph *SoundockInputCaptureGraphCreate(
    SoundockAppRingClient *const *clients, uint32_t destination_count, uint64_t generation,
    const AudioObjectID *processes, uint32_t process_count, const bool *selection, bool microphone)
{
    if (!clients || !destination_count || !generation ||
        (process_count && (!processes || !selection)) ||
        (size_t)destination_count > SIZE_MAX / (process_count ? process_count : 1u))
        return NULL;
    SoundockInputCaptureGraph *graph = calloc(1u, sizeof(*graph));
    if (!graph)
        return NULL;
    graph->destination_count = destination_count;
    graph->process_count = process_count;
    graph->generation = generation;
    graph->microphone = microphone;
    graph->routes = calloc(destination_count, sizeof(*graph->routes));
    if (process_count)
    {
        graph->processes = malloc((size_t)process_count * sizeof(*processes));
        graph->selection = malloc((size_t)destination_count * process_count * sizeof(*selection));
    }
    if (!graph->routes || (process_count && (!graph->processes || !graph->selection)))
        goto fail;
    if (process_count)
    {
        memcpy(graph->processes, processes, (size_t)process_count * sizeof(*processes));
        memcpy(graph->selection, selection, (size_t)destination_count * process_count * sizeof(*selection));
    }
    for (uint32_t i = 0u; i < destination_count; ++i)
    {
        if (!clients[i] || !SoundockAppRingClientHasGeneration(clients[i], generation))
            goto fail;
        graph->routes[i] = SoundockCaptureRoutesCreate(clients[i]);
        if (!graph->routes[i])
            goto fail;
    }
    return graph;
fail:
    SoundockInputCaptureGraphDestroy(graph);
    return NULL;
}

bool SoundockInputCaptureGraphStart(SoundockInputCaptureGraph *graph)
{
    if (!graph)
        return false;
    AudioObjectID *selected = graph->process_count ?
        calloc(graph->process_count, sizeof(*selected)) : NULL;
    if (graph->process_count && !selected)
        return false;
    bool ok = true;
    for (uint32_t i = 0u; i < graph->destination_count && ok; ++i)
    {
        SoundockCaptureRoutes *routes = graph->routes[i];
        SoundockCommonCaptureRoute *route = &routes->common;
        uint32_t count = 0u;
        for (uint32_t j = 0u; j < graph->process_count; ++j)
            if (graph->selection[(size_t)i * graph->process_count + j])
                selected[count++] = graph->processes[j];
        routes->count = count < SOUNDOCK_MAX_CLIENTS ? count : SOUNDOCK_MAX_CLIENTS;
        for (uint32_t j = 0u; j < routes->count; ++j)
        {
            routes->processes[j] = selected[j];
            AudioObjectPropertyAddress address = {
                kAudioProcessPropertyPID, kAudioObjectPropertyScopeGlobal,
                kAudioObjectPropertyElementMain};
            UInt32 size = sizeof(routes->pids[j]);
            (void)AudioObjectGetPropertyData(selected[j], &address, 0u, NULL,
                                             &size, &routes->pids[j]);
        }
        route->client = routes->client;
        route->generation = graph->generation;
        route->control = SoundockMixerControlCreate();
        route->mix_observer = SoundockRealtimeObserverCreate();
        route->ring = SoundockTapRingCreate(SOUNDOCK_ROUTE_FRAMES);
        if (!route->control || !route->mix_observer || !route->ring ||
            !SoundockAppRingClientCopyConsumers(route->client, &routes->snapshot) ||
            routes->snapshot.generation != graph->generation ||
            !SoundockAppRingClientHasGeneration(route->client, graph->generation))
        {
            ok = false;
            break;
        }
        SoundockMixerControlSetSources(route->control, count != 0u, graph->microphone);
        if (count)
        {
            route->tap = SoundockSystemTapCreate(route->ring, 4096u);
            if (!route->tap)
            {
                ok = false;
                break;
            }
            if (!graph->microphone)
                SoundockSystemTapSetSystemOnlyWriter(
                    route->tap, SoundockInputCaptureForward, routes, route->control);
            if (@available(macOS 14.2, *))
                route->running = SoundockSystemTapStart(
                    route->tap, selected, count, SoundockSystemTapIncludeProcesses);
            if (!route->running)
            {
                ok = false;
                break;
            }
        }
        else
            route->running = true;
    }
    free(selected);
    return ok;
}

void SoundockInputCaptureGraphActivate(SoundockInputCaptureGraph *graph)
{
    if (graph)
        for (uint32_t i = 0u; i < graph->destination_count; ++i)
            SoundockRouteOpen(&graph->routes[i]->microphone_gate);
}

uint32_t SoundockInputCaptureGraphWriteMicrophone(void *context, const float *source, uint32_t frames)
{
    SoundockInputCaptureGraph *graph = context;
    if (!graph || !source || !graph->microphone)
        return 0u;
    uint32_t written = frames;
    for (uint32_t i = 0u; i < graph->destination_count; ++i)
    {
        const uint32_t count = SoundockCaptureRoutesWriteMicrophone(graph->routes[i], source, frames);
        if (count < written)
            written = count;
    }
    return written;
}

bool SoundockInputCaptureGraphGetDiagnostics(
    SoundockInputCaptureGraph *graph, SoundockCaptureDiagnosticsSnapshot *snapshot)
{
    return graph && graph->destination_count &&
        SoundockCaptureRoutesGetDiagnostics(graph->routes[0], snapshot);
}

void SoundockInputCaptureGraphDestroy(SoundockInputCaptureGraph *graph)
{
    if (!graph)
        return;
    if (graph->routes)
        for (uint32_t i = 0u; i < graph->destination_count; ++i)
            SoundockCaptureRoutesDestroy(graph->routes[i]);
    free(graph->routes);
    free(graph->processes);
    free(graph->selection);
    free(graph);
}
