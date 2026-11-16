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

static double SoundockProbeShortWindowAmplitude(
    const float *window, uint32_t frames, double hz, uint32_t sampleRate)
{
    const uint32_t shortFrames = sampleRate / 20u;
    if (!shortFrames) return 0;
    double energy = 0;
    uint32_t count = 0;
    for (uint32_t offset = 0; offset + shortFrames <= frames; offset += shortFrames) {
        const double value = SoundockProbeAmplitude(window + 2u * offset, shortFrames, hz, sampleRate);
        energy += value * value;
        ++count;
    }
    return count ? sqrt(energy / count) : 0;
}

// Estimate local frequency offsets between adjacent 50 ms windows. This is
// meaningful only when the tone dominates both windows; it does not identify
// the cause of a change or establish whether it is audible.
static bool SoundockProbeFrequencyOffsets(
    const float *window, uint32_t frames, double hz, uint32_t sampleRate,
    double *minimum, double *maximum)
{
    const uint32_t shortFrames = sampleRate / 20u;
    if (!shortFrames || frames / shortFrames < 2u || !minimum || !maximum)
        return false;
    double previousReal, previousImaginary;
    SoundockProbeComponents(window, shortFrames, hz, sampleRate, &previousReal, &previousImaginary);
    if (hypot(previousReal, previousImaginary) * 2.0 / shortFrames < 0.0002)
        return false;
    *minimum = INFINITY;
    *maximum = -INFINITY;
    for (uint32_t offset = shortFrames; offset + shortFrames <= frames; offset += shortFrames) {
        double real, imaginary;
        SoundockProbeComponents(window + 2u * offset, shortFrames, hz, sampleRate, &real, &imaginary);
        if (hypot(real, imaginary) * 2.0 / shortFrames < 0.0002)
            return false;
        const double angle = atan2(previousImaginary * real - previousReal * imaginary,
                                   previousReal * real + previousImaginary * imaginary);
        const double expected = 2.0 * M_PI * hz * shortFrames / sampleRate;
        const double difference = atan2(sin(angle - expected), cos(angle - expected));
        const double offsetHz = difference * sampleRate / (2.0 * M_PI * shortFrames);
        if (offsetHz < *minimum) *minimum = offsetHz;
        if (offsetHz > *maximum) *maximum = offsetHz;
        previousReal = real;
        previousImaginary = imaginary;
    }
    return true;
}

#endif
