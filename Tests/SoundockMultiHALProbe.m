// Separately bundled applications exercise the installed development HAL.
// Only synthetic tones are generated; recordings remain in memory.
#import <AppKit/AppKit.h>
#import <AVFoundation/AVFoundation.h>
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

enum {
    rate = 48000,
    duration = 10,
    scenarioCapacitySeconds = 60,
    scenarioWindowFrames = rate / 20,
    maxGapEvents = 16,
    maxMarks = 16,
};
static const double scenarioTones[] = {440, 660, 1000};

typedef struct {
    float *samples;
    uint32_t capacity;
    _Atomic(uint32_t) used;
    double nextSampleTime;
    uint32_t timestampGaps;
    uint32_t missingTimestamps;
    bool timestampStarted;
    // Recorded input frame positions of discontinuities, for stage diagnosis.
    uint32_t gapFrames[maxGapEvents];
    uint32_t gapEvents;
} Recording;

static double phase, frequency;
static _Atomic(bool) measuring, toneActive;
static _Atomic(uint64_t) renderedFrames;
static Recording *outputRecording;
static double nextOutputSampleTime;
static uint32_t outputTimestampGaps, missingOutputTimestamps;
static uint32_t outputGapFrames[maxGapEvents], outputGapEvents;
static bool outputTimestampStarted;
static float previousOutputSample, maximumOutputDelta;
static bool outputSampleStarted;

static void recordOutputGap(void)
{
    if (outputGapEvents < maxGapEvents)
        outputGapFrames[outputGapEvents++] = outputRecording
            ? atomic_load_explicit(&outputRecording->used, memory_order_relaxed) : 0;
}

