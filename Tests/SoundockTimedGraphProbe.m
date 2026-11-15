// Manual, device-free probe of two real process taps and the timed mix graph.
// It plays only synthetic tones and writes amplitude/health metrics, never PCM.
#define OS_OBJECT_USE_OBJC 0
#import <Foundation/Foundation.h>
#import <AudioToolbox/AudioToolbox.h>

#include <math.h>
#include <signal.h>
#include <spawn.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../Sources/App/SoundockSystemTap.m"
#include "../Sources/App/SoundockAppRingClient.c"

extern char **environ;
static double tonePhase;
static double toneFrequency;

static OSStatus ToneCallback(void *context, AudioUnitRenderActionFlags *flags,
                             const AudioTimeStamp *timestamp, UInt32 bus, UInt32 frames,
                             AudioBufferList *output)
{
    (void)context; (void)flags; (void)timestamp; (void)bus;
    for (UInt32 frame = 0u; frame < frames; ++frame)
    {
        const float sample = 0.05f * (float)sin(tonePhase);
        tonePhase += 2.0 * M_PI * toneFrequency / 48000.0;
        if (tonePhase >= 2.0 * M_PI) tonePhase -= 2.0 * M_PI;
        for (UInt32 buffer = 0u; buffer < output->mNumberBuffers; ++buffer)
            if (output->mBuffers[buffer].mData)
                for (UInt32 channel = 0u; channel < output->mBuffers[buffer].mNumberChannels; ++channel)
                    ((float *)output->mBuffers[buffer].mData)
                        [(size_t)frame * output->mBuffers[buffer].mNumberChannels + channel] = sample;
    }
    return noErr;
}

static int RunTone(double frequency)
{
    const pid_t parent = getppid();
    toneFrequency = frequency;
    AudioComponentDescription description = {
        kAudioUnitType_Output, kAudioUnitSubType_DefaultOutput,
        kAudioUnitManufacturer_Apple, 0u, 0u};
    AudioComponent component = AudioComponentFindNext(NULL, &description);
    AudioUnit unit = NULL;
    if (!component || AudioComponentInstanceNew(component, &unit) != noErr || !unit)
        return 1;
    AudioStreamBasicDescription format = {
        48000.0, kAudioFormatLinearPCM, kAudioFormatFlagsNativeFloatPacked,
        8u, 1u, 8u, 2u, 32u, 0u};
    AURenderCallbackStruct callback = {ToneCallback, NULL};
    if (AudioUnitSetProperty(unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0u,
                             &format, sizeof(format)) != noErr ||
        AudioUnitSetProperty(unit, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0u,
                             &callback, sizeof(callback)) != noErr ||
        AudioUnitInitialize(unit) != noErr || AudioOutputUnitStart(unit) != noErr)
        return 1;
    for (unsigned i = 0u; i < 60u && getppid() == parent; ++i)
        sleep(1u);
    AudioOutputUnitStop(unit);
    AudioUnitUninitialize(unit);
    AudioComponentInstanceDispose(unit);
    return 0;
}

static bool InstallProbeBank(SoundockAppRingClient *client, int32_t pid)
{
    const SoundockConsumerSnapshot snapshot = {
        .revision = 1u, .generation = 77u, .count = 1u,
        .clients = {{100u, pid, 1u}}};
    const size_t page = (size_t)sysconf(_SC_PAGESIZE);
    const size_t size = (SoundockRouteBankSize(1u) + page - 1u) & ~(page - 1u);
    void *mapping = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_ANON | MAP_SHARED, -1, 0);
    if (mapping == MAP_FAILED || !SoundockRouteBankInitialize(mapping, size, snapshot))
    {
        if (mapping != MAP_FAILED) munmap(mapping, size);
        return false;
    }
    client->routes.bank = mapping;
    client->routes.size = size;
    SoundockRouteOpen(&client->routes);
    return true;
}

