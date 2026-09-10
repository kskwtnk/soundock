#import <AudioToolbox/AudioToolbox.h>
#import <CoreAudio/AudioHardwareTapping.h>
#import <CoreAudio/CATapDescription.h>
#import <Foundation/Foundation.h>

#include <math.h>
#include <sched.h>
#include <signal.h>
#include <spawn.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

#define SOUNDOCK_PROBE_RATE 48000u
#define SOUNDOCK_PROBE_SECONDS 12u
#define SOUNDOCK_PROBE_CAPACITY_FRAMES \
    (SOUNDOCK_PROBE_RATE * SOUNDOCK_PROBE_SECONDS)

typedef struct SoundockStemCapture {
    AudioObjectID tap_id;
    AudioObjectID aggregate_id;
    AudioDeviceIOProcID io_proc_id;
    float *samples;
    _Atomic(uint32_t) used_frames;
    _Atomic(uint32_t) active_callbacks;
    _Atomic(bool) accepting_callbacks;
    bool source_interleaved;
    OSStatus last_error;
} SoundockStemCapture;

static void SoundockProbePrintStatus(const char *operation, OSStatus status)
{
    fprintf(stderr, "%s failed with OSStatus %d\n", operation, (int)status);
}

static AudioObjectID SoundockProbeProcessObjectForPID(pid_t pid)
{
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
        return kAudioObjectUnknown;
    }
    AudioObjectID *processes = malloc(list_size);
    if(processes == NULL)
    {
        return kAudioObjectUnknown;
    }
    const UInt32 allocated_size = list_size;
    if(AudioObjectGetPropertyData(
        kAudioObjectSystemObject,
        &list_address,
        0u,
        NULL,
        &list_size,
        processes) != noErr ||
       list_size > allocated_size || list_size % sizeof(AudioObjectID) != 0u)
    {
        free(processes);
        return kAudioObjectUnknown;
    }

    AudioObjectID result = kAudioObjectUnknown;
    AudioObjectPropertyAddress pid_address = {
        kAudioProcessPropertyPID,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain
    };
    const uint32_t process_count = list_size / sizeof(AudioObjectID);
    for(uint32_t index = 0u; index < process_count; ++index)
    {
        pid_t candidate = 0;
        UInt32 pid_size = sizeof(candidate);
        if(AudioObjectGetPropertyData(
            processes[index], &pid_address, 0u, NULL, &pid_size, &candidate) == noErr &&
           candidate == pid)
        {
            result = processes[index];
            break;
        }
    }
    free(processes);
    return result;
}

static AudioObjectID SoundockProbeWaitForProcessObject(pid_t pid)
{
    for(unsigned attempt = 0u; attempt < 100u; ++attempt)
    {
        const AudioObjectID process = SoundockProbeProcessObjectForPID(pid);
        if(process != kAudioObjectUnknown)
        {
            return process;
        }
        usleep(50000u);
    }
    return kAudioObjectUnknown;
}

static OSStatus SoundockStemCaptureIOProc(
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
    (void)input_time;
    (void)output_data;
    (void)output_time;
    SoundockStemCapture *capture = context;
    if(capture == NULL || input_data == NULL ||
       !atomic_load_explicit(&capture->accepting_callbacks, memory_order_acquire))
    {
        return noErr;
    }
    (void)atomic_fetch_add_explicit(
        &capture->active_callbacks, 1u, memory_order_acq_rel);
    if(!atomic_load_explicit(&capture->accepting_callbacks, memory_order_acquire))
    {
        (void)atomic_fetch_sub_explicit(
            &capture->active_callbacks, 1u, memory_order_release);
        return noErr;
    }

    uint32_t used = atomic_load_explicit(
        &capture->used_frames, memory_order_relaxed);
    uint32_t available = SOUNDOCK_PROBE_CAPACITY_FRAMES - used;
    if(capture->source_interleaved)
    {
        if(input_data->mNumberBuffers == 1u &&
           input_data->mBuffers[0].mData != NULL &&
           input_data->mBuffers[0].mNumberChannels == 2u)
        {
            uint32_t frames = input_data->mBuffers[0].mDataByteSize /
                (2u * (uint32_t)sizeof(float));
            if(frames > available)
            {
                frames = available;
            }
            memcpy(
                capture->samples + (size_t)used * 2u,
                input_data->mBuffers[0].mData,
                (size_t)frames * 2u * sizeof(float));
            atomic_store_explicit(
                &capture->used_frames, used + frames, memory_order_release);
        }
    }
    else if(input_data->mNumberBuffers == 2u &&
            input_data->mBuffers[0].mData != NULL &&
            input_data->mBuffers[1].mData != NULL &&
            input_data->mBuffers[0].mNumberChannels == 1u &&
            input_data->mBuffers[1].mNumberChannels == 1u)
    {
        uint32_t left_frames = input_data->mBuffers[0].mDataByteSize / sizeof(float);
        uint32_t right_frames = input_data->mBuffers[1].mDataByteSize / sizeof(float);
        uint32_t frames = left_frames < right_frames ? left_frames : right_frames;
        if(frames > available)
        {
            frames = available;
        }
        const float *left = input_data->mBuffers[0].mData;
        const float *right = input_data->mBuffers[1].mData;
        for(uint32_t frame = 0u; frame < frames; ++frame)
        {
            capture->samples[(size_t)(used + frame) * 2u] = left[frame];
            capture->samples[(size_t)(used + frame) * 2u + 1u] = right[frame];
        }
        atomic_store_explicit(
            &capture->used_frames, used + frames, memory_order_release);
    }

    (void)atomic_fetch_sub_explicit(
        &capture->active_callbacks, 1u, memory_order_release);
    return noErr;
}