static OSStatus render(void *context, AudioUnitRenderActionFlags *flags, const AudioTimeStamp *time,
                       UInt32 bus, UInt32 frames, AudioBufferList *output)
{
    (void)context; (void)flags; (void)bus;
    const bool active = atomic_load_explicit(&measuring, memory_order_relaxed);
    const bool tone = active && atomic_load_explicit(&toneActive, memory_order_relaxed);
    if (active) {
        atomic_fetch_add_explicit(&renderedFrames, frames, memory_order_relaxed);
        if (time && (time->mFlags & kAudioTimeStampSampleTimeValid) && isfinite(time->mSampleTime)) {
            if (outputTimestampStarted && fabs(time->mSampleTime - nextOutputSampleTime) > 0.5) {
                ++outputTimestampGaps;
                recordOutputGap();
            }
            nextOutputSampleTime = time->mSampleTime + frames;
            outputTimestampStarted = true;
        } else {
            ++missingOutputTimestamps;
            recordOutputGap();
            outputTimestampStarted = false;
        }
    }
    for (UInt32 i = 0; i < frames; ++i) {
        float sample = tone ? 0.05f * (float)sin(phase) : 0.0f;
        if (tone) {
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
    bool gap = false;
    if (inputTime && (inputTime->mFlags & kAudioTimeStampSampleTimeValid) &&
        isfinite(inputTime->mSampleTime)) {
        if (recording->timestampStarted && fabs(inputTime->mSampleTime - recording->nextSampleTime) > 0.5) {
            ++recording->timestampGaps;
            gap = true;
        }
        recording->nextSampleTime = inputTime->mSampleTime + frames;
        recording->timestampStarted = true;
    } else {
        ++recording->missingTimestamps;
        recording->timestampStarted = false;
        gap = true;
    }
    if (gap && recording->gapEvents < maxGapEvents)
        recording->gapFrames[recording->gapEvents++] = used;
    if (frames > recording->capacity - used) frames = recording->capacity - used;
    memcpy(recording->samples + 2 * used, input->mBuffers[0].mData, frames * 2 * sizeof(float));
    atomic_store_explicit(&recording->used, used + frames, memory_order_release);
    return noErr;
}

static AudioDeviceID deviceForUID(const char *uidString)
{
    CFStringRef uid = CFStringCreateWithCString(NULL, uidString, kCFStringEncodingUTF8);
    if (!uid) return kAudioObjectUnknown;
    AudioDeviceID device = kAudioObjectUnknown;
    AudioObjectPropertyAddress address = {kAudioHardwarePropertyTranslateUIDToDevice,
        kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    UInt32 size = sizeof(device);
    OSStatus status = AudioObjectGetPropertyData(kAudioObjectSystemObject, &address,
                                                  sizeof(uid), &uid, &size, &device);
    CFRelease(uid);
    return status == noErr ? device : kAudioObjectUnknown;
}

// Fail closed: an ambiguous or missing name never falls back to another device.
static AudioDeviceID outputNamed(const char *nameString)
{
    CFStringRef wanted = CFStringCreateWithCString(NULL, nameString, kCFStringEncodingUTF8);
    if (!wanted) return kAudioObjectUnknown;
    AudioObjectPropertyAddress list = {kAudioHardwarePropertyDevices,
        kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    UInt32 bytes = 0;
    AudioDeviceID *devices = NULL;
    AudioDeviceID match = kAudioObjectUnknown;
    if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &list, 0, NULL, &bytes) != noErr ||
        !bytes || bytes % sizeof(AudioDeviceID) != 0 || !(devices = calloc(1, bytes))) {
        CFRelease(wanted);
        return kAudioObjectUnknown;
    }
    const UInt32 capacityBytes = bytes;
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &list, 0, NULL, &bytes, devices) == noErr &&
        bytes <= capacityBytes && bytes % sizeof(AudioDeviceID) == 0) {
        for (UInt32 i = 0; i < bytes / sizeof(*devices); ++i) {
            AudioObjectPropertyAddress nameAddress = {kAudioObjectPropertyName,
                kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
            CFStringRef name = NULL;
            UInt32 size = sizeof(name);
            if (AudioObjectGetPropertyData(devices[i], &nameAddress, 0, NULL, &size, &name) != noErr ||
                !name) continue;
            bool equal = CFEqual(name, wanted);
            CFRelease(name);
            if (equal) {
                if (match != kAudioObjectUnknown) { match = kAudioObjectUnknown; break; }
                match = devices[i];
            }
        }
    }
    free(devices);
    CFRelease(wanted);
    return match;
}

// An explicit output is a device UID, or else an exact and unique device name.
static AudioDeviceID requestedOutput(const char *device)
{
    AudioDeviceID byUID = deviceForUID(device);
    return byUID != kAudioObjectUnknown ? byUID : outputNamed(device);
}

// Muted tones never reach the speaker, so they may use the current default output.
static AudioDeviceID defaultOutput(void)
{
    AudioObjectPropertyAddress address = {kAudioHardwarePropertyDefaultOutputDevice,
        kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    AudioDeviceID device = kAudioObjectUnknown;
    UInt32 size = sizeof(device);
    return AudioObjectGetPropertyData(kAudioObjectSystemObject, &address, 0, NULL, &size, &device) == noErr
        ? device : kAudioObjectUnknown;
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

// Permissions are requested up front by the "permissions" mode, so the
// measurement never waits for a dialog: it ends at once with a distinct status.
enum { microphoneDenied = -13, microphoneNotDetermined = -14, microphonePermissionSeconds = 60 };

static OSStatus confirmMicrophonePermission(void)
{
    switch ([AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio]) {
    case AVAuthorizationStatusAuthorized: return noErr;
    case AVAuthorizationStatusNotDetermined: return microphoneNotDetermined;
    default: return microphoneDenied;
    }
}

// Asks once if undetermined and waits for the answer.
static NSString *requestMicrophonePermission(void)
{
    switch ([AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio]) {
    case AVAuthorizationStatusAuthorized: return @"authorized";
    case AVAuthorizationStatusDenied: return @"denied";
    case AVAuthorizationStatusRestricted: return @"restricted";
    default: break;
    }
    dispatch_semaphore_t answered = dispatch_semaphore_create(0);
    __block BOOL granted = NO;
    [AVCaptureDevice requestAccessForMediaType:AVMediaTypeAudio completionHandler:^(BOOL result) {
        granted = result;
        dispatch_semaphore_signal(answered);
    }];
    if (dispatch_semaphore_wait(answered, dispatch_time(DISPATCH_TIME_NOW,
            (int64_t)microphonePermissionSeconds * NSEC_PER_SEC)) != 0)
        return @"timeout";
    return granted ? @"authorized" : @"denied";
}

// Creates and immediately destroys this process's own muted tap. An output
// unit is initialized but never started, so the process is known to the HAL
// and no sound is produced. Whether a missing System Audio Recording
// permission fails creation or only silences recorded audio is not known,
// so success here is reported as creation only.
static OSStatus checkOwnMuteTap(void)
{
    if (@available(macOS 14.2, *)) {
        AudioComponentDescription description = {kAudioUnitType_Output, kAudioUnitSubType_HALOutput,
                                                  kAudioUnitManufacturer_Apple, 0, 0};
        AudioComponent component = AudioComponentFindNext(NULL, &description);
        AudioUnit unit = NULL;
        if (!component) return -3;
        OSStatus status = AudioComponentInstanceNew(component, &unit);
        if (!status) status = AudioUnitInitialize(unit);
        AudioObjectID tap = kAudioObjectUnknown;
        if (!status) status = createOwnMuteTap(&tap);
        if (tap != kAudioObjectUnknown) AudioHardwareDestroyProcessTap(tap);
        if (unit) { AudioUnitUninitialize(unit); AudioComponentInstanceDispose(unit); }
        return status;
    }
    return -10;
}

static void checkPermissions(const char *resultPath, const char *needs)
{
    NSArray<NSString *> *required = [@(needs) componentsSeparatedByString:@","];
    NSMutableString *text = [NSMutableString string];
    if ([required containsObject:@"mic"])
        [text appendFormat:@"mic=%@\n", requestMicrophonePermission()];
    if ([required containsObject:@"tap"]) {
        OSStatus status = checkOwnMuteTap();
        if (status) [text appendFormat:@"tap=%d\n", (int)status];
        else [text appendString:@"tap=created\n"];
    }
    [text writeToFile:@(resultPath) atomically:YES encoding:NSUTF8StringEncoding error:NULL];
    dispatch_async(dispatch_get_main_queue(), ^{ [NSApp terminate:nil]; });
}

static void setStage(const char *resultPath, NSString *stage)
{
    NSString *path = [[NSString stringWithUTF8String:resultPath] stringByAppendingString:@".stage"];
    [stage writeToFile:path atomically:YES encoding:NSUTF8StringEncoding error:NULL];
}

typedef struct {
    const char *uid;           // "-" for output only
    double hz;                 // 0 for input only
    const char *resultPath;
    const char *outputDevice;  // NULL: muted on the default output
    bool scenario;
    // Legacy: the start marker path. Scenario: the control directory.
    const char *control;
    const char *startEvent, *toneEvent, *stopEvent;
    const char *openEvent;     // scenario: "-" opens the input without waiting
    NSArray<NSString *> *marks;
} ProbeConfiguration;

static bool eventExists(const ProbeConfiguration *config, NSString *event)
{
    NSString *path = [[NSString stringWithUTF8String:config->control] stringByAppendingPathComponent:event];
    return access(path.fileSystemRepresentation, F_OK) == 0;
}

static void run(ProbeConfiguration config)
{
    OSStatus status = noErr;
    AudioUnit unit = NULL;
    AudioDeviceIOProcID proc = NULL;
    AudioDeviceID device = kAudioObjectUnknown;
    AudioObjectID muteTap = kAudioObjectUnknown;
    bool started = false, toneStarted = false;
    const bool outputOnly = strcmp(config.uid, "-") == 0;
    const bool silent = config.outputDevice == NULL;
    double startedAt = 0, stoppedAt = 0;
    NSString *ready = nil;
    NSMutableDictionary<NSString *, NSNumber *> *markFrames = [NSMutableDictionary dictionary];
    const uint32_t capacity = rate * (config.scenario ? scenarioCapacitySeconds : duration);
    Recording recording = {.samples = calloc((size_t)capacity * 2, sizeof(float)), .capacity = capacity};
    outputRecording = &recording;
    setStage(config.resultPath, @"resolve devices");
    frequency = config.hz;
    if (!recording.samples || (outputOnly && (config.hz == 0.0 || config.scenario))) {
        status = -1; goto done;
    }
    if (!outputOnly) {
        device = deviceForUID(config.uid);
        if (device == kAudioObjectUnknown) { status = -2; goto done; }
    }
    if (config.hz != 0.0) {
        setStage(config.resultPath, @"prepare output");
        // Audible output uses only the explicitly requested device and fails
        // closed instead of falling back to the default output.
        AudioDeviceID outputDevice = silent ? defaultOutput() : requestedOutput(config.outputDevice);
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
        setStage(config.resultPath, @"microphone permission");
        if ((status = confirmMicrophonePermission())) goto done;
    }
    if (!outputOnly && !config.scenario) {
        setStage(config.resultPath, @"start input");
        if ((status = AudioDeviceCreateIOProcID(device, capture, &recording, &proc))) goto done;
        if ((status = AudioDeviceStart(device, proc))) goto done;
        started = true;
    }
    if (unit) {
        if (silent) {
            setStage(config.resultPath, @"create mute tap");
            if (@available(macOS 14.2, *))
                status = createOwnMuteTap(&muteTap);
            else
                status = -10;
            if (status) goto done;
        }
        if (!config.scenario) {
            if ((status = AudioOutputUnitStart(unit))) goto done;
            toneStarted = true;
        }
    }
    if (config.scenario) {
        // Permissions, devices and the mute tap are ready. Output and input
        // start only at the open event, so neither the launch time nor a new
        // playing process changes Soundock's capture before then.
        setStage(config.resultPath, @"prepared");
        NSString *prepared = [@(config.resultPath) stringByAppendingString:@".prepared"];
        [@"prepared\n" writeToFile:prepared atomically:YES encoding:NSUTF8StringEncoding error:NULL];
        if (strcmp(config.openEvent, "-") != 0) {
            NSString *openEvent = @(config.openEvent);
            for (unsigned i = 0; !eventExists(&config, openEvent) && i < 18000; ++i) usleep(10000);
            if (!eventExists(&config, openEvent)) { status = -4; goto done; }
        }
        setStage(config.resultPath, @"start input");
        if ((status = AudioDeviceCreateIOProcID(device, capture, &recording, &proc))) goto done;
        if ((status = AudioDeviceStart(device, proc))) goto done;
        started = true;
        if (unit) {
            if ((status = AudioOutputUnitStart(unit))) goto done;
            toneStarted = true;
        }
    }
    setStage(config.resultPath, @"ready");
    ready = [[NSString stringWithUTF8String:config.resultPath] stringByAppendingString:@".ready"];
    [@"ready\n" writeToFile:ready atomically:YES encoding:NSUTF8StringEncoding error:NULL];
    if (!config.scenario) {
        for (unsigned i = 0; access(config.control, F_OK) != 0 && i < 18000; ++i) usleep(10000);
        if (access(config.control, F_OK) != 0) { status = -4; goto done; }
        atomic_store_explicit(&toneActive, true, memory_order_relaxed);
        atomic_store_explicit(&measuring, true, memory_order_release);
        startedAt = CFAbsoluteTimeGetCurrent();
        sleep(config.hz == 0.0 ? 6 : duration);
        stoppedAt = CFAbsoluteTimeGetCurrent();
        goto done;
    }
    {
        NSString *startEvent = @(config.startEvent), *toneEvent = @(config.toneEvent);
        NSString *stopEvent = @(config.stopEvent);
        unsigned i = 0;
        for (; !eventExists(&config, startEvent) && i < 18000; ++i) usleep(10000);
        if (!eventExists(&config, startEvent)) { status = -4; goto done; }
        atomic_store_explicit(&measuring, true, memory_order_release);
        startedAt = CFAbsoluteTimeGetCurrent();
        // Each event is stamped with this recording's frame position when first
        // observed. Polling adds at most a few milliseconds of uncertainty.
        for (;;) {
            for (NSString *mark in config.marks) {
                if (!markFrames[mark] && eventExists(&config, mark)) {
                    markFrames[mark] = @(atomic_load_explicit(&recording.used, memory_order_acquire));
                    if ([mark isEqualToString:toneEvent])
                        atomic_store_explicit(&toneActive, true, memory_order_relaxed);
                }
            }
            if (markFrames[stopEvent]) break;
            if (atomic_load_explicit(&recording.used, memory_order_acquire) >= recording.capacity) {
                status = -11; break;
            }
            if (CFAbsoluteTimeGetCurrent() - startedAt > scenarioCapacitySeconds + 5) {
                status = -12; break;
            }
            usleep(5000);
        }
        atomic_store_explicit(&toneActive, false, memory_order_relaxed);
        stoppedAt = CFAbsoluteTimeGetCurrent();
    }
done:
    setStage(config.resultPath, @"stop");
    if (toneStarted) AudioOutputUnitStop(unit);
    if (started) AudioDeviceStop(device, proc);
    atomic_store_explicit(&measuring, false, memory_order_release);
    if (proc) AudioDeviceDestroyIOProcID(device, proc);
    if (unit) { AudioUnitUninitialize(unit); AudioComponentInstanceDispose(unit); }
    if (muteTap != kAudioObjectUnknown) {
        if (@available(macOS 14.2, *)) AudioHardwareDestroyProcessTap(muteTap);
    }
    outputRecording = NULL;
    uint32_t frames = atomic_load_explicit(&recording.used, memory_order_acquire);
    uint32_t start = 0;
    if (!config.scenario) {
        uint32_t windowFrames = config.hz == 0.0 ? 2 * rate : 6 * rate;
        start = frames > windowFrames ? frames - windowFrames : frames;
    }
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
        @"status=%d\nframes=%u\nrendered_frames=%llu\ninput_timestamp_gaps=%u\ninput_timestamps_missing=%u\noutput_timestamp_gaps=%u\noutput_timestamps_missing=%u\noutput_max_delta=%.9f\nstarted=%.3f\nstopped=%.3f\nrms=%.9f\nnonfinite=%llu\n",
        (int)status, frames, (unsigned long long)atomic_load_explicit(&renderedFrames, memory_order_relaxed),
        recording.timestampGaps, recording.missingTimestamps, outputTimestampGaps, missingOutputTimestamps,
        maximumOutputDelta,
        startedAt, stoppedAt, rms, (unsigned long long)nonfinite];
    NSMutableString *metrics = [text mutableCopy];
    if (config.scenario) {
        [metrics appendFormat:@"window_frames=%u\nwindows=%u\n", scenarioWindowFrames,
            samples ? frames / scenarioWindowFrames : 0];
        for (NSString *mark in config.marks)
            if (markFrames[mark])
                [metrics appendFormat:@"mark_%@=%u\n", mark, markFrames[mark].unsignedIntValue];
        for (uint32_t i = 0; i < recording.gapEvents; ++i)
            [metrics appendFormat:@"input_gap_at_%u=%u\n", i, recording.gapFrames[i]];
        for (uint32_t i = 0; i < outputGapEvents; ++i)
            [metrics appendFormat:@"output_gap_at_%u=%u\n", i, outputGapFrames[i]];
        for (uint32_t i = 0; samples && i < frames / scenarioWindowFrames; ++i)
            for (size_t t = 0; t < sizeof(scenarioTones) / sizeof(*scenarioTones); ++t)
                [metrics appendFormat:@"w%u_%.0f=%.8f\n", i, scenarioTones[t],
                    SoundockProbeAmplitude(samples + 2u * i * scenarioWindowFrames, scenarioWindowFrames,
                                           scenarioTones[t], rate)];
    } else {
        const uint32_t analysisFrames = rate / 4;
        for (unsigned i = 0; samples && i < (frames - start) / analysisFrames; ++i) {
            const float *window = samples + 2 * i * analysisFrames;
            const uint32_t subwindowFrames = rate / 20u;
            for (unsigned sub = 0; sub < 5; ++sub) {
                const float *part = window + 2u * sub * subwindowFrames;
                [metrics appendFormat:@"w%u_s%u_440=%.8f\nw%u_s%u_660=%.8f\nw%u_s%u_880=%.8f\n",
                    i, sub, SoundockProbeAmplitude(part, subwindowFrames, 440, rate),
                    i, sub, SoundockProbeAmplitude(part, subwindowFrames, 660, rate),
                    i, sub, SoundockProbeAmplitude(part, subwindowFrames, 880, rate)];
            }
        }
    }
    [metrics writeToFile:[NSString stringWithUTF8String:config.resultPath]
           atomically:YES encoding:NSUTF8StringEncoding error:NULL];
    free(recording.samples);
    dispatch_async(dispatch_get_main_queue(), ^{ [NSApp terminate:nil]; });
}

// "silent" mutes this process on the default output; "device=<UID or name>"
// plays audibly on exactly that output device.
static bool parseOutput(const char *argument, const char **device)
{
    if (strcmp(argument, "silent") == 0) { *device = NULL; return true; }
    if (strncmp(argument, "device=", 7) == 0 && argument[7]) { *device = argument + 7; return true; }
    return false;
}

int main(int argc, const char **argv)
{
    @autoreleasepool {
        ProbeConfiguration config = {0};
        if (argc == 4 && strcmp(argv[1], "permissions") == 0) {
            // HALProbe permissions <result> <mic|tap|mic,tap>
            const char *resultPath = argv[2], *needs = argv[3];
            NSString *pidPath = [@(resultPath) stringByAppendingString:@".pid"];
            [[NSString stringWithFormat:@"%d\n", getpid()] writeToFile:pidPath
                atomically:YES encoding:NSUTF8StringEncoding error:NULL];
            [NSApplication sharedApplication];
            [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
            dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
                checkPermissions(resultPath, needs);
            });
            [NSApp run];
            return 0;
        }
        if (argc == 6) {
            // HALProbe <uid|-> <hz> <result> <start marker> <output>
            config = (ProbeConfiguration){.uid = argv[1], .hz = atof(argv[2]), .resultPath = argv[3],
                .control = argv[4]};
            if (!parseOutput(argv[5], &config.outputDevice)) return 2;
        } else if (argc == 12 && strcmp(argv[1], "scenario") == 0) {
            // HALProbe scenario <uid> <hz> <result> <control dir> <output>
            //          <start event> <tone event|-> <stop event> <comma-separated marks>
            //          <open event|->
            config = (ProbeConfiguration){.uid = argv[2], .hz = atof(argv[3]), .resultPath = argv[4],
                .control = argv[5], .scenario = true, .startEvent = argv[7], .toneEvent = argv[8],
                .stopEvent = argv[9], .openEvent = argv[11]};
            if (!parseOutput(argv[6], &config.outputDevice)) return 2;
            config.marks = [@(argv[10]) componentsSeparatedByString:@","];
            if (config.marks.count > maxMarks || ![config.marks containsObject:@(argv[7])] ||
                ![config.marks containsObject:@(argv[9])]) return 2;
        } else {
            return 2;
        }
        NSString *pidPath = [[NSString stringWithUTF8String:config.resultPath] stringByAppendingString:@".pid"];
        [[NSString stringWithFormat:@"%d\n", getpid()] writeToFile:pidPath
            atomically:YES encoding:NSUTF8StringEncoding error:NULL];
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            run(config);
        });
        [NSApp run];
    }
    return 0;
}
