#include "SoundockMixer.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static unsigned int gFailures = 0u;

#define CHECK(condition) do { \
    if(!(condition)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        ++gFailures; \
    } \
} while(0)

static void TestSourceCombinations(void)
{
    const float system[4] = { 0.8f, -0.8f, 0.4f, -0.4f };
    const float microphone[4] = { 0.2f, -0.2f, -0.4f, 0.4f };
    float output[4];
    SoundockMixerControl *control = SoundockMixerControlCreate();
    CHECK(control != NULL);
    SoundockMixerConfiguration configuration = SoundockMixerControlGetConfiguration(control);

    SoundockMixerProcess(&configuration, system, 2u, microphone, 2u, output, 2u);
    CHECK(output[0] == 0.5f && output[1] == -0.5f);
    CHECK(output[2] == 0.0f && output[3] == 0.0f);

    SoundockMixerControlSetSources(control, true, false);
    configuration = SoundockMixerControlGetConfiguration(control);
    SoundockMixerProcess(&configuration, system, 2u, microphone, 2u, output, 2u);
    CHECK(output[0] == 0.4f && output[1] == -0.4f);

    SoundockMixerControlSetSources(control, false, true);
    configuration = SoundockMixerControlGetConfiguration(control);
    SoundockMixerProcess(&configuration, system, 2u, microphone, 2u, output, 2u);
    CHECK(output[0] == 0.1f && output[1] == -0.1f);

    SoundockMixerControlSetSources(control, false, false);
    configuration = SoundockMixerControlGetConfiguration(control);
    memset(output, 0x7f, sizeof(output));
    SoundockMixerProcess(&configuration, system, 2u, microphone, 2u, output, 2u);
    CHECK(output[0] == 0.0f && output[1] == 0.0f &&
          output[2] == 0.0f && output[3] == 0.0f);
    SoundockMixerControlDestroy(control);
}

static void TestMicrophoneNormalization(void)
{
    const float mono[3] = { 0.25f, -0.5f, 1.0f };
    const float stereo[6] = { 0.1f, -0.1f, 0.2f, -0.2f, 0.3f, -0.3f };
    float output[6];
    SoundockMixerNormalizeMicrophone(mono, 1u, output, 3u);
    CHECK(output[0] == 0.25f && output[1] == 0.25f);
    CHECK(output[2] == -0.5f && output[3] == -0.5f);
    CHECK(output[4] == 1.0f && output[5] == 1.0f);

    SoundockMixerNormalizeMicrophone(stereo, 2u, output, 3u);
    CHECK(memcmp(stereo, output, sizeof(stereo)) == 0);
}

static void TestMissingFramesAndAliasing(void)
{
    float microphone[6] = { 0.5f, -0.5f, 1.0f, -1.0f, 0.25f, -0.25f };
    const float system[2] = { 1.0f, 1.0f };
    SoundockMixerConfiguration configuration = { 0.5f, 0.5f, true, true };
    SoundockMixerProcess(&configuration, system, 1u, microphone, 3u, microphone, 3u);
    CHECK(microphone[0] == 0.75f && microphone[1] == 0.25f);
    CHECK(microphone[2] == 0.5f && microphone[3] == -0.5f);
    CHECK(microphone[4] == 0.125f && microphone[5] == -0.125f);
}

static void TestSanitizeAndClamp(void)
{
    const float system[8] = { NAN, INFINITY, -INFINITY, 4.0f, 3.0f, -3.0f, 0.5f, -0.5f };
    const float microphone[8] = { 1.0f, 1.0f, 1.0f, 4.0f, 3.0f, -3.0f, NAN, INFINITY };
    float output[8];
    SoundockMixerConfiguration configuration = { 0.5f, 0.5f, true, true };
    SoundockMixerProcess(&configuration, system, 4u, microphone, 4u, output, 4u);
    CHECK(output[0] == 0.5f && output[1] == 0.5f);
    CHECK(output[2] == 0.5f && output[3] == 1.0f);
    CHECK(output[4] == 1.0f && output[5] == -1.0f);
    CHECK(output[6] == 0.25f && output[7] == -0.25f);
}

static void TestDefensiveInputs(void)
{
    float output[8];
    SoundockMixerConfiguration configuration = { 0.5f, 0.5f, true, true };

    output[0] = 7.0f;
    SoundockMixerProcess(&configuration, NULL, 0u, NULL, 0u, output, 0u);
    CHECK(output[0] == 7.0f);

    const float short_source[2] = { 0.5f, -0.5f };
    configuration.system_gain = 0.5f;
    configuration.microphone_gain = 0.5f;
    SoundockMixerProcess(&configuration, short_source, 1u, NULL, 0u, output, 4u);
    CHECK(output[0] == 0.25f && output[1] == -0.25f);
    for(size_t index = 2u; index < 8u; ++index)
    {
        CHECK(output[index] == 0.0f);
    }

    float guarded[6] = { 77.0f, 0.0f, 0.0f, 0.0f, 0.0f, 88.0f };
    configuration.system_gain = 0.5f;
    SoundockMixerProcess(
        &configuration, short_source, 1u, NULL, 0u, &guarded[1], 2u);
    CHECK(guarded[0] == 77.0f && guarded[5] == 88.0f);
}

static void TestCallbackBlock(void)
{
    enum { frames = 512, samples = frames * 2 };
    float source[samples];
    float guarded[samples + 2];
    for(size_t index = 0u; index < samples; ++index)
        source[index] = (index & 1u) == 0u ? 0.25f : -0.25f;
    guarded[0] = 77.0f;
    guarded[samples + 1] = 88.0f;
    SoundockMixerConfiguration configuration = { 0.5f, 0.5f, true, true };
    SoundockMixerProcess(
        &configuration, source, frames, source, frames, &guarded[1], frames);
    CHECK(memcmp(source, &guarded[1], sizeof(source)) == 0);
    CHECK(guarded[0] == 77.0f && guarded[samples + 1] == 88.0f);
}

int main(void)
{
    TestSourceCombinations();
    TestMicrophoneNormalization();
    TestMissingFramesAndAliasing();
    TestSanitizeAndClamp();
    TestDefensiveInputs();
    TestCallbackBlock();
    if(gFailures != 0u)
    {
        fprintf(stderr, "%u mixer test assertion(s) failed\n", gFailures);
        return 1;
    }
    puts("Soundock mixer tests passed");
    return 0;
}
