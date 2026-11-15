#define OS_OBJECT_USE_OBJC 0
// Execute the production tap description and callbacks with simulated HAL APIs.
// No real capture, permissions, devices, or coreaudiod changes are performed.
#import "../Sources/App/SoundockSystemTap.h"
#import <CoreAudio/AudioHardwareTapping.h>
#import <CoreAudio/CATapDescription.h>
#import <Foundation/Foundation.h>

#include <assert.h>
#include <string.h>

static unsigned descriptions;
static AudioObjectID included_processes[64];
static unsigned included_process_count;
static bool tap_exclusive;

static OSStatus FakeProperty(
    AudioObjectID object,
    const AudioObjectPropertyAddress *address,
    UInt32 qualifier_size,
    const void *qualifier,
    UInt32 *size,
    void *output)
{
    (void)size;
    (void)qualifier_size;
    (void)qualifier;
    if(address->mSelector == kAudioTapPropertyFormat)
    {
        *(AudioStreamBasicDescription *)output = (AudioStreamBasicDescription){
            48000,
            kAudioFormatLinearPCM,
            kAudioFormatFlagsNativeFloatPacked,
            8,
            1,
            8,
            2,
            32,
            0
        };
        return noErr;
    }
    if(address->mSelector == kAudioTapPropertyUID)
    {
        *(CFStringRef *)output = CFStringCreateWithFormat(
            NULL, NULL, CFSTR("fake-%u"), object);
        return noErr;
    }
    if(address->mSelector == kAudioDevicePropertyDeviceIsAlive)
    {
        *(UInt32 *)output = 1u;
        return noErr;
    }
    return kAudioHardwareUnknownPropertyError;
}

static OSStatus FakeTap(CATapDescription *description, AudioObjectID *identifier)
{
    assert(description.processes.count <= 64u);
    assert(description.isPrivate);
    assert(description.isMixdown);
    assert(!description.isMono);
    tap_exclusive = description.isExclusive;
    included_process_count = (unsigned)description.processes.count;
    for(unsigned index = 0u; index < included_process_count; ++index)
        included_processes[index] = description.processes[index].unsignedIntValue;
    *identifier = ++descriptions + 2000u;
    return noErr;
}

static OSStatus FakeDestroy(AudioObjectID object)
{
    (void)object;
    return noErr;
}

static OSStatus FakeAggregate(CFDictionaryRef description, AudioObjectID *identifier)
{
    (void)description;
    *identifier = 3000u + descriptions;
    return noErr;
}

static OSStatus FakeProc(
    AudioObjectID device,
    AudioDeviceIOProc callback,
    void *context,
    AudioDeviceIOProcID *identifier)
{
    (void)device;
    (void)callback;
    *identifier = (AudioDeviceIOProcID)context;
    return noErr;
}

static OSStatus FakeIO(AudioObjectID device, AudioDeviceIOProcID identifier)
{
    (void)device;
    (void)identifier;
    return noErr;
}

#define AudioObjectGetPropertyData FakeProperty
#define AudioHardwareCreateProcessTap FakeTap
#define AudioHardwareDestroyProcessTap FakeDestroy
#define AudioHardwareCreateAggregateDevice FakeAggregate
#define AudioHardwareDestroyAggregateDevice FakeDestroy
#define AudioDeviceCreateIOProcID FakeProc
#define AudioDeviceDestroyIOProcID FakeIO
#define AudioDeviceStart FakeIO
#define AudioDeviceStop FakeIO
#include "../Sources/App/SoundockSystemTap.m"
#undef AudioObjectGetPropertyData
#include "../Sources/App/SoundockAppRingClient.c"

static void InstallSnapshot(
    SoundockAppRingClient *client,
    SoundockConsumerSnapshot snapshot)
{
    SoundockRouteClose(&client->routes);
    if(client->routes.bank != NULL)
    {
        assert(munmap(client->routes.bank, client->routes.size) == 0);
    }
    size_t size = SoundockRouteBankSize(snapshot.count);
    size = (size + 16383u) & ~(size_t)16383u;
    void *memory = mmap(
        NULL, size, PROT_READ | PROT_WRITE, MAP_ANON | MAP_SHARED, -1, 0);
    assert(memory != MAP_FAILED);
    assert(SoundockRouteBankInitialize(memory, size, snapshot));
    client->routes.bank = memory;
    client->routes.size = size;
    if(client->device_manifest == NULL)
    {
        client->device_manifest = malloc(sizeof(*client->device_manifest));
        assert(client->device_manifest != NULL);
        client->device_manifest[0] = client->device;
        client->device_count = 1u;
    }
    SoundockRouteOpen(&client->routes);
}

