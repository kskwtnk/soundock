#include "SoundockProbeAnalysis.h"
#include <assert.h>
#include <stdio.h>

int main(void)
{
    enum { sampleRate = 48000, frames = sampleRate / 4 };
    float samples[frames * 2];
    for (unsigned i = 0; i < frames; ++i) {
        // Alternating phase every 50 ms almost cancels the coherent 250 ms
        // result even though the 440 Hz source is present throughout.
        const double sign = (i / (sampleRate / 20)) % 2 ? -1.0 : 1.0;
        const float value = (float)(0.025 * sign * sin(2 * M_PI * 440 * i / sampleRate));
        samples[2 * i] = samples[2 * i + 1] = value;
    }
    const double coherent = SoundockProbeAmplitude(samples, frames, 440, sampleRate);
    const double shortRMS = SoundockProbeShortWindowAmplitude(samples, frames, 440, sampleRate);
    const double excluded = SoundockProbeShortWindowAmplitude(samples, frames, 660, sampleRate);
    assert(coherent < 0.006);
    assert(fabs(shortRMS - 0.025) < 0.00001);
    assert(excluded < 0.00001);
    for (unsigned i = 0; i < frames; ++i) {
        const float value = (float)(0.025 * sin(2 * M_PI * 442 * i / sampleRate));
        samples[2 * i] = samples[2 * i + 1] = value;
    }
    double minimum, maximum;
    assert(SoundockProbeFrequencyOffsets(samples, frames, 440, sampleRate, &minimum, &maximum));
    assert(minimum > 1.9 && maximum < 2.1);
    for (unsigned i = 0; i < frames * 2; ++i) samples[i] = 0;
    assert(!SoundockProbeFrequencyOffsets(samples, frames, 440, sampleRate, &minimum, &maximum));
    puts("Probe frequency analysis preserves phase-varying tones and rejects other frequencies");
    return 0;
}