static void SoundockStemCaptureStop(SoundockStemCapture *capture)
{
    if(capture == NULL)
    {
        return;
    }
    atomic_store_explicit(
        &capture->accepting_callbacks, false, memory_order_release);
    if(capture->aggregate_id != kAudioObjectUnknown && capture->io_proc_id != NULL)
    {
        (void)AudioDeviceStop(capture->aggregate_id, capture->io_proc_id);
        (void)AudioDeviceDestroyIOProcID(capture->aggregate_id, capture->io_proc_id);
    }
    capture->io_proc_id = NULL;
    while(atomic_load_explicit(
        &capture->active_callbacks, memory_order_acquire) != 0u)
    {
        (void)sched_yield();
    }
    if(capture->aggregate_id != kAudioObjectUnknown)
    {
        (void)AudioHardwareDestroyAggregateDevice(capture->aggregate_id);
    }
    capture->aggregate_id = kAudioObjectUnknown;
    if(capture->tap_id != kAudioObjectUnknown)
    {
        (void)AudioHardwareDestroyProcessTap(capture->tap_id);
    }
    capture->tap_id = kAudioObjectUnknown;
}

static bool SoundockStemCapturePrepare(
    SoundockStemCapture *capture,
    AudioObjectID process,
    NSString *label
)
{
    memset(capture, 0, sizeof(*capture));
    capture->tap_id = kAudioObjectUnknown;
    capture->aggregate_id = kAudioObjectUnknown;
    capture->samples = calloc(
        (size_t)SOUNDOCK_PROBE_CAPACITY_FRAMES * 2u, sizeof(float));
    if(capture->samples == NULL)
    {
        return false;
    }
    atomic_init(&capture->used_frames, 0u);
    atomic_init(&capture->active_callbacks, 0u);
    atomic_init(&capture->accepting_callbacks, false);

    CATapDescription *description =
        [[CATapDescription alloc] initStereoMixdownOfProcesses:@[@(process)]];
    description.name = [NSString stringWithFormat:@"Soundock %@ Process Stem", label];
    description.UUID = [NSUUID UUID];
    description.privateTap = YES;
    description.muteBehavior = CATapUnmuted;
    capture->last_error = AudioHardwareCreateProcessTap(description, &capture->tap_id);
    if(capture->last_error != noErr)
    {
        SoundockProbePrintStatus("AudioHardwareCreateProcessTap", capture->last_error);
        return false;
    }

    AudioStreamBasicDescription format = { 0 };
    AudioObjectPropertyAddress format_address = {
        kAudioTapPropertyFormat,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain
    };
    UInt32 format_size = sizeof(format);
    capture->last_error = AudioObjectGetPropertyData(
        capture->tap_id, &format_address, 0u, NULL, &format_size, &format);
    const bool is_float = (format.mFormatFlags & kAudioFormatFlagIsFloat) != 0u;
    const bool is_non_interleaved =
        (format.mFormatFlags & kAudioFormatFlagIsNonInterleaved) != 0u;
    if(capture->last_error != noErr ||
       format.mFormatID != kAudioFormatLinearPCM ||
       !is_float || format.mBitsPerChannel != 32u ||
       format.mChannelsPerFrame != 2u || format.mFramesPerPacket != 1u ||
       (format.mFormatFlags & kAudioFormatFlagIsPacked) == 0u ||
       fabs(format.mSampleRate - (double)SOUNDOCK_PROBE_RATE) > 0.5)
    {
        if(capture->last_error == noErr)
        {
            capture->last_error = kAudioHardwareUnsupportedOperationError;
        }
        fprintf(stderr,
            "%s tap format is unsupported: %.1f Hz, %u channels, flags 0x%x\n",
            label.UTF8String,
            format.mSampleRate,
            format.mChannelsPerFrame,
            format.mFormatFlags);
        return false;
    }
    capture->source_interleaved = !is_non_interleaved;

    AudioObjectPropertyAddress uid_address = {
        kAudioTapPropertyUID,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain
    };
    CFStringRef tap_uid_ref = NULL;
    UInt32 uid_size = sizeof(tap_uid_ref);
    capture->last_error = AudioObjectGetPropertyData(
        capture->tap_id, &uid_address, 0u, NULL, &uid_size, &tap_uid_ref);
    if(capture->last_error != noErr || tap_uid_ref == NULL)
    {
        SoundockProbePrintStatus("AudioObjectGetPropertyData(tap UID)", capture->last_error);
        return false;
    }
    NSString *tap_uid = CFBridgingRelease(tap_uid_ref);
    NSString *aggregate_uid = [NSString stringWithFormat:
        @"com.kskwtnk.soundock.process-stem-probe.%@.%@",
        label,
        [NSUUID UUID].UUIDString];
    NSDictionary *aggregate_description = @{
        [NSString stringWithUTF8String:kAudioAggregateDeviceNameKey]:
            [NSString stringWithFormat:@"Soundock %@ Stem Probe", label],
        [NSString stringWithUTF8String:kAudioAggregateDeviceUIDKey]: aggregate_uid,
        [NSString stringWithUTF8String:kAudioAggregateDeviceIsPrivateKey]: @YES,
        [NSString stringWithUTF8String:kAudioAggregateDeviceTapListKey]: @[
            @{
                [NSString stringWithUTF8String:kAudioSubTapUIDKey]: tap_uid,
                [NSString stringWithUTF8String:kAudioSubTapDriftCompensationKey]: @NO
            }
        ]
    };
    capture->last_error = AudioHardwareCreateAggregateDevice(
        (__bridge CFDictionaryRef)aggregate_description, &capture->aggregate_id);
    if(capture->last_error != noErr)
    {
        SoundockProbePrintStatus(
            "AudioHardwareCreateAggregateDevice", capture->last_error);
        return false;
    }
    capture->last_error = AudioDeviceCreateIOProcID(
        capture->aggregate_id,
        SoundockStemCaptureIOProc,
        capture,
        &capture->io_proc_id);
    if(capture->last_error != noErr)
    {
        SoundockProbePrintStatus("AudioDeviceCreateIOProcID", capture->last_error);
        return false;
    }
    return true;
}

