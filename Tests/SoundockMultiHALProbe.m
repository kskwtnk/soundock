// Two separately bundled applications exercise the installed development HAL.
// Only synthetic tones are generated; recordings remain in memory.
#import <AppKit/AppKit.h>
#import <AudioToolbox/AudioToolbox.h>
#import <CoreAudio/CATapDescription.h>
#import <CoreAudio/AudioHardwareTapping.h>
#include "SoundockProbeAnalysis.h"
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum { rate = 48000, duration = 10, capacity = rate * duration };
typedef struct {
    float *samples;
    _Atomic(uint32_t) used;
    double nextSampleTime;
    uint32_t timestampGaps;
    uint32_t missingTimestamps;
    bool timestampStarted;
} Recording;
static double phase, frequency;
static _Atomic(bool) measuring;
static _Atomic(uint64_t) renderedFrames;
static double nextOutputSampleTime;
static uint32_t outputTimestampGaps, missingOutputTimestamps;
static bool outputTimestampStarted;
static float previousOutputSample, maximumOutputDelta;
static bool outputSampleStarted;

static OSStatus render(void *context, AudioUnitRenderActionFlags *flags, const AudioTimeStamp *time,
                       UInt32 bus, UInt32 frames, AudioBufferList *output)
{
    (void)context; (void)flags; (void)time; (void)bus;
    const bool active = atomic_load_explicit(&measuring, memory_order_relaxed);
    if (active) {
        atomic_fetch_add_explicit(&renderedFrames, frames, memory_order_relaxed);
        if (time && (time->mFlags & kAudioTimeStampSampleTimeValid) && isfinite(time->mSampleTime)) {
            if (outputTimestampStarted && fabs(time->mSampleTime - nextOutputSampleTime) > 0.5)
                ++outputTimestampGaps;
            nextOutputSampleTime = time->mSampleTime + frames;
            outputTimestampStarted = true;
        } else {
            ++missingOutputTimestamps;
            outputTimestampStarted = false;
        }
    }
    for (UInt32 i = 0; i < frames; ++i) {
        float sample = active ? 0.05f * (float)sin(phase) : 0.0f;
        if (active) {
            if (outputSampleStarted) {
                float delta = fabsf(sample - previousOutputSample);
                if (delta > maximumOutputDelta) maximumOutputDelta = delta;
            }
            previousOutputSample = sample;
            outputSampleStarted = true;
        }
        phase += 2.0 * M_PI * frequency / rate;
        if (phase >= 2.0 * M_PI) phase -= 2.0 * M_PI;
        for (UInt32 b = 0; b < output->mNumberBuffers; ++b)
            if (output->mBuffers[b].mData)
                for (UInt32 c = 0; c < output->mBuffers[b].mNumberChannels; ++c)
                    ((float *)output->mBuffers[b].mData)[i * output->mBuffers[b].mNumberChannels + c] = sample;
    }
    return noErr;
}

static OSStatus capture(AudioDeviceID device, const AudioTimeStamp *now, const AudioBufferList *input,
                        const AudioTimeStamp *inputTime, AudioBufferList *output,
                        const AudioTimeStamp *outputTime, void *context)
{
    (void)device; (void)now; (void)output; (void)outputTime;
    Recording *recording = context;
    if (!atomic_load_explicit(&measuring, memory_order_relaxed)) return noErr;
    if (!input || input->mNumberBuffers != 1 || input->mBuffers[0].mNumberChannels != 2 ||
        !input->mBuffers[0].mData) return noErr;
    uint32_t used = atomic_load_explicit(&recording->used, memory_order_relaxed);
    uint32_t frames = input->mBuffers[0].mDataByteSize / (2 * sizeof(float));
    if (inputTime && (inputTime->mFlags & kAudioTimeStampSampleTimeValid) &&
        isfinite(inputTime->mSampleTime)) {
        if (recording->timestampStarted && fabs(inputTime->mSampleTime - recording->nextSampleTime) > 0.5)
            ++recording->timestampGaps;
        recording->nextSampleTime = inputTime->mSampleTime + frames;
        recording->timestampStarted = true;
    } else {
        ++recording->missingTimestamps;
        recording->timestampStarted = false;
    }
    if (frames > capacity - used) frames = capacity - used;
    memcpy(recording->samples + 2 * used, input->mBuffers[0].mData, frames * 2 * sizeof(float));
    atomic_store_explicit(&recording->used, used + frames, memory_order_release);
    return noErr;
}

