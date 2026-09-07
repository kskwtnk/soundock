// Manual HAL fixture: one process plays a distinct tone while 1..8 IOProcs
// independently record Soundock. Audio callbacks only touch preallocated memory.
#include <AudioToolbox/AudioToolbox.h>
#include <CoreAudio/CoreAudio.h>
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#define RATE 48000u
#define SECONDS 15u
#define FRAMES (RATE * SECONDS)
typedef struct Recording
{
    float *samples;
    _Atomic(uint32_t) used;
    AudioDeviceIOProcID proc;
} Recording;
static double phase, frequency;
static OSStatus tone(void *ctx, AudioUnitRenderActionFlags *flags, const AudioTimeStamp *t,
                     UInt32 bus, UInt32 n, AudioBufferList *data)
{
    (void)ctx;
    (void)flags;
    (void)t;
    (void)bus;
    for (UInt32 i = 0; i < n; i++)
    {
        float value = 0.1f * (float)sin(phase);
        phase += 2 * M_PI * frequency / RATE;
        if (phase > 2 * M_PI)
            phase -= 2 * M_PI;
        for (UInt32 b = 0; b < data->mNumberBuffers; b++)
            if (data->mBuffers[b].mData)
                for (UInt32 ch = 0; ch < data->mBuffers[b].mNumberChannels; ch++)
                    ((float *)data->mBuffers[b].mData)[i * data->mBuffers[b].mNumberChannels + ch] =
                        value;
    }
    return noErr;
}
static OSStatus capture(AudioDeviceID d, const AudioTimeStamp *now, const AudioBufferList *input,
                        const AudioTimeStamp *it, AudioBufferList *output, const AudioTimeStamp *ot,
                        void *ctx)
{
    (void)d;
    (void)now;
    (void)it;
    (void)output;
    (void)ot;
    Recording *r = ctx;
    if (!input || input->mNumberBuffers != 1 || input->mBuffers[0].mNumberChannels != 2 ||
        !input->mBuffers[0].mData)
        return noErr;
    uint32_t used = atomic_load_explicit(&r->used, memory_order_relaxed),
             n = input->mBuffers[0].mDataByteSize / 8;
    if (n > FRAMES - used)
        n = FRAMES - used;
    memcpy(r->samples + 2 * used, input->mBuffers[0].mData, (size_t)n * 8);
    atomic_store_explicit(&r->used, used + n, memory_order_release);
    return noErr;
}
static void check(OSStatus s)
{
    if (s)
    {
        fprintf(stderr, "HAL status %d\n", (int)s);
        exit(1);
    }
}
int main(int argc, char **argv)
{
    if (argc != 4)
    {
        fprintf(stderr, "usage: %s tone-Hz input-client-count output-prefix\n", argv[0]);
        return 1;
    }
    frequency = atof(argv[1]);
    unsigned count = (unsigned)atoi(argv[2]);
    if (frequency < 100 || frequency > 4000 || !count || count > 8)
        return 1;
    CFStringRef uid = CFSTR("com.kskwtnk.soundock.device.dev");
    AudioDeviceID device = 0;
    AudioObjectPropertyAddress a = {kAudioHardwarePropertyTranslateUIDToDevice,
                                    kAudioObjectPropertyScopeGlobal,
                                    kAudioObjectPropertyElementMain};
    UInt32 size = sizeof(device);
    check(AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, sizeof(uid), &uid, &size,
                                     &device));
    if (!device)
        return 1;
    AudioComponentDescription desc = {kAudioUnitType_Output, kAudioUnitSubType_DefaultOutput,
                                      kAudioUnitManufacturer_Apple, 0, 0};
    AudioComponent component = AudioComponentFindNext(NULL, &desc);
    AudioUnit unit = NULL;
    if (!component)
        return 1;
    check(AudioComponentInstanceNew(component, &unit));
    AudioStreamBasicDescription format = {
        RATE, kAudioFormatLinearPCM, kAudioFormatFlagsNativeFloatPacked, 8, 1, 8, 2, 32, 0};
    check(AudioUnitSetProperty(unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0,
                               &format, sizeof(format)));
    AURenderCallbackStruct callback = {tone, NULL};
    check(AudioUnitSetProperty(unit, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0,
                               &callback, sizeof(callback)));
    check(AudioUnitInitialize(unit));
    Recording recordings[8] = {0};
    for (unsigned i = 0; i < count; i++)
    {
        recordings[i].samples = calloc(FRAMES * 2, sizeof(float));
        if (!recordings[i].samples)
            return 1;
        atomic_init(&recordings[i].used, 0);
        check(AudioDeviceCreateIOProcID(device, capture, &recordings[i], &recordings[i].proc));
        check(AudioDeviceStart(device, recordings[i].proc));
    }
    check(AudioOutputUnitStart(unit));
    fprintf(stderr, "PID %d, %u IOProcs, %.0f Hz, %u seconds\n", getpid(), count, frequency,
            SECONDS);
    sleep(SECONDS); // non-RT; manual executable only
    check(AudioOutputUnitStop(unit));
    AudioUnitUninitialize(unit);
    AudioComponentInstanceDispose(unit);
    for (unsigned i = 0; i < count; i++)
    {
        check(AudioDeviceStop(device, recordings[i].proc));
        check(AudioDeviceDestroyIOProcID(device, recordings[i].proc));
        char path[1024];
        snprintf(path, sizeof(path), "%s-%u.f32", argv[3], i);
        FILE *file = fopen(path, "wb");
        if (!file)
            return 1;
        uint32_t frames = atomic_load(&recordings[i].used);
        fwrite(recordings[i].samples, 8, frames, file);
        fclose(file);
        free(recordings[i].samples);
        fprintf(stderr, "%s: %u stereo frames\n", path, frames);
    }
    return 0;
}