static double Amplitude(const float *samples, size_t frames, double frequency)
{
    double real = 0.0, imaginary = 0.0;
    for (size_t i = 0u; i < frames; ++i)
    {
        const double phase = 2.0 * M_PI * frequency * (double)i / 48000.0;
        const double sample = samples[i * 2u];
        real += sample * cos(phase);
        imaginary += sample * sin(phase);
    }
    return frames ? 2.0 * hypot(real, imaginary) / (double)frames : 0.0;
}

typedef struct ProbeQuality {
    uint64_t nonfinite;
    uint64_t longest_silence;
    double max_delta;
} ProbeQuality;

static ProbeQuality MeasureQuality(const float *samples, size_t frames)
{
    ProbeQuality quality = {0};
    uint64_t silent = 0u;
    double previous = 0.0;
    for (size_t i = 0u; i < frames; ++i)
    {
        const double left = samples[i * 2u], right = samples[i * 2u + 1u];
        if (!isfinite(left) || !isfinite(right))
        {
            ++quality.nonfinite;
            continue;
        }
        silent = fabs(left) < 0.000001 && fabs(right) < 0.000001 ? silent + 1u : 0u;
        if (silent > quality.longest_silence) quality.longest_silence = silent;
        const double delta = fabs(left - previous);
        if (i && delta > quality.max_delta) quality.max_delta = delta;
        previous = left;
    }
    return quality;
}

