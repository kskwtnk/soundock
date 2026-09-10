#include <AudioToolbox/AudioToolbox.h>
#include <CoreAudio/CoreAudio.h>
#include <math.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#include "SoundockRealtimeDiagnostics.h"

#define SOUNDOCK_DIAGNOSTIC_RATE 48000u
#define SOUNDOCK_DIAGNOSTIC_MAX_FRAMES 4096u

typedef struct SoundockLiveProbe {
    AudioUnit unit;
    SoundockRealtimeObserver *observer;
    float scratch[SOUNDOCK_DIAGNOSTIC_MAX_FRAMES * 2u];
} SoundockLiveProbe;

static _Atomic(bool) gStop;

static void SoundockStopProbe(int signal_number)
{
    (void)signal_number;
    atomic_store_explicit(&gStop, true, memory_order_release);
}

static void SoundockCheck(OSStatus status, const char *operation)
{
    if(status != noErr)
    {
        fprintf(stderr, "%s failed: OSStatus %d\n", operation, (int)status);
        exit(1);
    }
}

static AudioDeviceID SoundockDevDevice(void)
{
    CFStringRef uid = CFSTR("com.kskwtnk.soundock.device.dev");
    AudioDeviceID device = kAudioObjectUnknown;
    AudioObjectPropertyAddress address = {
        kAudioHardwarePropertyTranslateUIDToDevice,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain
    };
    UInt32 size = sizeof(device);
    SoundockCheck(AudioObjectGetPropertyData(
        kAudioObjectSystemObject, &address, sizeof(uid), &uid, &size, &device),
        "translate Soundock Dev UID");
    if(device == kAudioObjectUnknown)
    {
        fprintf(stderr, "Soundock Dev Virtual Device is not installed.\n");
        exit(1);
    }
    return device;
}

static OSStatus SoundockCapture(
    void *context,
    AudioUnitRenderActionFlags *flags,
    const AudioTimeStamp *timestamp,
    UInt32 bus,
    UInt32 frames,
    AudioBufferList *output)
{
    (void)bus;
    (void)output;
    SoundockLiveProbe *probe = context;
    if(probe == NULL || probe->unit == NULL || frames > SOUNDOCK_DIAGNOSTIC_MAX_FRAMES)
        return noErr;
    AudioBufferList input = {
        .mNumberBuffers = 1u,
        .mBuffers = {{
            .mNumberChannels = 2u,
            .mDataByteSize = frames * 2u * (UInt32)sizeof(float),
            .mData = probe->scratch
        }}
    };
    const OSStatus status = AudioUnitRender(
        probe->unit, flags, timestamp, 1u, frames, &input);
    if(status == noErr)
    {
        SoundockRealtimeObserverRecordPCM(
            probe->observer,
            (timestamp->mFlags & kAudioTimeStampHostTimeValid) != 0u
                ? timestamp->mHostTime : 0u,
            (timestamp->mFlags & kAudioTimeStampSampleTimeValid) != 0u
                ? timestamp->mSampleTime : 0.0,
            frames,
            timestamp->mFlags,
            probe->scratch,
            2u);
    }
    return status;
}

static void SoundockStart(SoundockLiveProbe *probe)
{
    AudioComponentDescription description = {
        kAudioUnitType_Output,
        kAudioUnitSubType_HALOutput,
        kAudioUnitManufacturer_Apple,
        0u,
        0u
    };
    AudioComponent component = AudioComponentFindNext(NULL, &description);
    if(component == NULL)
    {
        fprintf(stderr, "AUHAL component is unavailable.\n");
        exit(1);
    }
    SoundockCheck(AudioComponentInstanceNew(component, &probe->unit), "create AUHAL");
    UInt32 enabled = 1u;
    UInt32 disabled = 0u;
    SoundockCheck(AudioUnitSetProperty(
        probe->unit, kAudioOutputUnitProperty_EnableIO, kAudioUnitScope_Input, 1u,
        &enabled, sizeof(enabled)), "enable AUHAL input");
    SoundockCheck(AudioUnitSetProperty(
        probe->unit, kAudioOutputUnitProperty_EnableIO, kAudioUnitScope_Output, 0u,
        &disabled, sizeof(disabled)), "disable AUHAL output");
    AudioDeviceID device = SoundockDevDevice();
    SoundockCheck(AudioUnitSetProperty(
        probe->unit, kAudioOutputUnitProperty_CurrentDevice, kAudioUnitScope_Global, 0u,
        &device, sizeof(device)), "select Soundock Dev");
    AudioStreamBasicDescription format = {
        SOUNDOCK_DIAGNOSTIC_RATE,
        kAudioFormatLinearPCM,
        kAudioFormatFlagsNativeFloatPacked,
        2u * (UInt32)sizeof(float),
        1u,
        2u * (UInt32)sizeof(float),
        2u,
        8u * (UInt32)sizeof(float),
        0u
    };
    SoundockCheck(AudioUnitSetProperty(
        probe->unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output, 1u,
        &format, sizeof(format)), "set AUHAL format");
    AURenderCallbackStruct callback = {SoundockCapture, probe};
    SoundockCheck(AudioUnitSetProperty(
        probe->unit, kAudioOutputUnitProperty_SetInputCallback, kAudioUnitScope_Global, 0u,
        &callback, sizeof(callback)), "set AUHAL callback");
    SoundockCheck(AudioUnitInitialize(probe->unit), "initialize AUHAL");
    SoundockCheck(AudioOutputUnitStart(probe->unit), "start AUHAL");
}