// Model separate device banks with real app writers and the driver's common
// cycle reader. Source lists are supplied by the test, not a process resolver.
// This does not create HAL devices or test clock alignment between tap IOProcs.
static void TestIndependentDeviceBanks(void)
{
    enum { device_count = 3, frame_count = 2, samples = frame_count * 2 };
    SoundockAppRingClient *devices[device_count] = {0};
    SoundockRouteCycleCache caches[device_count];
    for(unsigned i = 0; i < device_count; ++i)
    {
        devices[i] = SoundockAppRingClientCreateForDevice(i + 1u);
        assert(devices[i] != NULL);
        SoundockRouteCycleCacheInit(&caches[i]);
        SoundockConsumerSnapshot snapshot = {
            .revision = 1u,
            .generation = 100u,
            .count = i == 0u ? 2u : 1u,
            .clients = {{100u, 10, 1u}, {101u, 11, 2u}}
        };
        // Client IDs can be the same on different devices. Device 0 has two
        // consumers, which must receive the same cached block.
        InstallSnapshot(devices[i], snapshot);
    }
    const uint64_t manifest[] = {1u, 2u, 3u};
    for(unsigned i = 0; i < device_count; ++i)
    {
        free(devices[i]->device_manifest);
        devices[i]->device_manifest = malloc(sizeof(manifest));
        assert(devices[i]->device_manifest != NULL);
        memcpy(devices[i]->device_manifest, manifest, sizeof(manifest));
        devices[i]->device_count = device_count;
    }
    SoundockConsumerSnapshot topology[device_count];
    uint64_t topology_generation = 0u;
    assert(SoundockAppRingClientCopyTopology(
        devices, device_count, topology, &topology_generation));
    assert(topology_generation == 100u && topology[0].count == 2u);
    assert(!SoundockAppRingClientCopyTopology(NULL, 1u, topology, &topology_generation));
    assert(topology_generation == 0u && topology[0].generation == 0u);
    assert(!SoundockAppRingClientCopyTopology(devices, 2u, topology, &topology_generation));
    SoundockAppRingClient *duplicate[] = {devices[0], devices[0]};
    assert(!SoundockAppRingClientCopyTopology(duplicate, 2u, topology, &topology_generation));
    assert(topology_generation == 0u && topology[0].generation == 0u);
    SoundockConsumerSnapshot changed = {
        .revision = 2u, .generation = 101u, .count = 1u, .clients = {{100u, 10, 1u}}};
    InstallSnapshot(devices[2], changed);
    assert(!SoundockAppRingClientCopyTopology(
        devices, device_count, topology, &topology_generation));
    for(unsigned i = 0; i < device_count; ++i)
        assert(topology[i].generation == 0u);
    changed.generation = 100u;
    InstallSnapshot(devices[2], changed);
    assert(SoundockAppRingClientCopyTopology(
        devices, device_count, topology, &topology_generation));

    // Each destination gets its own inclusive tap. Microphone-only frames
    // reach both banks, while no graph output is admitted before activation.
    const AudioObjectID graphProcesses[] = {1010u, 1011u};
    const bool graphSelection[] = {false, true, true, false};
    SoundockInputCaptureGraph *inputGraph = SoundockInputCaptureGraphCreate(
        devices, 2u, 100u, graphProcesses, 2u, graphSelection, true);
    assert(inputGraph);
    const unsigned previousDescriptions = descriptions;
    assert(SoundockInputCaptureGraphStart(inputGraph));
    assert(descriptions == previousDescriptions + 2u);
    assert(!tap_exclusive && included_process_count == 1u &&
           included_processes[0] == graphProcesses[0]);
    const float graphMic[] = {0.25f, -0.25f, 0.25f, -0.25f};
    assert(SoundockInputCaptureGraphWriteMicrophone(inputGraph, graphMic, 2u) == 0u);
    SoundockInputCaptureGraphActivate(inputGraph);
    assert(SoundockInputCaptureGraphWriteMicrophone(inputGraph, graphMic, 2u) == 2u);
    for (unsigned i = 0u; i < 2u; ++i)
    {
        float actual[4];
        SoundockRouteCycleCache graphCache;
        SoundockRouteCycleCacheInit(&graphCache);
        assert(SoundockRouteReadCommonCycle(&devices[i]->routes, &graphCache, 100u, 1u,
                                             actual, 2u) == 2u);
        assert(actual[0] == 0.125f && actual[1] == -0.125f);
    }
    SoundockInputCaptureGraphDestroy(inputGraph);

    inputGraph = SoundockInputCaptureGraphCreate(
        devices, 1u, 100u, graphProcesses, 2u, graphSelection, false);
    assert(inputGraph && SoundockInputCaptureGraphStart(inputGraph));
    SoundockSystemTapWriteFrames(inputGraph->routes[0]->common.tap, graphMic, 2u, NULL, 0u);
    assert(SoundockRingFillFrames(SoundockRouteRing(devices[0]->routes.bank, 0u)) == 0u);
    SoundockInputCaptureGraphActivate(inputGraph);
    SoundockSystemTapWriteFrames(inputGraph->routes[0]->common.tap, graphMic, 2u, NULL, 0u);
    SoundockRouteCycleCache graphCache;
    SoundockRouteCycleCacheInit(&graphCache);
    float graphOutput[4];
    assert(SoundockRouteReadCommonCycle(&devices[0]->routes, &graphCache, 100u, 2u,
                                         graphOutput, 2u) == 2u);
    assert(graphOutput[0] == 0.125f && graphOutput[1] == -0.125f);
    SoundockInputCaptureGraphDestroy(inputGraph);

    const float a[samples] = {0.125f, -0.125f, 0.125f, -0.125f};
    const float b[samples] = {0.25f, -0.25f, 0.25f, -0.25f};
    const float c[samples] = {0.5f, -0.5f, 0.5f, -0.5f};
    const float unknown_stem[samples] = {0.75f, -0.75f, 0.75f, -0.75f};
    const float mic[samples] = {0.125f, 0.125f, 0.125f, 0.125f};
    const SoundockMixerSource stems[] = {
        {a, frame_count}, {b, frame_count}, {c, frame_count}, {unknown_stem, frame_count}
    };
    const float expected[device_count][2] = {
        {0.3125f, -0.1875f},
        {0.375f, -0.25f},
        {0.25f, -0.125f}
    };
    const SoundockMixerConfiguration config = {0.5f, 0.5f, true, true};
    bool include[device_count][4] = {
        {false, false, true, false},
        {true, false, true, false},
        {true, true, false, false}
    };
    SoundockCaptureMixDestination destinations[device_count];
    for(unsigned i = 0; i < device_count; ++i)
    {
        destinations[i] = (SoundockCaptureMixDestination){devices[i], include[i], NULL};
    }
    float scratch[samples];
    destinations[2].selected_sources = NULL;
    assert(SoundockCaptureMixDestinations(destinations, device_count, 100u, &config,
                                          stems, 4u, mic, frame_count, scratch, frame_count) == 0u);
    for(unsigned i = 0; i < device_count; ++i)
        assert(SoundockRingFillFrames(SoundockRouteRing(devices[i]->routes.bank, 0u)) == 0u);
    destinations[2].selected_sources = include[2];
    assert(SoundockCaptureMixDestinations(destinations, device_count, 99u, &config,
                                          stems, 4u, mic, frame_count, scratch, frame_count) == 0u);
    for(unsigned i = 0; i < device_count; ++i)
        assert(SoundockRingFillFrames(SoundockRouteRing(devices[i]->routes.bank, 0u)) == 0u);
    changed.generation = 101u;
    InstallSnapshot(devices[2], changed);
    assert(SoundockCaptureMixDestinations(destinations, device_count, 100u, &config,
                                          stems, 4u, mic, frame_count, scratch, frame_count) == 0u);
    for(unsigned i = 0; i < device_count; ++i)
        assert(SoundockRingFillFrames(SoundockRouteRing(devices[i]->routes.bank, 0u)) == 0u);
    changed.generation = 100u;
    InstallSnapshot(devices[2], changed);
    assert(SoundockCaptureMixDestinations(destinations, device_count, 100u, &config,
                                          stems, 4u, mic, frame_count, scratch, frame_count)
           == frame_count);
    for(unsigned i = 0; i < device_count; ++i)
    {
        float output[samples];
        assert(SoundockRouteReadCommonCycle(&devices[i]->routes, &caches[i], 100u, 5u,
                                            output, frame_count) == frame_count);
        for(unsigned frame = 0; frame < frame_count; ++frame)
        {
            assert(output[frame * 2u] == expected[i][0]);
            assert(output[frame * 2u + 1u] == expected[i][1]);
        }
        if(i == 0u)
        {
            float second[samples];
            assert(SoundockRouteReadCommonCycle(&devices[i]->routes, &caches[i], 101u, 5u,
                                                second, frame_count) == frame_count);
            assert(memcmp(output, second, sizeof(output)) == 0);
        }
    }

    // The driver consumes only ring zero. More than one ring capacity of
    // continuous writes must still report success for a shared device, rather
    // than fail because its other per-client ABI rings are never consumed.
    enum { long_frames = 512, long_samples = long_frames * 2 };
    float long_a[long_samples], long_b[long_samples], long_c[long_samples];
    float long_unknown[long_samples], long_mic[long_samples], long_scratch[long_samples];
    for(unsigned i = 0; i < long_samples; ++i)
    {
        const float sign = i % 2u ? -1.0f : 1.0f;
        long_a[i] = sign * 0.125f;
        long_b[i] = sign * 0.25f;
        long_c[i] = sign * 0.5f;
        long_unknown[i] = sign * 0.75f;
        long_mic[i] = 0.125f;
    }
    const SoundockMixerSource long_stems[] = {
        {long_a, long_frames}, {long_b, long_frames},
        {long_c, long_frames}, {long_unknown, long_frames}
    };
    for(uint64_t cycle = 6u; cycle < 42u; ++cycle)
    {
        assert(SoundockCaptureMixDestinations(
            destinations, device_count, 100u, &config, long_stems, 4u,
            long_mic, long_frames, long_scratch, long_frames) == long_frames);
        for(unsigned i = 0; i < device_count; ++i)
        {
            float block[long_samples];
            assert(SoundockRouteReadCommonCycle(
                &devices[i]->routes, &caches[i], 100u, cycle, block, long_frames)
                == long_frames);
            assert(block[0] == expected[i][0] && block[1] == expected[i][1]);
            if(i == 0u)
            {
                float second[long_samples];
                assert(SoundockRouteReadCommonCycle(
                    &devices[i]->routes, &caches[i], 101u, cycle, second, long_frames)
                    == long_frames);
                assert(memcmp(block, second, sizeof(block)) == 0);
            }
        }
    }
    assert(SoundockRingFillFrames(SoundockRouteRing(devices[0]->routes.bank, 1u)) == 0u);

    // Revoking one bank invalidates even its cached cycle, without affecting
    // a different device whose cycle counter and client ID are identical.
    atomic_store(&devices[0]->routes.bank->valid, 0u);
    assert(!SoundockAppRingClientCopyTopology(
        devices, device_count, topology, &topology_generation));
    float output[long_samples];
    for(unsigned i = 0; i < long_samples; ++i)
        output[i] = 1.0f;
    assert(SoundockRouteReadCommonCycle(&devices[0]->routes, &caches[0], 100u, 41u,
                                        output, long_frames) == 0u);
    for(unsigned i = 0; i < long_samples; ++i)
        assert(output[i] == 0.0f);
    float other[long_samples];
    assert(SoundockRouteReadCommonCycle(&devices[1]->routes, &caches[1], 100u, 41u,
                                        other, long_frames) == long_frames);
    assert(other[0] == expected[1][0] && other[1] == expected[1][1]);

    for(unsigned i = 0; i < device_count; ++i)
        SoundockAppRingClientDestroy(devices[i]);
}