// Fail closed: never fall back to the system default or a similarly named device.
static AudioDeviceID externalOutput(void)
{
    AudioObjectPropertyAddress list = {kAudioHardwarePropertyDevices,
        kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    UInt32 bytes = 0;
    if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &list, 0, NULL, &bytes) != noErr ||
        !bytes || bytes % sizeof(AudioDeviceID) != 0) return kAudioObjectUnknown;
    AudioDeviceID *devices = calloc(1, bytes);
    if (!devices) return kAudioObjectUnknown;
    const UInt32 capacityBytes = bytes;
    AudioDeviceID match = kAudioObjectUnknown;
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &list, 0, NULL, &bytes, devices) == noErr &&
        bytes <= capacityBytes && bytes % sizeof(AudioDeviceID) == 0) {
        for (UInt32 i = 0; i < bytes / sizeof(*devices); ++i) {
            AudioObjectPropertyAddress nameAddress = {kAudioObjectPropertyName,
                kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
            CFStringRef name = NULL;
            UInt32 size = sizeof(name);
            if (AudioObjectGetPropertyData(devices[i], &nameAddress, 0, NULL, &size, &name) != noErr ||
                !name) continue;
            bool equal = CFEqual(name, CFSTR("External Headphones"));
            CFRelease(name);
            if (equal) {
                if (match != kAudioObjectUnknown) { match = kAudioObjectUnknown; break; }
                match = devices[i];
            }
        }
    }
    free(devices);
    return match;
}

