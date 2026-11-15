#include "SoundockMixer.h"

#include <math.h>
#include <stddef.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum {
    kSoundockMixerSystemEnabled = 1u << 0u,
    kSoundockMixerMicrophoneEnabled = 1u << 1u
};

struct SoundockMixerControl {
    _Atomic(uint32_t) enabled_sources;
};

SoundockMixerControl *SoundockMixerControlCreate(void)
{
    SoundockMixerControl *control = calloc(1u, sizeof(*control));
    if(control != NULL)
    {
        atomic_init(
            &control->enabled_sources,
            kSoundockMixerSystemEnabled | kSoundockMixerMicrophoneEnabled
        );
    }
    return control;
}

void SoundockMixerControlDestroy(SoundockMixerControl *control)
{
    free(control);
}

void SoundockMixerControlSetSources(
    SoundockMixerControl *control,
    bool system_enabled,
    bool microphone_enabled
)
{
    if(control == NULL)
    {
        return;
    }
    uint32_t enabled_sources = 0u;
    if(system_enabled)
    {
        enabled_sources |= kSoundockMixerSystemEnabled;
    }
    if(microphone_enabled)
    {
        enabled_sources |= kSoundockMixerMicrophoneEnabled;
    }
    atomic_store_explicit(
        &control->enabled_sources, enabled_sources, memory_order_release);
}

SoundockMixerConfiguration SoundockMixerControlGetConfiguration(
    const SoundockMixerControl *control
)
{
    SoundockMixerConfiguration configuration = { 0.5f, 0.5f, false, false };
    if(control == NULL)
    {
        return configuration;
    }
    const uint32_t enabled_sources = atomic_load_explicit(
        &control->enabled_sources, memory_order_acquire);
    configuration.system_enabled =
        (enabled_sources & kSoundockMixerSystemEnabled) != 0u;
    configuration.microphone_enabled =
        (enabled_sources & kSoundockMixerMicrophoneEnabled) != 0u;
    return configuration;
}

void SoundockMixerNormalizeMicrophone(
    const float *input_frames,
    uint32_t input_channels,
    float *stereo_frames,
    uint32_t frame_count
)
{
    if(stereo_frames == NULL)
    {
        return;
    }
    if(input_frames == NULL || (input_channels != 1u && input_channels != 2u))
    {
        memset(stereo_frames, 0, (size_t)frame_count * 2u * sizeof(float));
        return;
    }
    if(input_channels == 2u)
    {
        memmove(stereo_frames, input_frames, (size_t)frame_count * 2u * sizeof(float));
        return;
    }
    for(uint32_t frame = 0u; frame < frame_count; ++frame)
    {
        const float sample = input_frames[frame];
        stereo_frames[(size_t)frame * 2u] = sample;
        stereo_frames[(size_t)frame * 2u + 1u] = sample;
    }
}

static float SoundockMixerFiniteOrZero(float sample)
{
    return isfinite(sample) ? sample : 0.0f;
}

static float SoundockMixerClamp(double sample)
{
    if(sample > 1.0f)
    {
        return 1.0f;
    }
    if(sample < -1.0f)
    {
        return -1.0f;
    }
    return sample;
}

static void SoundockMixerProcessSourcesInternal(
    const SoundockMixerConfiguration *configuration,
    const SoundockMixerSource *system_sources,
    const bool *selected_sources,
    uint32_t source_count,
    const float *microphone_frames,
    uint32_t microphone_frame_count,
    float *output_frames,
    uint32_t requested_frames
)
{
    if(output_frames == NULL)
    {
        return;
    }
    if(configuration == NULL)
    {
        memset(output_frames, 0, (size_t)requested_frames * 2u * sizeof(float));
        return;
    }

    const float system_gain = isfinite(configuration->system_gain)
        ? configuration->system_gain : 0.0f;
    const float microphone_gain = isfinite(configuration->microphone_gain)
        ? configuration->microphone_gain : 0.0f;
    for(uint32_t frame = 0u; frame < requested_frames; ++frame)
    {
        for(uint32_t channel = 0u; channel < 2u; ++channel)
        {
            const size_t index = (size_t)frame * 2u + channel;
            double mixed = 0.0;
            if(configuration->system_enabled && system_sources != NULL)
            {
                for(uint32_t source = 0u; source < source_count; ++source)
                {
                    if((selected_sources == NULL || selected_sources[source]) &&
                       system_sources[source].frames != NULL &&
                       frame < system_sources[source].frame_count)
                    {
                        mixed += (double)SoundockMixerFiniteOrZero(
                            system_sources[source].frames[index]) * (double)system_gain;
                    }
                }
            }
            if(configuration->microphone_enabled && microphone_frames != NULL &&
               frame < microphone_frame_count)
            {
                mixed += (double)SoundockMixerFiniteOrZero(microphone_frames[index]) *
                    (double)microphone_gain;
            }
            output_frames[index] = SoundockMixerClamp(mixed);
        }
    }
}

void SoundockMixerProcessSources(
    const SoundockMixerConfiguration *configuration,
    const SoundockMixerSource *system_sources,
    uint32_t source_count,
    const float *microphone_frames,
    uint32_t microphone_frame_count,
    float *output_frames,
    uint32_t requested_frames
)
{
    SoundockMixerProcessSourcesInternal(
        configuration, system_sources, NULL, source_count, microphone_frames,
        microphone_frame_count, output_frames, requested_frames);
}

bool SoundockMixerProcessSelectedSources(
    const SoundockMixerConfiguration *configuration,
    const SoundockMixerSource *system_sources,
    const bool *selected_sources,
    uint32_t source_count,
    const float *microphone_frames,
    uint32_t microphone_frame_count,
    float *output_frames,
    uint32_t requested_frames
)
{
    if(output_frames == NULL)
        return false;
    if(configuration == NULL ||
       (source_count != 0u && (system_sources == NULL || selected_sources == NULL)))
    {
        memset(output_frames, 0, (size_t)requested_frames * 2u * sizeof(float));
        return false;
    }
    SoundockMixerProcessSourcesInternal(
        configuration, system_sources, selected_sources, source_count, microphone_frames,
        microphone_frame_count, output_frames, requested_frames);
    return true;
}

void SoundockMixerProcess(
    const SoundockMixerConfiguration *configuration,
    const float *system_frames,
    uint32_t system_frame_count,
    const float *microphone_frames,
    uint32_t microphone_frame_count,
    float *output_frames,
    uint32_t requested_frames
)
{
    const SoundockMixerSource system = { system_frames, system_frame_count };
    SoundockMixerProcessSources(
        configuration, &system, 1u, microphone_frames, microphone_frame_count,
        output_frames, requested_frames);
}