static void SoundockStop(SoundockLiveProbe *probe)
{
    if(probe->unit != NULL)
    {
        (void)AudioOutputUnitStop(probe->unit);
        (void)AudioUnitUninitialize(probe->unit);
        (void)AudioComponentInstanceDispose(probe->unit);
        probe->unit = NULL;
    }
}

static double SoundockUnixTime(void)
{
    struct timespec now = {0};
    (void)clock_gettime(CLOCK_REALTIME, &now);
    return (double)now.tv_sec + (double)now.tv_nsec / 1000000000.0;
}

static void SoundockPrintSnapshot(const SoundockRealtimeSnapshot *s)
{
    const double rms = s->analyzed_sample_count > 0u
        ? sqrt(s->square_sum / (double)s->analyzed_sample_count) : 0.0;
    printf("{\"source\":\"virtual-input-probe\",\"unix_time\":%.6f,"
           "\"callbacks\":%llu,\"frames\":%llu,\"host_time\":%llu,"
           "\"sample_time\":%.3f,\"callback_frames\":%u,"
           "\"min_callback_frames\":%u,\"max_callback_frames\":%u,"
           "\"peak\":%.9g,\"rms\":%.9g,\"last_callback_peak\":%.9g,"
           "\"analyzed_samples\":%llu,\"square_sum\":%.9g,"
           "\"last_callback_rms\":%.9g,\"clipped_samples\":%llu,"
           "\"nonfinite_samples\":%llu,\"silent_frames\":%llu,"
           "\"max_silent_run_frames\":%llu,\"large_sample_deltas\":%llu,"
           "\"max_sample_delta\":%.9g,\"timestamp_discontinuities\":%llu,"
           "\"max_timestamp_error_frames\":%.3f,\"host_time_regressions\":%llu}\n",
           SoundockUnixTime(),
           (unsigned long long)s->callback_count,
           (unsigned long long)s->frame_count,
           (unsigned long long)s->host_time,
           s->sample_time,
           s->callback_frames,
           s->minimum_callback_frames,
           s->maximum_callback_frames,
           s->peak,
           rms,
           s->callback_peak,
           (unsigned long long)s->analyzed_sample_count,
           s->square_sum,
           s->callback_rms,
           (unsigned long long)s->clipped_sample_count,
           (unsigned long long)s->nonfinite_sample_count,
           (unsigned long long)s->silent_frame_count,
           (unsigned long long)s->maximum_silent_run_frames,
           (unsigned long long)s->large_sample_delta_count,
           s->maximum_sample_delta,
           (unsigned long long)s->sample_time_discontinuity_count,
           s->maximum_sample_time_error,
           (unsigned long long)s->host_time_regression_count);
    fflush(stdout);
}

int main(int argc, char **argv)
{
    unsigned seconds = 900u;
    if(argc == 2)
    {
        char *end = NULL;
        const unsigned long parsed = strtoul(argv[1], &end, 10);
        if(end == argv[1] || *end != '\0' || parsed == 0u || parsed > 3600u)
        {
            fprintf(stderr, "seconds must be between 1 and 3600\n");
            return 2;
        }
        seconds = (unsigned)parsed;
    }
    else if(argc != 1)
    {
        fprintf(stderr, "usage: %s [seconds]\n", argv[0]);
        return 2;
    }
    atomic_init(&gStop, false);
    (void)signal(SIGINT, SoundockStopProbe);
    (void)signal(SIGTERM, SoundockStopProbe);
    SoundockLiveProbe probe = {.observer = SoundockRealtimeObserverCreate()};
    if(probe.observer == NULL)
        return 1;
    SoundockStart(&probe);
    for(unsigned elapsed = 0u;
        elapsed < seconds && !atomic_load_explicit(&gStop, memory_order_acquire);
        ++elapsed)
    {
        sleep(1u);
        SoundockRealtimeSnapshot snapshot = {0};
        if(SoundockRealtimeObserverGetSnapshot(probe.observer, &snapshot))
            SoundockPrintSnapshot(&snapshot);
    }
    SoundockStop(&probe);
    SoundockRealtimeObserverDestroy(probe.observer);
    return 0;
}
