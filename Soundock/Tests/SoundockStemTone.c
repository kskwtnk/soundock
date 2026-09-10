#include <AudioToolbox/AudioToolbox.h>

#include <math.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#define SOUNDOCK_STEM_RATE 48000.0

typedef struct SoundockStemToneState {
    double phase;
    double frequency;
} SoundockStemToneState;

static volatile sig_atomic_t g_should_stop = 0;

static void SoundockStemToneHandleSignal(int signal_number)
{
    (void)signal_number;
    g_should_stop = 1;
}

static OSStatus SoundockStemToneRender(
    void *context,
    AudioUnitRenderActionFlags *action_flags,
    const AudioTimeStamp *timestamp,
    UInt32 bus_number,
    UInt32 frame_count,
    AudioBufferList *output_data
)
{
    (void)action_flags;
    (void)timestamp;
    (void)bus_number;
    SoundockStemToneState *state = context;
    if(state == NULL || output_data == NULL)
    {
        return noErr;
    }

    for(UInt32 frame = 0u; frame < frame_count; ++frame)
    {
        const float sample = 0.1f * (float)sin(state->phase);
        state->phase += 2.0 * M_PI * state->frequency / SOUNDOCK_STEM_RATE;
        if(state->phase >= 2.0 * M_PI)
        {
            state->phase -= 2.0 * M_PI;
        }
        for(UInt32 buffer_index = 0u;
            buffer_index < output_data->mNumberBuffers;
            ++buffer_index)
        {
            AudioBuffer *buffer = &output_data->mBuffers[buffer_index];
            if(buffer->mData == NULL)
            {
                continue;
            }
            float *samples = buffer->mData;
            for(UInt32 channel = 0u; channel < buffer->mNumberChannels; ++channel)
            {
                samples[(size_t)frame * buffer->mNumberChannels + channel] = sample;
            }
        }
    }
    return noErr;
}

static bool SoundockStemToneCheck(OSStatus status, const char *operation)
{
    if(status == noErr)
    {
        return true;
    }
    fprintf(stderr, "%s failed with OSStatus %d\n", operation, (int)status);
    return false;
}

int main(int argc, char **argv)
{
    if(argc != 3)
    {
        fprintf(stderr, "usage: %s frequency-hz duration-seconds\n", argv[0]);
        return 64;
    }
    const double frequency = strtod(argv[1], NULL);
    const unsigned duration_seconds = (unsigned)strtoul(argv[2], NULL, 10);
    if(frequency < 100.0 || frequency > 4000.0 || duration_seconds == 0u)
    {
        fprintf(stderr, "frequency must be 100...4000 Hz and duration must be positive\n");
        return 64;
    }

    signal(SIGTERM, SoundockStemToneHandleSignal);
    signal(SIGINT, SoundockStemToneHandleSignal);

    AudioComponentDescription component_description = {
        kAudioUnitType_Output,
        kAudioUnitSubType_DefaultOutput,
        kAudioUnitManufacturer_Apple,
        0u,
        0u
    };
    AudioComponent component = AudioComponentFindNext(NULL, &component_description);
    AudioUnit audio_unit = NULL;
    if(component == NULL ||
       !SoundockStemToneCheck(
           AudioComponentInstanceNew(component, &audio_unit),
           "AudioComponentInstanceNew"))
    {
        return 1;
    }

    AudioStreamBasicDescription format = {
        SOUNDOCK_STEM_RATE,
        kAudioFormatLinearPCM,
        kAudioFormatFlagsNativeFloatPacked,
        2u * (UInt32)sizeof(float),
        1u,
        2u * (UInt32)sizeof(float),
        2u,
        32u,
        0u
    };
    SoundockStemToneState state = { 0.0, frequency };
    AURenderCallbackStruct callback = { SoundockStemToneRender, &state };
    bool ready = SoundockStemToneCheck(
        AudioUnitSetProperty(
            audio_unit,
            kAudioUnitProperty_StreamFormat,
            kAudioUnitScope_Input,
            0u,
            &format,
            sizeof(format)),
        "AudioUnitSetProperty(format)") &&
        SoundockStemToneCheck(
            AudioUnitSetProperty(
                audio_unit,
                kAudioUnitProperty_SetRenderCallback,
                kAudioUnitScope_Input,
                0u,
                &callback,
                sizeof(callback)),
            "AudioUnitSetProperty(callback)") &&
        SoundockStemToneCheck(AudioUnitInitialize(audio_unit), "AudioUnitInitialize") &&
        SoundockStemToneCheck(AudioOutputUnitStart(audio_unit), "AudioOutputUnitStart");
    if(!ready)
    {
        (void)AudioComponentInstanceDispose(audio_unit);
        return 1;
    }

    fprintf(stderr, "Soundock stem tone PID %d: %.0f Hz\n", getpid(), frequency);
    for(unsigned elapsed = 0u;
        elapsed < duration_seconds && !g_should_stop;
        ++elapsed)
    {
        const struct timespec one_second = { 1, 0 };
        (void)nanosleep(&one_second, NULL);
    }

    (void)AudioOutputUnitStop(audio_unit);
    (void)AudioUnitUninitialize(audio_unit);
    (void)AudioComponentInstanceDispose(audio_unit);
    return 0;
}
