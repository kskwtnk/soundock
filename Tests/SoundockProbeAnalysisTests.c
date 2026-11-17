#include "SoundockProbeAnalysis.h"
#include <assert.h>
#include <stdio.h>

int main(void)
{
    enum { sampleRate = 48000, frames = sampleRate / 20 };
    float samples[frames * 2];
    for (unsigned i = 0; i < frames; ++i)
    {
        const float value = (float)(0.025 * sin(2 * M_PI * 440 * i / sampleRate));
        samples[2 * i] = value;
        samples[2 * i + 1] = value;
    }
    assert(fabs(SoundockProbeAmplitude(samples, frames, 440, sampleRate) - 0.025) < 0.00001);
    assert(SoundockProbeAmplitude(samples, frames, 660, sampleRate) < 0.00001);

    // A short wanted-tone loss and excluded-tone leak remain visible in the
    // same 50 ms interval used by the production analyzer.
    for (unsigned i = 0; i < frames; ++i)
    {
        const double wanted = i < sampleRate / 100
            ? 0 : 0.025 * sin(2 * M_PI * 660 * i / sampleRate);
        const double unwanted = i >= sampleRate / 100 && i < 3 * sampleRate / 200
            ? 0.025 * sin(2 * M_PI * 440 * i / sampleRate) : 0;
        samples[2 * i] = (float)(wanted + unwanted);
        samples[2 * i + 1] = samples[2 * i];
    }
    const double wanted = SoundockProbeAmplitude(samples, frames, 660, sampleRate);
    const double unwanted = SoundockProbeAmplitude(samples, frames, 440, sampleRate);
    assert(wanted > 0.0125 && unwanted > wanted * 0.05);
    puts("Probe 50 ms amplitude and short excluded-tone leak checks passed");
    return 0;
}
