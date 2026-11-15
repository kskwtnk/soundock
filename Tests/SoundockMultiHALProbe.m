// Two separately bundled applications exercise the installed development HAL.
// Only synthetic tones are generated; recordings remain in memory.
#import <AppKit/AppKit.h>
#import <AudioToolbox/AudioToolbox.h>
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
} Recording;
static double phase, frequency;
static _Atomic(bool) measuring;

static OSStatus render(void *context, AudioUnitRenderActionFlags *flags, const AudioTimeStamp *time,
                       UInt32 bus, UInt32 frames, AudioBufferList *output)
{
    (void)context; (void)flags; (void)time; (void)bus;
    for (UInt32 i = 0; i < frames; ++i) {
        float sample = atomic_load_explicit(&measuring, memory_order_relaxed) ?
            0.05f * (float)sin(phase) : 0.0f;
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
    (void)device; (void)now; (void)inputTime; (void)output; (void)outputTime;
    Recording *recording = context;
    if (!atomic_load_explicit(&measuring, memory_order_relaxed)) return noErr;
    if (!input || input->mNumberBuffers != 1 || input->mBuffers[0].mNumberChannels != 2 ||
        !input->mBuffers[0].mData) return noErr;
    uint32_t used = atomic_load_explicit(&recording->used, memory_order_relaxed);
    uint32_t frames = input->mBuffers[0].mDataByteSize / (2 * sizeof(float));
    if (frames > capacity - used) frames = capacity - used;
    memcpy(recording->samples + 2 * used, input->mBuffers[0].mData, frames * 2 * sizeof(float));
    atomic_store_explicit(&recording->used, used + frames, memory_order_release);
    return noErr;
}

static double amplitude(const float *samples, uint32_t frames, double hz)
{
    double real = 0, imaginary = 0;
    for (uint32_t i = 0; i < frames; ++i) {
        double angle = 2.0 * M_PI * hz * i / rate;
        real += samples[2 * i] * cos(angle);
        imaginary += samples[2 * i] * sin(angle);
    }
    return frames ? 2.0 * hypot(real, imaginary) / frames : 0;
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

static void run(const char *uidString, double hz, const char *resultPath, const char *startPath)
{
    OSStatus status = noErr;
    AudioUnit unit = NULL;
    AudioDeviceIOProcID proc = NULL;
    AudioDeviceID device = kAudioObjectUnknown;
    bool started = false, toneStarted = false;
    double startedAt = 0, stoppedAt = 0;
    NSString *ready = nil;
    Recording recording = {calloc((size_t)capacity * 2, sizeof(float)), 0};
    frequency = hz;
    CFStringRef uid = CFStringCreateWithCString(NULL, uidString, kCFStringEncodingUTF8);
    AudioObjectPropertyAddress address = {kAudioHardwarePropertyTranslateUIDToDevice,
                                          kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    UInt32 size = sizeof(device);
    if (!recording.samples || !uid) { status = -1; goto done; }
    status = AudioObjectGetPropertyData(kAudioObjectSystemObject, &address, sizeof(uid), &uid, &size, &device);
    if (status || device == kAudioObjectUnknown) { if (!status) status = -2; goto done; }
    if (hz != 0.0) {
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
    if ((status = AudioDeviceCreateIOProcID(device, capture, &recording, &proc))) goto done;
    if ((status = AudioDeviceStart(device, proc))) goto done;
    started = true;
    if (unit) {
        if ((status = AudioOutputUnitStart(unit))) goto done;
        toneStarted = true;
    }
    ready = [[NSString stringWithUTF8String:resultPath] stringByAppendingString:@".ready"];
    [@"ready\n" writeToFile:ready atomically:YES encoding:NSUTF8StringEncoding error:NULL];
    for (unsigned i = 0; access(startPath, F_OK) != 0 && i < 18000; ++i) usleep(10000);
    if (access(startPath, F_OK) != 0) { status = -4; goto done; }
    atomic_store_explicit(&measuring, true, memory_order_release);
    startedAt = CFAbsoluteTimeGetCurrent();
    sleep(hz == 0.0 ? 6 : duration);
    stoppedAt = CFAbsoluteTimeGetCurrent();
done:
    if (toneStarted) AudioOutputUnitStop(unit);
    if (started) AudioDeviceStop(device, proc);
    if (proc) AudioDeviceDestroyIOProcID(device, proc);
    if (unit) { AudioUnitUninitialize(unit); AudioComponentInstanceDispose(unit); }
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
        @"status=%d\nframes=%u\nstarted=%.3f\nstopped=%.3f\nrms=%.9f\nnonfinite=%llu\n440=%.8f\n660=%.8f\n880=%.8f\n",
        (int)status, frames, startedAt, stoppedAt, rms, (unsigned long long)nonfinite,
        samples ? amplitude(samples, frames - start, 440) : 0,
        samples ? amplitude(samples, frames - start, 660) : 0,
        samples ? amplitude(samples, frames - start, 880) : 0];
    NSMutableString *metrics = [text mutableCopy];
    for (unsigned i = 0; samples && i < (frames - start) / rate; ++i) {
        const float *window = samples + 2 * i * rate;
        [metrics appendFormat:@"w%u_440=%.8f\nw%u_660=%.8f\nw%u_880=%.8f\n",
            i, amplitude(window, rate, 440), i, amplitude(window, rate, 660),
            i, amplitude(window, rate, 880)];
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
        if (argc != 5) return 2;
        NSString *pidPath = [[NSString stringWithUTF8String:argv[3]] stringByAppendingString:@".pid"];
        [[NSString stringWithFormat:@"%d\n", getpid()] writeToFile:pidPath
            atomically:YES encoding:NSUTF8StringEncoding error:NULL];
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            run(argv[1], atof(argv[2]), argv[3], argv[4]);
        });
        [NSApp run];
    }
    return 0;
}