static bool SoundockStemCaptureStart(SoundockStemCapture *capture)
{
    atomic_store_explicit(
        &capture->accepting_callbacks, true, memory_order_release);
    capture->last_error = AudioDeviceStart(capture->aggregate_id, capture->io_proc_id);
    if(capture->last_error == noErr)
    {
        return true;
    }
    atomic_store_explicit(
        &capture->accepting_callbacks, false, memory_order_release);
    SoundockProbePrintStatus("AudioDeviceStart", capture->last_error);
    return false;
}

static bool SoundockProbeWriteCapture(
    const SoundockStemCapture *capture,
    NSString *path
)
{
    FILE *file = fopen(path.fileSystemRepresentation, "wb");
    if(file == NULL)
    {
        fprintf(stderr, "cannot open %s\n", path.fileSystemRepresentation);
        return false;
    }
    const uint32_t frames = atomic_load_explicit(
        &capture->used_frames, memory_order_acquire);
    const size_t written = fwrite(
        capture->samples, 2u * sizeof(float), frames, file);
    const bool closed = fclose(file) == 0;
    return written == frames && closed;
}

static bool SoundockProbeSpawnTone(
    NSString *executable,
    const char *frequency,
    pid_t *pid
)
{
    char *arguments[] = {
        (char *)executable.fileSystemRepresentation,
        (char *)frequency,
        (char *)"300",
        NULL
    };
    const int result = posix_spawn(
        pid, executable.fileSystemRepresentation, NULL, NULL, arguments, environ);
    if(result != 0)
    {
        fprintf(stderr, "posix_spawn failed with %d\n", result);
        return false;
    }
    return true;
}

