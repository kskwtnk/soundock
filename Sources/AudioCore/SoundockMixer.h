#ifndef SOUNDOCK_MIXER_H
#define SOUNDOCK_MIXER_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Converts a validated mono/stereo interleaved microphone buffer to stereo.
// Unsupported channel counts produce silence.
void SoundockMixerNormalizeMicrophone(
    const float *input_frames,
    uint32_t input_channels,
    float *stereo_frames,
    uint32_t frame_count
);

// Each source has fixed gain 0.5. All buffers are interleaved stereo.
// Missing source frames are treated as silence. Output may exactly alias either source buffer because each sample is
// consumed before its destination is written; arbitrary partial overlap is unsupported.
void SoundockMixerProcess(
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