static int RunProbe(const char *executable, const char *resultPath)
{
    enum { block = 256u, cycles = 1125u, discardCycles = 188u };
    pid_t children[2] = {0, 0};
    SoundockAppRingClient *clients[2] = {NULL, NULL};
    SoundockTimedCaptureGraph *graph = NULL;
    float *recordings[2] = {NULL, NULL};
    int result = 1;
    const char *error = "initialization failed";
    OSStatus tapErrors[2] = {noErr, noErr};
    const char *frequencies[] = {"440", "660"};
    for (unsigned i = 0u; i < 2u; ++i)
    {
        char *const arguments[] = {(char *)executable, "--tone", (char *)frequencies[i], NULL};
        if (posix_spawn(&children[i], executable, NULL, NULL, arguments, environ) != 0)
            goto done;
    }
    AudioObjectID processes[2] = {kAudioObjectUnknown, kAudioObjectUnknown};
    for (unsigned attempt = 0u; attempt < 50u; ++attempt)
    {
        for (unsigned i = 0u; i < 2u; ++i)
            if (processes[i] == kAudioObjectUnknown)
                processes[i] = SoundockResolveProcess((int32_t)children[i]);
        if (processes[0] != kAudioObjectUnknown && processes[1] != kAudioObjectUnknown)
            break;
        usleep(100000u);
    }
    if (processes[0] == kAudioObjectUnknown || processes[1] == kAudioObjectUnknown)
    {
        error = "tone process objects unavailable";
        goto done;
    }
    for (unsigned i = 0u; i < 2u; ++i)
    {
        clients[i] = SoundockAppRingClientCreateForDevice(i + 1u);
        recordings[i] = calloc((size_t)cycles * block * 2u, sizeof(float));
        if (!clients[i] || !recordings[i] || !InstallProbeBank(clients[i], children[i]))
            goto done;
    }
    mach_timebase_info_data_t timebase;
    if (mach_timebase_info(&timebase) != KERN_SUCCESS || !timebase.numer)
        goto done;
    const double ticksPerFrame = 1000000000.0 * (double)timebase.denom /
        (double)timebase.numer / 48000.0;
    const bool selection[] = {false, true, true, false};
    graph = SoundockTimedCaptureGraphCreate(
        clients, 2u, 77u, processes, 2u, selection, false, block, ticksPerFrame);
    if (!graph)
    {
        error = "capture graph preparation failed";
        goto done;
    }
    if (!SoundockTimedCaptureGraphStartTaps(graph))
    {
        error = "process tap start failed or system audio permission unavailable";
        for (unsigned i = 0u; i < 2u; ++i)
            tapErrors[i] = SoundockSystemTapGetLastError(graph->taps[i]);
        goto done;
    }
    SoundockRouteCycleCache caches[2];
    SoundockRouteCycleCacheInit(&caches[0]);
    SoundockRouteCycleCacheInit(&caches[1]);
    const uint64_t start = mach_absolute_time();
    const uint64_t latency = (uint64_t)(ticksPerFrame * 4800.0);
    if (start <= latency)
        goto done;
    for (uint32_t cycle = 0u; cycle < cycles; ++cycle)
    {
        const uint64_t offset = (uint64_t)((double)cycle * block * ticksPerFrame);
        (void)mach_wait_until(start + offset);
        (void)SoundockTimedCaptureGraphRender(graph, start - latency + offset);
        for (unsigned i = 0u; i < 2u; ++i)
            (void)SoundockRouteReadCommonCycle(
                &clients[i]->routes, &caches[i], 100u, cycle,
                recordings[i] + (size_t)cycle * block * 2u, block);
    }
    const size_t analysisFrames = (cycles - discardCycles) * block;
    const float *first = recordings[0] + (size_t)discardCycles * block * 2u;
    const float *second = recordings[1] + (size_t)discardCycles * block * 2u;
    const double first440 = Amplitude(first, analysisFrames, 440.0);
    const double first660 = Amplitude(first, analysisFrames, 660.0);
    const double second440 = Amplitude(second, analysisFrames, 440.0);
    const double second660 = Amplitude(second, analysisFrames, 660.0);
    const ProbeQuality firstQuality = MeasureQuality(first, analysisFrames);
    const ProbeQuality secondQuality = MeasureQuality(second, analysisFrames);
    const uint32_t warnings = SoundockTimedCaptureGraphGetWarnings(graph);
    FILE *file = fopen(resultPath, "w");
    if (!file) goto done;
    fprintf(file, "first 440=%.8f 660=%.8f\nsecond 440=%.8f 660=%.8f\nwarnings=%u\n",
            first440, first660, second440, second660, warnings);
    fprintf(file, "first silence=%llu max_delta=%.8f nonfinite=%llu\n",
            (unsigned long long)firstQuality.longest_silence, firstQuality.max_delta,
            (unsigned long long)firstQuality.nonfinite);
    fprintf(file, "second silence=%llu max_delta=%.8f nonfinite=%llu\n",
            (unsigned long long)secondQuality.longest_silence, secondQuality.max_delta,
            (unsigned long long)secondQuality.nonfinite);
    result = first440 < 0.001 && first660 > 0.01 &&
        second440 > 0.01 && second660 < 0.001 && warnings == 0u &&
        firstQuality.nonfinite == 0u && secondQuality.nonfinite == 0u &&
        firstQuality.longest_silence < 256u && secondQuality.longest_silence < 256u &&
        firstQuality.max_delta < 0.01 && secondQuality.max_delta < 0.01 ? 0 : 1;
    fprintf(file, "result=%s\n", result == 0 ? "pass" : "fail");
    fclose(file);
    error = NULL;
done:
    SoundockTimedCaptureGraphDestroy(graph);
    for (unsigned i = 0u; i < 2u; ++i)
    {
        SoundockAppRingClientDestroy(clients[i]);
        free(recordings[i]);
        if (children[i] > 0)
        {
            kill(children[i], SIGTERM);
            waitpid(children[i], NULL, 0);
        }
    }
    if (error)
    {
        FILE *file = fopen(resultPath, "w");
        if (file)
        {
            fprintf(file, "error=%s\ntap_errors=%d,%d\nresult=fail\n",
                    error, (int)tapErrors[0], (int)tapErrors[1]);
            fclose(file);
        }
    }
    return result;
}

int main(int argc, char **argv)
{
    @autoreleasepool
    {
        if (argc == 3 && strcmp(argv[1], "--tone") == 0)
            return RunTone(atof(argv[2]));
        if (argc != 2) return 2;
        NSString *pidPath = [NSString stringWithFormat:@"%s.pid", argv[1]];
        NSString *pidText = [NSString stringWithFormat:@"%d\n", getpid()];
        [pidText writeToFile:pidPath atomically:YES encoding:NSUTF8StringEncoding error:NULL];
        return RunProbe(argv[0], argv[1]);
    }
}