static void SoundockProbeStopTone(pid_t pid)
{
    if(pid <= 0)
    {
        return;
    }
    (void)kill(pid, SIGTERM);
    (void)waitpid(pid, NULL, 0);
}

int main(int argc, char **argv)
{
    @autoreleasepool
    {
        if(argc < 2)
        {
            fprintf(stderr, "usage: %s output-directory\n", argv[0]);
            return 64;
        }
        if(@available(macOS 14.2, *))
        {
            // Process taps are available.
        }
        else
        {
            fprintf(stderr, "macOS 14.2 or later is required\n");
            return 69;
        }

        NSString *output_directory = [NSString stringWithUTF8String:argv[argc - 1]];
        NSError *directory_error = nil;
        if(output_directory == nil ||
           ![NSFileManager.defaultManager
               createDirectoryAtPath:output_directory
               withIntermediateDirectories:YES
               attributes:nil
               error:&directory_error])
        {
            fprintf(stderr, "cannot create output directory: %s\n",
                directory_error.localizedDescription.UTF8String ?: "invalid path");
            return 73;
        }
        NSString *tone_executable =
            [NSBundle.mainBundle pathForResource:@"SoundockStemTone" ofType:nil];
        if(tone_executable == nil)
        {
            fprintf(stderr, "SoundockStemTone is missing from the app bundle\n");
            return 70;
        }

        pid_t tone_440_pid = 0;
        pid_t tone_660_pid = 0;
        SoundockStemCapture stem_440 = { 0 };
        SoundockStemCapture stem_660 = { 0 };
        bool success = SoundockProbeSpawnTone(tone_executable, "440", &tone_440_pid) &&
            SoundockProbeSpawnTone(tone_executable, "660", &tone_660_pid);
        AudioObjectID process_440 = kAudioObjectUnknown;
        AudioObjectID process_660 = kAudioObjectUnknown;
        if(success)
        {
            process_440 = SoundockProbeWaitForProcessObject(tone_440_pid);
            process_660 = SoundockProbeWaitForProcessObject(tone_660_pid);
            success = process_440 != kAudioObjectUnknown &&
                process_660 != kAudioObjectUnknown && process_440 != process_660;
            if(!success)
            {
                fprintf(stderr,
                    "could not resolve distinct Core Audio process objects (%u, %u)\n",
                    process_440,
                    process_660);
            }
        }
        if(success)
        {
            success = SoundockStemCapturePrepare(&stem_440, process_440, @"440") &&
                SoundockStemCapturePrepare(&stem_660, process_660, @"660");
        }
        if(success)
        {
            success = SoundockStemCaptureStart(&stem_440) &&
                SoundockStemCaptureStart(&stem_660);
        }
        if(success)
        {
            sleep(SOUNDOCK_PROBE_SECONDS);
        }

        SoundockStemCaptureStop(&stem_440);
        SoundockStemCaptureStop(&stem_660);
        SoundockProbeStopTone(tone_440_pid);
        SoundockProbeStopTone(tone_660_pid);

        const uint32_t frames_440 = atomic_load_explicit(
            &stem_440.used_frames, memory_order_acquire);
        const uint32_t frames_660 = atomic_load_explicit(
            &stem_660.used_frames, memory_order_acquire);
        if(success)
        {
            success = SoundockProbeWriteCapture(
                &stem_440,
                [output_directory stringByAppendingPathComponent:@"stem-440.f32"]) &&
                SoundockProbeWriteCapture(
                    &stem_660,
                    [output_directory stringByAppendingPathComponent:@"stem-660.f32"]);
        }
        NSString *result = [NSString stringWithFormat:
            @"status: %@\n440 PID/process/frames: %d/%u/%u\n"
             "660 PID/process/frames: %d/%u/%u\n"
             "tap OSStatus: %d/%d\n",
            success ? @"capture-complete" : @"capture-failed",
            tone_440_pid,
            process_440,
            frames_440,
            tone_660_pid,
            process_660,
            frames_660,
            (int)stem_440.last_error,
            (int)stem_660.last_error];
        NSError *result_error = nil;
        (void)[result writeToFile:
            [output_directory stringByAppendingPathComponent:@"probe-result.txt"]
            atomically:YES
            encoding:NSUTF8StringEncoding
            error:&result_error];

        free(stem_440.samples);
        free(stem_660.samples);
        return success ? 0 : 1;
    }
}
