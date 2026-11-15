#ifndef SOUNDOCK_MIXER_H
#define SOUNDOCK_MIXER_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct SoundockMixerConfiguration {
    float system_gain;
    float microphone_gain;
    bool system_enabled;
    bool microphone_enabled;
} SoundockMixerConfiguration;

typedef struct SoundockMixerControl SoundockMixerControl;

SoundockMixerControl *SoundockMixerControlCreate(void);
void SoundockMixerControlDestroy(SoundockMixerControl *control);
void SoundockMixerControlSetSources(
    SoundockMixerControl *control,
    bool system_enabled,
    bool microphone_enabled
);
SoundockMixerConfiguration SoundockMixerControlGetConfiguration(
    const SoundockMixerControl *control
);

// Converts a validated mono/stereo interleaved microphone buffer to stereo.
// Unsupported channel counts produce silence.
void SoundockMixerNormalizeMicrophone(
    const float *input_frames,
    uint32_t input_channels,
    float *stereo_frames,
    uint32_t frame_count
);

typedef struct SoundockMixerSource {
    const float *frames;
    uint32_t frame_count;
} SoundockMixerSource;

// Mixes already-selected system stems and microphone into one destination.
// The caller must omit every source that is unsafe for that destination;
// this function does not resolve or validate process ownership. A missing or
// short stem contributes silence. System gain is applied to each stem and
// clamping happens once after all stems and the microphone have been summed.
// Output may exactly alias a source or microphone buffer, but not partially
// overlap one. Source descriptors and buffers must remain valid for the call.
// The caller bounds source_count and requested_frames before entering RT.
void SoundockMixerProcessSources(
    const SoundockMixerConfiguration *configuration,
    const SoundockMixerSource *system_sources,
    uint32_t source_count,
    const float *microphone_frames,
    uint32_t microphone_frame_count,
    float *output_frames,
    uint32_t requested_frames
);

// As above, but accepts a complete per-destination inclusion mask generated
// before entering RT. A missing mask for nonempty sources is an error, not
// permission to mix everything. On error the output is silenced.
bool SoundockMixerProcessSelectedSources(
    const SoundockMixerConfiguration *configuration,
    const SoundockMixerSource *system_sources,
    const bool *selected_sources,
    uint32_t source_count,
    const float *microphone_frames,
    uint32_t microphone_frame_count,
    float *output_frames,
    uint32_t requested_frames
);

// All buffers are interleaved stereo. Missing source frames are treated as
// silence. Output may exactly alias either source buffer because each sample is
// consumed before its destination is written; arbitrary partial overlap is unsupported.
void SoundockMixerProcess(
    const SoundockMixerConfiguration *configuration,
    const float *system_frames,
    uint32_t system_frame_count,
    const float *microphone_frames,
    uint32_t microphone_frame_count,
    float *output_frames,
    uint32_t requested_frames
);

#ifdef __cplusplus
}
#endif

#endif
