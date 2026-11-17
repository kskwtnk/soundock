#ifndef SOUNDOCK_PROBE_ANALYSIS_H
#define SOUNDOCK_PROBE_ANALYSIS_H

#include <math.h>
#include <stdbool.h>
#include <stdint.h>

// Non-realtime analysis of the left channel of interleaved stereo PCM.
static void SoundockProbeComponents(const float *samples, uint32_t frames,
                                    double hz, double sampleRate,
                                    double *real, double *imaginary)
{
    *real = 0;
    *imaginary = 0;
    for (uint32_t i = 0; i < frames; ++i) {
        double angle = 2.0 * M_PI * hz * i / sampleRate;
        *real += samples[2 * i] * cos(angle);
        *imaginary += samples[2 * i] * sin(angle);
    }
}

static double SoundockProbeAmplitude(const float *samples, uint32_t frames,
                                     double hz, double sampleRate)
{
    double real, imaginary;
    SoundockProbeComponents(samples, frames, hz, sampleRate, &real, &imaginary);
    return frames ? 2.0 * hypot(real, imaginary) / frames : 0;
}

#endif
