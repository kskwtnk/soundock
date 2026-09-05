#import "SoundockSystemTap.h"

#import <CoreAudio/AudioHardwareTapping.h>
#import <CoreAudio/CATapDescription.h>
#import <Foundation/Foundation.h>

#include <math.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdlib.h>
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

static NSArray<NSNumber *> *SoundockSystemTapVirtualInputConsumers(
    NSString *virtual_device_uid
)
{
    if(virtual_device_uid == nil || virtual_device_uid.length == 0u)
    {
        return @[];
    }
    AudioObjectPropertyAddress list_address = {
        kAudioHardwarePropertyProcessObjectList,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain
    };
    UInt32 list_size = 0u;
    if(AudioObjectGetPropertyDataSize(
        kAudioObjectSystemObject, &list_address, 0u, NULL, &list_size) != noErr ||
       list_size == 0u || list_size % sizeof(AudioObjectID) != 0u)
    {
        return @[];
    }
    const UInt32 allocated_size = list_size;
    AudioObjectID *process_ids = malloc(allocated_size);
    if(process_ids == NULL)
    {
        return @[];
    }
    if(AudioObjectGetPropertyData(
        kAudioObjectSystemObject,
        &list_address,
        0u,
        NULL,
        &list_size,
        process_ids) != noErr ||
       list_size > allocated_size ||
       list_size % sizeof(AudioObjectID) != 0u)
    {
        free(process_ids);
        return @[];
    }

    const uint32_t process_count = list_size / sizeof(AudioObjectID);
    NSMutableArray<NSNumber *> *matches = [NSMutableArray array];
    AudioObjectPropertyAddress running_input_address = {
        kAudioProcessPropertyIsRunningInput,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain
    };
    AudioObjectPropertyAddress input_devices_address = {
        kAudioProcessPropertyDevices,
        kAudioObjectPropertyScopeInput,
        kAudioObjectPropertyElementMain
    };
    for(uint32_t index = 0u; index < process_count; ++index)
    {
        UInt32 running_input = 0u;
        UInt32 running_input_size = sizeof(running_input);
        if(AudioObjectGetPropertyData(process_ids[index], &running_input_address,
            0u, NULL, &running_input_size, &running_input) != noErr ||
           running_input == 0u)
        {
            continue;
        }
        UInt32 input_devices_size = 0u;
        if(AudioObjectGetPropertyDataSize(process_ids[index], &input_devices_address,
            0u, NULL, &input_devices_size) != noErr || input_devices_size == 0u ||
           input_devices_size % sizeof(AudioObjectID) != 0u)
        {
            continue;
        }
        AudioObjectID *input_devices = malloc(input_devices_size);
        if(input_devices == NULL)
        {
            continue;
        }
        const UInt32 allocated_input_devices_size = input_devices_size;
        const OSStatus status = AudioObjectGetPropertyData(
            process_ids[index], &input_devices_address, 0u, NULL,
            &input_devices_size, input_devices);
        if(status == noErr && input_devices_size <= allocated_input_devices_size &&
           input_devices_size % sizeof(AudioObjectID) == 0u)
        {
            const uint32_t input_device_count = input_devices_size / sizeof(AudioObjectID);
            for(uint32_t device_index = 0u;
                device_index < input_device_count; ++device_index)
            {
                AudioObjectPropertyAddress uid_address = {
                    kAudioDevicePropertyDeviceUID,
                    kAudioObjectPropertyScopeGlobal,
                    kAudioObjectPropertyElementMain
                };
                CFStringRef device_uid_ref = NULL;
                UInt32 device_uid_size = sizeof(device_uid_ref);
                if(AudioObjectGetPropertyData(input_devices[device_index], &uid_address,
                    0u, NULL, &device_uid_size, &device_uid_ref) == noErr &&
                   device_uid_ref != NULL)
                {
                    NSString *device_uid = CFBridgingRelease(device_uid_ref);
                    if([device_uid isEqualToString:virtual_device_uid])
                    {
                        [matches addObject:@(process_ids[index])];
                        break;
                    }
                }
            }
        }
        free(input_devices);
    }
    free(process_ids);
    return [matches sortedArrayUsingSelector:@selector(compare:)];
}

static void SoundockSystemTapWriteSystemOnly(
    SoundockSystemTap *tap,
    const float *source,
    uint32_t frame_count
)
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
    if((gate & SOUNDOCK_TAP_CALLBACK_CLOSED) != 0u ||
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
            (void)SoundockTapRingWriteFrames(
                tap->ring, source + ((size_t)offset * 2u), chunk);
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

bool SoundockSystemTapStartGlobalExcludingVirtualInputConsumers(
    SoundockSystemTap *tap,
    const char *virtual_device_uid
) API_AVAILABLE(macos(14.2))
{
    if(tap == NULL || virtual_device_uid == NULL || virtual_device_uid[0] == '\0')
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

    NSString *virtual_uid = [NSString stringWithUTF8String:virtual_device_uid];
    if(virtual_uid == nil || virtual_uid.length == 0u)
    {
        tap->last_error = kAudioHardwareBadObjectError;
        tap->state = kSoundockSystemTapFailed;
        return false;
    }
    NSArray<NSNumber *> *processes = SoundockSystemTapVirtualInputConsumers(virtual_uid);

    CATapDescription *description =
        [[CATapDescription alloc] initStereoGlobalTapButExcludeProcesses:processes];
    description.name = @"Soundock Global System Audio Tap";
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
    NSString *aggregate_uid = [NSString stringWithFormat:
        @"com.kskwtnk.soundock.tap.%@", [NSUUID UUID].UUIDString];
    NSDictionary *aggregate_description = @{
        [NSString stringWithUTF8String:kAudioAggregateDeviceNameKey]:
            @"Soundock Private Tap Device",
        [NSString stringWithUTF8String:kAudioAggregateDeviceUIDKey]: aggregate_uid,
        [NSString stringWithUTF8String:kAudioAggregateDeviceIsPrivateKey]: @YES,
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

uint64_t SoundockSystemTapVirtualInputConsumerSignature(
    const char *virtual_device_uid
)
{
    if(virtual_device_uid == NULL || virtual_device_uid[0] == '\0')
    {
        return 0u;
    }
    NSString *virtual_uid = [NSString stringWithUTF8String:virtual_device_uid];
    if(virtual_uid == nil)
    {
        return 0u;
    }
    const NSArray<NSNumber *> *processes =
        SoundockSystemTapVirtualInputConsumers(virtual_uid);
    uint64_t signature = UINT64_C(1469598103934665603);
    for(NSNumber *process in processes)
    {
        signature ^= process.unsignedIntValue;
        signature *= UINT64_C(1099511628211);
    }
    // Differentiate no matching process from an unlikely hash collision.
    signature ^= processes.count;
    return signature;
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
    return tap == NULL ? kAudioHardwareIllegalOperationError : tap->last_error;
}

bool SoundockSystemTapGetRealtimeSnapshot(
    const SoundockSystemTap *tap,
    SoundockRealtimeSnapshot *snapshot
)
{
    return tap != NULL && SoundockRealtimeObserverGetSnapshot(
        tap->realtime_observer, snapshot);
}
