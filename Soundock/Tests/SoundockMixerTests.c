#include "SoundockMixer.h"

#include <float.h>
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
    SoundockMixerConfiguration configuration = { 0.5f, 0.5f, true, true };

    SoundockMixerProcess(&configuration, system, 2u, microphone, 2u, output, 2u);
    CHECK(output[0] == 0.5f && output[1] == -0.5f);
    CHECK(output[2] == 0.0f && output[3] == 0.0f);

    configuration.microphone_enabled = false;
    SoundockMixerProcess(&configuration, system, 2u, microphone, 2u, output, 2u);
    CHECK(output[0] == 0.4f && output[1] == -0.4f);

    configuration.system_enabled = false;
    configuration.microphone_enabled = true;
    SoundockMixerProcess(&configuration, system, 2u, microphone, 2u, output, 2u);
    CHECK(output[0] == 0.1f && output[1] == -0.1f);

    configuration.microphone_enabled = false;
    memset(output, 0x7f, sizeof(output));
    SoundockMixerProcess(&configuration, system, 2u, microphone, 2u, output, 2u);
    CHECK(output[0] == 0.0f && output[1] == 0.0f &&
          output[2] == 0.0f && output[3] == 0.0f);
}

static void TestAtomicSourceControl(void)
{
    SoundockMixerControl *control = SoundockMixerControlCreate();
    CHECK(control != NULL);
    SoundockMixerConfiguration configuration =
        SoundockMixerControlGetConfiguration(control);
    CHECK(configuration.system_gain == 0.5f && configuration.microphone_gain == 0.5f);
    CHECK(configuration.system_enabled && configuration.microphone_enabled);

    SoundockMixerControlSetSources(control, false, true);
    configuration = SoundockMixerControlGetConfiguration(control);
    CHECK(!configuration.system_enabled && configuration.microphone_enabled);
    SoundockMixerControlSetSources(control, true, false);
    configuration = SoundockMixerControlGetConfiguration(control);
    CHECK(configuration.system_enabled && !configuration.microphone_enabled);
    SoundockMixerControlSetSources(control, false, false);
    configuration = SoundockMixerControlGetConfiguration(control);
    CHECK(!configuration.system_enabled && !configuration.microphone_enabled);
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
    SoundockMixerNormalizeMicrophone(mono, 3u, output, 3u);
    for(size_t index = 0u; index < 6u; ++index)
    {
        CHECK(output[index] == 0.0f);
    }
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
    for(size_t index = 0u; index < 8u; ++index)
    {
        CHECK(isfinite(output[index]));
        CHECK(output[index] >= -1.0f && output[index] <= 1.0f);
    }
}

static void TestDefensiveInputs(void)
{
    float output[8] = { 9.0f, 9.0f, 9.0f, 9.0f, 9.0f, 9.0f, 9.0f, 9.0f };
    SoundockMixerProcess(NULL, NULL, 0u, NULL, 0u, output, 4u);
    for(size_t index = 0u; index < 8u; ++index)
    {
        CHECK(output[index] == 0.0f);
    }

    SoundockMixerConfiguration configuration = { FLT_MAX, FLT_MAX, true, true };
    const float huge[2] = { FLT_MAX, -FLT_MAX };
    SoundockMixerProcess(&configuration, huge, 1u, huge, 1u, output, 1u);
    CHECK(output[0] == 1.0f && output[1] == -1.0f);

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

    configuration.system_gain = NAN;
    configuration.system_enabled = true;
    configuration.microphone_enabled = false;
    output[0] = 9.0f;
    output[1] = 9.0f;
    SoundockMixerProcess(&configuration, short_source, 1u, NULL, 0u, output, 1u);
    CHECK(output[0] == 0.0f && output[1] == 0.0f);

    float guarded[6] = { 77.0f, 0.0f, 0.0f, 0.0f, 0.0f, 88.0f };
    configuration.system_gain = 0.5f;
    SoundockMixerProcess(
        &configuration, short_source, 1u, NULL, 0u, &guarded[1], 2u);
    CHECK(guarded[0] == 77.0f && guarded[5] == 88.0f);
}

static void TestCallbackSizes(void)
{
    static const uint32_t sizes[] = { 64u, 128u, 256u, 512u, 1024u };
    float source[1024u * 2u];
    float output[1024u * 2u];
    for(size_t index = 0u; index < 1024u * 2u; ++index)
    {
        source[index] = (index & 1u) == 0u ? 0.25f : -0.25f;
    }
    SoundockMixerConfiguration configuration = { 0.5f, 0.5f, true, true };
    for(size_t index = 0u; index < sizeof(sizes) / sizeof(sizes[0]); ++index)
    {
        SoundockMixerProcess(
            &configuration, source, sizes[index], source, sizes[index], output, sizes[index]);
        CHECK(output[0] == 0.25f && output[(size_t)sizes[index] * 2u - 1u] == -0.25f);
    }
}

int main(void)
{
    TestSourceCombinations();
    TestAtomicSourceControl();
    TestMicrophoneNormalization();
    TestMissingFramesAndAliasing();
    TestSanitizeAndClamp();
    TestDefensiveInputs();
    TestCallbackSizes();
    if(gFailures != 0u)
    {
        fprintf(stderr, "%u mixer test assertion(s) failed\n", gFailures);
        return 1;
    }
    puts("Soundock mixer tests passed");
    return 0;
}
