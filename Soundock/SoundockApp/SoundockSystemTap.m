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
    AudioObjectID aggregate_id;
    AudioDeviceIOProcID io_proc_id;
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
        SoundockRealtimeObserverRecord(
            tap->realtime_observer,
            input_time != NULL && (timestamp_flags & kAudioTimeStampHostTimeValid) != 0u
                ? input_time->mHostTime : 0u,
            input_time != NULL && (timestamp_flags & kAudioTimeStampSampleTimeValid) != 0u
                ? input_time->mSampleTime : 0.0,
            frames,
            timestamp_flags
        );
        const float *source = input_data->mBuffers[0].mData;
        uint32_t offset = 0u;
        while(offset < frames)
        {
            const uint32_t remaining = frames - offset;
            const uint32_t chunk = remaining < tap->max_callback_frames
                ? remaining
                : tap->max_callback_frames;
            if(tap->system_only_writer == NULL)
                (void)SoundockTapRingWriteFrames(tap->ring, source + ((size_t)offset * 2u), chunk);
            SoundockSystemTapWriteSystemOnly(
                tap, source + ((size_t)offset * 2u), chunk);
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
    SoundockRealtimeObserverRecord(
        tap->realtime_observer,
        input_time != NULL && (timestamp_flags & kAudioTimeStampHostTimeValid) != 0u
            ? input_time->mHostTime : 0u,
        input_time != NULL && (timestamp_flags & kAudioTimeStampSampleTimeValid) != 0u
            ? input_time->mSampleTime : 0.0,
        frames,
        timestamp_flags
    );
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
        if(tap->system_only_writer == NULL)
            (void)SoundockTapRingWriteFrames(tap->ring, tap->interleaved_scratch, chunk);
        SoundockSystemTapWriteSystemOnly(
            tap, tap->interleaved_scratch, chunk);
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

bool SoundockSystemTapStartIncludingProcess(
    SoundockSystemTap *tap,
    AudioObjectID process
) API_AVAILABLE(macos(14.2))
{
    if(tap == NULL || process == kAudioObjectUnknown)
    {
        return false;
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
        return false;
    }

    CATapDescription *description =
        [[CATapDescription alloc] initStereoMixdownOfProcesses:@[@(process)]];
    // The fixture verifies that two simultaneous non-exclusive taps return
    // only their specified process. Keep the direction explicit in code and logs.
    description.exclusive = NO;
    description.mixdown = YES;
    description.mono = NO;
    description.name = @"Soundock Inclusive Process Stem Tap";
    description.UUID = [NSUUID UUID];
    description.privateTap = YES;
    description.muteBehavior = CATapUnmuted;
    tap->last_error = AudioHardwareCreateProcessTap(description, &tap->tap_id);
    if(tap->last_error != noErr)
    {
        tap->state = kSoundockSystemTapFailed;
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
        tap->state = kSoundockSystemTapFailed;
        SoundockSystemTapStop(tap);
        tap->state = kSoundockSystemTapFailed;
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
        tap->state = kSoundockSystemTapFailed;
        SoundockSystemTapStop(tap);
        tap->state = kSoundockSystemTapFailed;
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
        tap->state = kSoundockSystemTapFailed;
        SoundockSystemTapStop(tap);
        tap->state = kSoundockSystemTapFailed;
        return false;
    }

    if (!SoundockSystemTapWaitForAggregateAlive(tap->aggregate_id))
    {
        tap->last_error = kAudioHardwareNotReadyError;
        tap->state = kSoundockSystemTapFailed;
        SoundockSystemTapStop(tap);
        tap->state = kSoundockSystemTapFailed;
        return false;
    }

    os_log_info(OS_LOG_DEFAULT,
                "Soundock inclusive tap ready process-object %u tap %u aggregate %u exclusive %d "
                "tap-uid %{public}@ description-uuid %{public}@",
                process, tap->tap_id, tap->aggregate_id, description.exclusive,
                tap_uid, description.UUID.UUIDString);

    if(!SoundockTapRingReset(tap->ring))
    {
        tap->last_error = kAudioHardwareUnspecifiedError;
        tap->state = kSoundockSystemTapFailed;
        SoundockSystemTapStop(tap);
        tap->state = kSoundockSystemTapFailed;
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
        tap->state = kSoundockSystemTapFailed;
        SoundockSystemTapStop(tap);
        tap->state = kSoundockSystemTapFailed;
        return false;
    }
    tap->state = kSoundockSystemTapRunning;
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

// Immutable while callbacks run. One tap per process, one SPSC per HAL client.
typedef struct SoundockCaptureRoute
{
    SoundockAppRingClient *client;
    int32_t pid;
    int32_t peer_pid;
    AudioObjectID process;
    uint64_t generation;
    SoundockSystemTap *tap;
    SoundockTapRing *ring;
    SoundockMixerControl *control;
    float system[4096 * 2];
    float mixed[4096 * 2];
    bool running;
} SoundockCaptureRoute;
struct SoundockCaptureRoutes
{
    SoundockRouteView microphone_gate;
    SoundockAppRingClient *client;
    SoundockConsumerSnapshot snapshot;
    uint32_t count;
    bool has_unresolved_process;
    bool microphone;
    uint32_t retry_ticks;
    uint32_t failure_flags;
    OSStatus last_error;
    SoundockCaptureRoute routes[SOUNDOCK_MAX_CLIENTS];
};
static uint32_t SoundockCaptureForwardStem(
    void *context,
    const float *source,
    uint32_t frames)
{
    SoundockCaptureRoute *r = context;
    return r->peer_pid > 0
        ? SoundockAppRingClientWriteProcess(
            r->client, r->generation, r->peer_pid, source, frames)
        : 0u;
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
    const bool had_routes = r->count > 0 || r->snapshot.count > 0;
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
    for (unsigned i = 0; i < r->snapshot.count; i++)
    {
        int32_t pid = r->snapshot.clients[i].pid;
        bool exists = false;
        for (unsigned j = 0; j < r->count; j++)
            if (r->routes[j].pid == pid)
                exists = true;
        if (exists)
            continue;
        // A client with no live AudioObjectID cannot be given a route. Keep it
        // out of the route count so a stale registration cannot become audio.
        SoundockCaptureRoute *route = &r->routes[r->count];
        route->client = r->client;
        route->pid = pid;
        route->generation = r->snapshot.generation;
        route->process = SoundockResolveProcess(pid);
        // Never create a process tap after failed identity resolution.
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
        r->count++;
        route->control = SoundockMixerControlCreate();
        if (!route->control)
        {
            r->failure_flags |= SOUNDOCK_CAPTURE_ROUTES_FAILURE_ALLOCATION;
            r->last_error = kAudioHardwareUnspecifiedError;
            ok = false;
        }
        os_log_info(OS_LOG_DEFAULT,
                    "Soundock route prepare client %u pid %d process-object %u generation %llu",
                    r->snapshot.clients[i].client_id, pid, route->process,
                    route->generation);
    }

    if(r->count > SOUNDOCK_CAPTURE_ROUTE_PROCESS_LIMIT)
    {
        r->failure_flags |= SOUNDOCK_CAPTURE_ROUTES_FAILURE_PROCESS_LIMIT;
        r->last_error = kAudioHardwareUnsupportedOperationError;
        ok = false;
        os_log_error(OS_LOG_DEFAULT,
                     "Soundock route process limit exceeded processes %u limit %u",
                     r->count, SOUNDOCK_CAPTURE_ROUTE_PROCESS_LIMIT);
    }
    else if(ok && r->count == 1u)
    {
        SoundockCaptureRoute *route = &r->routes[0];
        SoundockMixerControlSetSources(route->control, false, microphone);
        // There is no other process stem to deliver. With a microphone the
        // AUHAL callback writes mic-only; without one the client stays silent.
        route->running = true;
    }
    else if(ok && r->count == 2u)
    {
        for(unsigned i = 0u; i < r->count; ++i)
        {
            SoundockCaptureRoute *route = &r->routes[i];
            route->peer_pid = r->routes[1u - i].pid;
            route->ring = SoundockTapRingCreate(SOUNDOCK_ROUTE_FRAMES);
            route->tap = SoundockSystemTapCreate(route->ring, 4096u);
            if(!route->ring || !route->tap)
            {
                r->failure_flags |= SOUNDOCK_CAPTURE_ROUTES_FAILURE_ALLOCATION;
                r->last_error = kAudioHardwareUnspecifiedError;
                ok = false;
                break;
            }
            SoundockMixerControlSetSources(route->control, true, microphone);
            if(!microphone)
            {
                SoundockSystemTapSetSystemOnlyWriter(
                    route->tap,
                    SoundockCaptureForwardStem,
                    route,
                    route->control);
            }
            if(@available(macOS 14.2, *))
            {
                route->running = SoundockSystemTapStartIncludingProcess(
                    route->tap, route->process);
            }
            else
            {
                r->last_error = kAudioHardwareUnsupportedOperationError;
            }
            if(!route->running)
            {
                r->failure_flags |= SOUNDOCK_CAPTURE_ROUTES_FAILURE_TAP;
                if(r->last_error == noErr)
                {
                    r->last_error = SoundockSystemTapGetLastError(route->tap);
                }
                os_log_error(OS_LOG_DEFAULT,
                             "Soundock inclusive route unavailable pid %d peer %d error %d",
                             route->pid, route->peer_pid,
                             (int)SoundockSystemTapGetLastError(route->tap));
                ok = false;
                break;
            }
        }
        if(!ok)
        {
            // Cross-routing is all-or-nothing. A single surviving direction
            // would create surprising one-way sharing and incomplete feedback protection.
            for(unsigned i = 0u; i < r->count; ++i)
            {
                SoundockSystemTapStop(r->routes[i].tap);
                r->routes[i].running = false;
            }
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
        SoundockCaptureRoute *destination = &r->routes[i];
        if (!destination->running)
            continue;
        uint32_t got = 0u;
        if(r->count == 2u)
        {
            SoundockCaptureRoute *source_route = &r->routes[1u - i];
            if(!source_route->running)
                continue;
            got = SoundockTapRingReadFrames(
                source_route->ring, destination->system, frames);
        }
        const SoundockMixerConfiguration config =
            SoundockMixerControlGetConfiguration(destination->control);
        SoundockMixerProcess(
            &config,
            got > 0u ? destination->system : NULL,
            got,
            source,
            frames,
            destination->mixed,
            frames);
        (void)SoundockAppRingClientWriteProcess(
            destination->client,
            destination->generation,
            destination->pid,
            destination->mixed,
            frames);
    }
    atomic_store_explicit(&r->microphone_gate.readers[0], false, memory_order_release);
    SoundockRouteLeave(&r->microphone_gate);
    return frames;
}
