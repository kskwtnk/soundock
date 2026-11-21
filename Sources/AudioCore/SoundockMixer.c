#include "SoundockMixer.h"

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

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

void SoundockMixerProcess(
    const float *system_frames,
    uint32_t system_frame_count,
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
    for(uint32_t frame = 0u; frame < requested_frames; ++frame)
    {
        for(uint32_t channel = 0u; channel < 2u; ++channel)
        {
            const size_t index = (size_t)frame * 2u + channel;
            double mixed = 0.0;
            if(system_frames != NULL &&
               frame < system_frame_count)
            {
                mixed += (double)SoundockMixerFiniteOrZero(system_frames[index]) *
                    0.5;
            }
            if(microphone_frames != NULL &&
               frame < microphone_frame_count)
            {
                mixed += (double)SoundockMixerFiniteOrZero(microphone_frames[index]) *
                    0.5;
            }
            output_frames[index] = SoundockMixerClamp(mixed);
        }
    }
}