// Mute only this probe process, and create the tap before starting its output.
// Failure never falls back to audible output. The tap remains alive until the
// output unit has stopped.
static OSStatus createOwnMuteTap(AudioObjectID *tap) API_AVAILABLE(macos(14.2));
static OSStatus createOwnMuteTap(AudioObjectID *tap)
{
    pid_t pid = getpid();
    AudioObjectID process = kAudioObjectUnknown;
    UInt32 size = sizeof(process);
    AudioObjectPropertyAddress address = {kAudioHardwarePropertyTranslatePIDToProcessObject,
        kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    OSStatus status = AudioObjectGetPropertyData(kAudioObjectSystemObject, &address,
                                                  sizeof(pid), &pid, &size, &process);
    if (status || size != sizeof(process) || process == kAudioObjectUnknown)
        return status ? status : -7;
    CATapDescription *description = [[CATapDescription alloc]
        initStereoMixdownOfProcesses:@[@(process)]];
    description.privateTap = YES;
    description.muteBehavior = CATapMuted;
    status = AudioHardwareCreateProcessTap(description, tap);
    if (status || *tap == kAudioObjectUnknown)
        return status ? status : -8;
    CATapDescription *confirmed = nil;
    size = sizeof(confirmed);
    address.mSelector = kAudioTapPropertyDescription;
    status = AudioObjectGetPropertyData(*tap, &address, 0, NULL, &size, &confirmed);
    if (status || size != sizeof(confirmed) || !confirmed ||
        confirmed.muteBehavior != CATapMuted || confirmed.isExclusive ||
        confirmed.processes.count != 1 || confirmed.processes.firstObject.unsignedIntValue != process)
        return status ? status : -9;
    return noErr;
}

static void setStage(const char *resultPath, NSString *stage)
{
    NSString *path = [[NSString stringWithUTF8String:resultPath] stringByAppendingString:@".stage"];
    [stage writeToFile:path atomically:YES encoding:NSUTF8StringEncoding error:NULL];
}

static void run(const char *uidString, double hz, const char *resultPath, const char *startPath,
                bool silent)
{
    OSStatus status = noErr;
    AudioUnit unit = NULL;
    AudioDeviceIOProcID proc = NULL;
    AudioDeviceID device = kAudioObjectUnknown;
    AudioObjectID muteTap = kAudioObjectUnknown;
    bool started = false, toneStarted = false;
    const bool outputOnly = strcmp(uidString, "-") == 0;
    double startedAt = 0, stoppedAt = 0;
    NSString *ready = nil;
    Recording recording = {.samples = calloc((size_t)capacity * 2, sizeof(float))};
    setStage(resultPath, @"resolve devices");
    frequency = hz;
    CFStringRef uid = outputOnly ? NULL : CFStringCreateWithCString(NULL, uidString, kCFStringEncodingUTF8);
    AudioObjectPropertyAddress address = {kAudioHardwarePropertyTranslateUIDToDevice,
                                          kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    UInt32 size = sizeof(device);
    if (!recording.samples || (!outputOnly && !uid) || (outputOnly && hz == 0.0)) {
        status = -1; goto done;
    }
    if (!outputOnly) {
        status = AudioObjectGetPropertyData(kAudioObjectSystemObject, &address, sizeof(uid), &uid, &size, &device);
        if (status || device == kAudioObjectUnknown) { if (!status) status = -2; goto done; }
    }
    if (hz != 0.0) {
        setStage(resultPath, @"prepare output");
        AudioDeviceID outputDevice = externalOutput();
        if (outputDevice == kAudioObjectUnknown) { status = -5; goto done; }
        AudioComponentDescription description = {kAudioUnitType_Output, kAudioUnitSubType_HALOutput,
                                                  kAudioUnitManufacturer_Apple, 0, 0};
        AudioComponent component = AudioComponentFindNext(NULL, &description);
        if (!component) { status = -3; goto done; }
        if ((status = AudioComponentInstanceNew(component, &unit))) goto done;
        UInt32 enabled = 1, disabled = 0;
        if ((status = AudioUnitSetProperty(unit, kAudioOutputUnitProperty_EnableIO,
                                           kAudioUnitScope_Output, 0, &enabled, sizeof(enabled)))) goto done;
        if ((status = AudioUnitSetProperty(unit, kAudioOutputUnitProperty_EnableIO,
                                           kAudioUnitScope_Input, 1, &disabled, sizeof(disabled)))) goto done;
        if ((status = AudioUnitSetProperty(unit, kAudioOutputUnitProperty_CurrentDevice,
                                           kAudioUnitScope_Global, 0, &outputDevice, sizeof(outputDevice)))) goto done;
        AudioDeviceID confirmedOutput = kAudioObjectUnknown;
        UInt32 outputSize = sizeof(confirmedOutput);
        if ((status = AudioUnitGetProperty(unit, kAudioOutputUnitProperty_CurrentDevice,
                                           kAudioUnitScope_Global, 0, &confirmedOutput, &outputSize))) goto done;
        if (confirmedOutput != outputDevice) { status = -6; goto done; }
        AudioStreamBasicDescription format = {rate, kAudioFormatLinearPCM, kAudioFormatFlagsNativeFloatPacked,
                                               8, 1, 8, 2, 32, 0};
        AURenderCallbackStruct callback = {render, NULL};
        if ((status = AudioUnitSetProperty(unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input,
                                           0, &format, sizeof(format)))) goto done;
        if ((status = AudioUnitSetProperty(unit, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input,
                                           0, &callback, sizeof(callback)))) goto done;
        if ((status = AudioUnitInitialize(unit))) goto done;
    }
    if (!outputOnly) {
        setStage(resultPath, @"start input");
        if ((status = AudioDeviceCreateIOProcID(device, capture, &recording, &proc))) goto done;
        if ((status = AudioDeviceStart(device, proc))) goto done;
        started = true;
    }
    if (unit) {
        if (silent) {
            setStage(resultPath, @"create mute tap");
            if (@available(macOS 14.2, *))
                status = createOwnMuteTap(&muteTap);
            else
                status = -10;
            if (status) goto done;
        }
        if ((status = AudioOutputUnitStart(unit))) goto done;
        toneStarted = true;
    }
    setStage(resultPath, @"ready");
    ready = [[NSString stringWithUTF8String:resultPath] stringByAppendingString:@".ready"];
    [@"ready\n" writeToFile:ready atomically:YES encoding:NSUTF8StringEncoding error:NULL];
    for (unsigned i = 0; access(startPath, F_OK) != 0 && i < 18000; ++i) usleep(10000);
    if (access(startPath, F_OK) != 0) { status = -4; goto done; }
    atomic_store_explicit(&measuring, true, memory_order_release);
    startedAt = CFAbsoluteTimeGetCurrent();
    sleep(hz == 0.0 ? 6 : duration);
    stoppedAt = CFAbsoluteTimeGetCurrent();
done:
    setStage(resultPath, @"stop");
    if (toneStarted) AudioOutputUnitStop(unit);
    if (started) AudioDeviceStop(device, proc);
    if (proc) AudioDeviceDestroyIOProcID(device, proc);
    if (unit) { AudioUnitUninitialize(unit); AudioComponentInstanceDispose(unit); }
    if (muteTap != kAudioObjectUnknown) {
        if (@available(macOS 14.2, *)) AudioHardwareDestroyProcessTap(muteTap);
    }
    uint32_t frames = atomic_load_explicit(&recording.used, memory_order_acquire);
    uint32_t windowFrames = hz == 0.0 ? 2 * rate : 6 * rate;
    uint32_t start = frames > windowFrames ? frames - windowFrames : frames;
    const float *samples = recording.samples ? recording.samples + 2 * start : NULL;
    double squareSum = 0.0;
    uint64_t nonfinite = 0;
    for (uint32_t i = 0; samples && i < (frames - start) * 2; ++i) {
        double sample = samples[i];
        if (!isfinite(sample)) ++nonfinite;
        else squareSum += sample * sample;
    }
    double rms = frames > start ? sqrt(squareSum / ((frames - start) * 2.0)) : 0.0;
    NSString *text = [NSString stringWithFormat:
        @"status=%d\nframes=%u\nrendered_frames=%llu\ninput_timestamp_gaps=%u\ninput_timestamps_missing=%u\noutput_timestamp_gaps=%u\noutput_timestamps_missing=%u\noutput_max_delta=%.9f\nstarted=%.3f\nstopped=%.3f\nrms=%.9f\nnonfinite=%llu\n440=%.8f\n660=%.8f\n880=%.8f\n",
        (int)status, frames, (unsigned long long)atomic_load_explicit(&renderedFrames, memory_order_relaxed),
        recording.timestampGaps, recording.missingTimestamps, outputTimestampGaps, missingOutputTimestamps,
        maximumOutputDelta,
        startedAt, stoppedAt, rms, (unsigned long long)nonfinite,
        samples ? SoundockProbeAmplitude(samples, frames - start, 440, rate) : 0,
        samples ? SoundockProbeAmplitude(samples, frames - start, 660, rate) : 0,
        samples ? SoundockProbeAmplitude(samples, frames - start, 880, rate) : 0];
    NSMutableString *metrics = [text mutableCopy];
    const uint32_t analysisFrames = rate / 4;
    for (unsigned i = 0; samples && i < (frames - start) / analysisFrames; ++i) {
        const float *window = samples + 2 * i * analysisFrames;
        [metrics appendFormat:@"w%u_440=%.8f\nw%u_660=%.8f\nw%u_880=%.8f\n",
            i, SoundockProbeAmplitude(window, analysisFrames, 440, rate),
            i, SoundockProbeAmplitude(window, analysisFrames, 660, rate),
            i, SoundockProbeAmplitude(window, analysisFrames, 880, rate)];
        [metrics appendFormat:@"w%u_440_short=%.8f\nw%u_660_short=%.8f\nw%u_880_short=%.8f\n",
            i, SoundockProbeShortWindowAmplitude(window, analysisFrames, 440, rate),
            i, SoundockProbeShortWindowAmplitude(window, analysisFrames, 660, rate),
            i, SoundockProbeShortWindowAmplitude(window, analysisFrames, 880, rate)];
        const uint32_t subwindowFrames = rate / 20u;
        for (unsigned sub = 0; sub < 5; ++sub) {
            const float *part = window + 2u * sub * subwindowFrames;
            [metrics appendFormat:@"w%u_s%u_440=%.8f\nw%u_s%u_660=%.8f\nw%u_s%u_880=%.8f\n",
                i, sub, SoundockProbeAmplitude(part, subwindowFrames, 440, rate),
                i, sub, SoundockProbeAmplitude(part, subwindowFrames, 660, rate),
                i, sub, SoundockProbeAmplitude(part, subwindowFrames, 880, rate)];
        }
        const unsigned tones[] = {440, 660, 880};
        for (unsigned t = 0; t < 3; ++t) {
            double minimum, maximum;
            if (SoundockProbeFrequencyOffsets(window, analysisFrames, tones[t], rate, &minimum, &maximum)) {
                [metrics appendFormat:@"w%u_%u_offset_min=%.6f\nw%u_%u_offset_max=%.6f\n",
                    i, tones[t], minimum, i, tones[t], maximum];
            }
        }
    }
    [metrics writeToFile:[NSString stringWithUTF8String:resultPath]
           atomically:YES encoding:NSUTF8StringEncoding error:NULL];
    if (uid) CFRelease(uid);
    free(recording.samples);
    dispatch_async(dispatch_get_main_queue(), ^{ [NSApp terminate:nil]; });
}

int main(int argc, const char **argv)
{
    @autoreleasepool {
        if (argc != 6 || (strcmp(argv[5], "silent") != 0 && strcmp(argv[5], "audible") != 0))
            return 2;
        NSString *pidPath = [[NSString stringWithUTF8String:argv[3]] stringByAppendingString:@".pid"];
        [[NSString stringWithFormat:@"%d\n", getpid()] writeToFile:pidPath
            atomically:YES encoding:NSUTF8StringEncoding error:NULL];
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            run(argv[1], atof(argv[2]), argv[3], argv[4], strcmp(argv[5], "silent") == 0);
        });
        [NSApp run];
    }
    return 0;
}