int main(void)
{
    @autoreleasepool
    {
        TestIndependentDeviceBanks();
        SoundockTapRing *tap_ring = SoundockTapRingCreate(SOUNDOCK_ROUTE_FRAMES);
        SoundockSystemTap *tap = SoundockSystemTapCreate(tap_ring, 4096u);
        assert(tap_ring != NULL && tap != NULL);
        const AudioObjectID excluded[] = {1010u, 1011u};
        assert(SoundockSystemTapStart(
            tap, excluded, 2u, SoundockSystemTapExcludeProcesses));
        assert(tap_exclusive && included_process_count == 2u);
        assert(included_processes[0] == excluded[0] && included_processes[1] == excluded[1]);
        assert(SoundockSystemTapStart(tap, NULL, 0u, SoundockSystemTapExcludeProcesses));
        assert(tap_exclusive && included_process_count == 0u);
        unsigned before_invalid = descriptions;
        assert(!SoundockSystemTapStart(tap, NULL, 1u, SoundockSystemTapExcludeProcesses));
        assert(tap->tap_id == kAudioObjectUnknown && tap->io_proc_id == NULL);
        assert(!SoundockSystemTapStart(tap, NULL, 0u, SoundockSystemTapIncludeProcesses));
        assert(!SoundockSystemTapStart(tap, excluded, 2u, (SoundockSystemTapSelection)99));
        const AudioObjectID invalid[] = {1010u, kAudioObjectUnknown};
        assert(!SoundockSystemTapStart(tap, invalid, 2u, SoundockSystemTapExcludeProcesses));
        assert(descriptions == before_invalid);
        SoundockSystemTapDestroy(tap);
        SoundockTapRingDestroy(tap_ring);

        puts("Per-input tap selection, microphone fan-out and shared cycle passed");
    }
}
