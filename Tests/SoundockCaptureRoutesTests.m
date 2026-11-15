#define OS_OBJECT_USE_OBJC 0
// Execute the production tap description and callbacks with simulated HAL APIs.
// No real capture, permissions, devices, or coreaudiod changes are performed.
#import "../Sources/App/SoundockSystemTap.h"
#import "../Sources/AudioCore/SoundockRoutingPlan.h"
#import <CoreAudio/AudioHardwareTapping.h>
#import <CoreAudio/CATapDescription.h>
#import <Foundation/Foundation.h>

#include <assert.h>
#include <string.h>

static unsigned descriptions;
static AudioObjectID included_processes[64];
static unsigned included_process_count;
static bool tap_exclusive;
static bool fail_resolution;

static OSStatus FakeProperty(
    AudioObjectID object,
    const AudioObjectPropertyAddress *address,
    UInt32 qualifier_size,
    const void *qualifier,
    UInt32 *size,
    void *output)
{
    (void)size;
    if(address->mSelector == kAudioHardwarePropertyTranslatePIDToProcessObject)
    {
        assert(qualifier_size == sizeof(pid_t));
        *(AudioObjectID *)output = fail_resolution
            ? kAudioObjectUnknown
            : (AudioObjectID)*(const pid_t *)qualifier + 1000u;
        return noErr;
    }
    if(address->mSelector == kAudioProcessPropertyPID)
    {
        *(pid_t *)output = (pid_t)object - 1000;
        return noErr;
    }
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

static void SimulateCommonSystem(SoundockCaptureRoutes *routes)
{
    float source[8] = { 0 };
    source[0] = 0.2f;
    source[1] = 0.2f;
    AudioBufferList data = {
        .mNumberBuffers = 1u,
        .mBuffers = {{
            .mNumberChannels = 2u,
            .mDataByteSize = sizeof(source),
            .mData = source
        }}
    };
    assert(SoundockSystemTapIOProc(
        0u, NULL, &data, NULL, NULL, NULL, routes->common.tap) == noErr);
}

static void AssertIncludedProcesses(const AudioObjectID *expected, unsigned count)
{
    assert(!tap_exclusive);
    assert(included_process_count == count);
    for(unsigned i = 0u; i < count; ++i)
    {
        unsigned matches = 0u;
        for(unsigned j = 0u; j < included_process_count; ++j)
            matches += included_processes[j] == expected[i];
        assert(matches == 1u);
    }
}

static void AssertCommonMix(
    SoundockAppRingClient *client,
    const uint32_t *client_ids,
    unsigned client_count,
    bool microphone)
{
    SoundockRouteCycleCache cache;
    SoundockRouteCycleCacheInit(&cache);
    for(unsigned index = 0u; index < client_count; ++index)
    {
        float output[8] = { 0 };
        assert(SoundockRouteReadCommonCycle(
            &client->routes, &cache, client_ids[index], 1u, output, 4u) == 4u);
        assert(output[0] == 0.1f);
        assert(output[2] == 0.0f);
        assert(output[4] == 0.0f);
        assert(output[6] == (microphone ? 0.1f : 0.0f));
    }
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

    const float a[samples] = {0.125f, -0.125f, 0.125f, -0.125f};
    const float b[samples] = {0.25f, -0.25f, 0.25f, -0.25f};
    const float c[samples] = {0.5f, -0.5f, 0.5f, -0.5f};
    const float unknown_stem[samples] = {0.75f, -0.75f, 0.75f, -0.75f};
    const float mic[samples] = {0.125f, 0.125f, 0.125f, 0.125f};
    const uint64_t owners[] = {10u, 11u, 12u};
    const SoundockRoutingConsumer consumers[] = {
        {1u, 10u}, {1u, 11u}, {2u, 11u}, {3u, 12u}
    };
    const SoundockRoutingSource routing_sources[] = {
        {&owners[0], 1u, true}, {&owners[1], 1u, true}, {&owners[2], 1u, true},
        {NULL, 0u, false}
    };
    const SoundockMixerSource stems[] = {
        {a, frame_count}, {b, frame_count}, {c, frame_count}, {unknown_stem, frame_count}
    };
    const float expected[device_count][2] = {
        {0.3125f, -0.1875f},
        {0.375f, -0.25f},
        {0.25f, -0.125f}
    };
    const SoundockMixerConfiguration config = {0.5f, 0.5f, true, true};
    bool include[device_count][4];
    SoundockCaptureMixDestination destinations[device_count];
    for(unsigned i = 0; i < device_count; ++i)
    {
        size_t unknown;
        assert(SoundockRoutingSelect(i + 1u, SoundockRoutingActiveConsumers,
            consumers, 4u, routing_sources, 4u, include[i], &unknown));
        assert(unknown == 1u && !include[i][3]);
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

static void TestRoutingSelection(void)
{
    const SoundockRoutingConsumer clients[] = {
        {1u, 10u}, {1u, 11u}, {2u, 12u}, {3u, 10u}
    };
    const uint64_t a[] = {10u};
    const uint64_t b[] = {11u};
    const uint64_t c[] = {12u};
    const uint64_t ambiguous[] = {11u, 12u};
    const uint64_t unrelated[] = {99u};
    const SoundockRoutingSource sources[] = {
        {a, 1u, true}, {b, 1u, true}, {c, 1u, true},
        {ambiguous, 2u, true}, {unrelated, 1u, true},
        {NULL, 0u, true}, {c, 1u, false}, {NULL, 0u, false}
    };
    bool selected[8];
    size_t unknown = 0u;
    assert(SoundockRoutingSelect(1u, SoundockRoutingAllSystem, clients, 4u,
                                 sources, 8u, selected, &unknown));
    const bool global_expected[] = {false, false, true, false, true, true, false, false};
    assert(memcmp(selected, global_expected, sizeof(selected)) == 0);
    assert(unknown == 2u);
    assert(SoundockRoutingSelect(1u, SoundockRoutingActiveConsumers, clients, 4u,
                                 sources, 8u, selected, &unknown));
    const bool active_expected[] = {false, false, true, false, false, false, false, false};
    assert(memcmp(selected, active_expected, sizeof(selected)) == 0);
    assert(unknown == 2u);
    // An owner consuming two devices is excluded from both.
    assert(SoundockRoutingSelect(3u, SoundockRoutingActiveConsumers, clients, 4u,
                                 sources, 8u, selected, &unknown));
    assert(!selected[0] && selected[1] && selected[2] && selected[3]);
    // Idle destinations cannot produce audio even in global mode.
    assert(SoundockRoutingSelect(4u, SoundockRoutingAllSystem, clients, 4u,
                                 sources, 8u, selected, &unknown));
    for(unsigned i = 0; i < 8u; ++i)
        assert(!selected[i]);
    assert(unknown == 0u);
    // Malformed source or consumer lists clear the whole selection.
    const SoundockRoutingSource invalid[] = {{NULL, 1u, true}};
    selected[0] = true;
    assert(!SoundockRoutingSelect(1u, SoundockRoutingAllSystem, clients, 4u,
                                  invalid, 1u, selected, &unknown));
    assert(!selected[0] && unknown == 0u);
    selected[0] = true;
    assert(!SoundockRoutingSelect(1u, SoundockRoutingAllSystem, NULL, 1u,
                                  sources, 1u, selected, &unknown));
    assert(!selected[0]);
}

static uint32_t IgnoreFrames(void *context, const float *source, uint32_t frames)
{
    (void)context;
    (void)source;
    return frames;
}

static void TestTimedTapCallback(void)
{
    SoundockTapRing *legacy = SoundockTapRingCreate(SOUNDOCK_ROUTE_FRAMES);
    SoundockTimedTapRing *timed = SoundockTimedTapRingCreate(8u, 2u, 100.0);
    SoundockSystemTap *tap = SoundockSystemTapCreate(legacy, 2u);
    assert(legacy && timed && tap);
    SoundockSystemTapSetSystemOnlyWriter(tap, IgnoreFrames, NULL, NULL);
    assert(!SoundockSystemTapSetTimedRing(tap, timed));
    SoundockSystemTapSetSystemOnlyWriter(tap, NULL, NULL, NULL);
    assert(SoundockSystemTapSetTimedRing(tap, timed));
    const AudioObjectID process = 1010u;
    assert(SoundockSystemTapStart(tap, &process, 1u, SoundockSystemTapIncludeProcesses));
    assert(!SoundockSystemTapSetTimedRing(tap, NULL));

    float interleaved[] = {1, -1, 2, -2, 3, -3, 4, -4};
    AudioBufferList data = {
        .mNumberBuffers = 1u,
        .mBuffers = {{.mNumberChannels = 2u, .mDataByteSize = sizeof(interleaved),
                      .mData = interleaved}}
    };
    AudioTimeStamp timestamp = {.mHostTime = 1000u, .mFlags = kAudioTimeStampHostTimeValid};
    assert(SoundockSystemTapIOProc(0u, NULL, &data, &timestamp, NULL, NULL, tap) == noErr);
    float output[8] = {0};
    assert(SoundockTimedTapRingReadWindow(timed, 1000u, output, 4u) == 4u);
    assert(memcmp(output, interleaved, sizeof(output)) == 0);
    assert(SoundockSystemTapIOProc(0u, NULL, &data, NULL, NULL, NULL, tap) == noErr);
    assert(atomic_load(&timed->missing_timestamp_frames) == 4u);

    float left[] = {5, 6, 7, 8}, right[] = {-5, -6, -7, -8};
    struct { UInt32 count; AudioBuffer buffers[2]; } planar = {
        .count = 2u,
        .buffers = {
            {.mNumberChannels = 1u, .mDataByteSize = sizeof(left), .mData = left},
            {.mNumberChannels = 1u, .mDataByteSize = sizeof(right), .mData = right}
        }
    };
    tap->source_interleaved = false;
    timestamp.mHostTime = 1400u;
    assert(SoundockSystemTapIOProc(
        0u, NULL, (const AudioBufferList *)&planar, &timestamp, NULL, NULL, tap) == noErr);
    assert(SoundockTimedTapRingReadWindow(timed, 1400u, output, 4u) == 4u);
    for(unsigned frame = 0u; frame < 4u; ++frame)
        assert(output[frame * 2u] == left[frame] && output[frame * 2u + 1u] == right[frame]);

    SoundockSystemTapStop(tap);
    assert(SoundockTimedTapRingReadWindow(timed, 1000u, output, 4u) == 0u);
    SoundockSystemTapDestroy(tap);
    SoundockTimedTapRingDestroy(timed);
    SoundockTapRingDestroy(legacy);
}

static void TestTimedMultiDestinationMix(void)
{
    SoundockAppRingClient *clients[] = {
        SoundockAppRingClientCreateForDevice(1u), SoundockAppRingClientCreateForDevice(2u)};
    assert(clients[0] && clients[1]);
    for(unsigned i = 0u; i < 2u; ++i)
    {
        SoundockConsumerSnapshot snapshot = {
            .revision = 1u, .generation = 50u, .count = i == 0u ? 2u : 1u,
            .clients = {{100u, 10, 1u}, {101u, 11, 2u}}
        };
        InstallSnapshot(clients[i], snapshot);
    }
    SoundockTimedTapRing *rings[] = {
        SoundockTimedTapRingCreate(8u, 4u, 100.0),
        SoundockTimedTapRingCreate(8u, 4u, 100.0),
        SoundockTimedTapRingCreate(8u, 4u, 100.0)
    };
    assert(rings[0] && rings[1] && rings[2]);
    const float a[8] = {.125f, -.125f, .125f, -.125f, .125f, -.125f, .125f, -.125f};
    const float b[8] = {.25f, -.25f, .25f, -.25f, .25f, -.25f, .25f, -.25f};
    const float unknown[8] = {.75f, -.75f, .75f, -.75f, .75f, -.75f, .75f, -.75f};
    const float mic[8] = {.125f, .125f, .125f, .125f, .125f, .125f, .125f, .125f};
    assert(SoundockTimedTapRingWrite(rings[0], a, 4u, 1000u) == 4u);
    assert(SoundockTimedTapRingWrite(rings[1], b, 4u, 1100u) == 4u);
    assert(SoundockTimedTapRingWrite(rings[2], unknown, 4u, 1000u) == 4u);
    float blocks[3][8], scratch[8];
    SoundockTimedCaptureSource sources[] = {
        {rings[0], blocks[0], 4u}, {rings[1], blocks[1], 4u}, {rings[2], blocks[2], 4u}};
    SoundockMixerSource views[3];
    const bool firstMask[] = {false, true, false};
    const bool secondMask[] = {true, false, false};
    const SoundockCaptureMixDestination destinations[] = {
        {clients[0], firstMask, NULL}, {clients[1], secondMask, NULL}};
    const SoundockMixerConfiguration config = {.5f, .5f, true, true};
    assert(SoundockCaptureMixTimedWindow(
        destinations, 2u, 50u, &config, sources, views, 3u, 1000u,
        mic, 4u, scratch, 4u) == 4u);
    SoundockRouteCycleCache caches[2];
    SoundockRouteCycleCacheInit(&caches[0]);
    SoundockRouteCycleCacheInit(&caches[1]);
    float first[8], second[8], duplicate[8];
    assert(SoundockRouteReadCommonCycle(&clients[0]->routes, &caches[0], 100u, 1u, first, 4u) == 4u);
    assert(SoundockRouteReadCommonCycle(&clients[0]->routes, &caches[0], 101u, 1u, duplicate, 4u) == 4u);
    assert(memcmp(first, duplicate, sizeof(first)) == 0);
    assert(SoundockRouteReadCommonCycle(&clients[1]->routes, &caches[1], 100u, 1u, second, 4u) == 4u);
    assert(first[0] == .0625f && first[1] == .0625f);
    for(unsigned frame = 1u; frame < 4u; ++frame)
        assert(first[frame * 2u] == .1875f && first[frame * 2u + 1u] == -.0625f);
    for(unsigned frame = 0u; frame < 4u; ++frame)
        assert(second[frame * 2u] == .125f && second[frame * 2u + 1u] == 0.0f);

    // Invalid or repeated windows and stale generations consume nothing.
    assert(SoundockTimedTapRingWrite(rings[0], a, 4u, 1400u) == 4u);
    assert(SoundockTimedTapRingWrite(rings[1], b, 4u, 1500u) == 4u);
    const uint64_t before = atomic_load(&rings[0]->read_index);
    assert(SoundockCaptureMixTimedWindow(
        destinations, 2u, 50u, &config, sources, views, 3u, 1000u,
        mic, 4u, scratch, 4u) == 0u);
    assert(SoundockCaptureMixTimedWindow(
        destinations, 2u, 49u, &config, sources, views, 3u, 1400u,
        mic, 4u, scratch, 4u) == 0u);
    assert(atomic_load(&rings[0]->read_index) == before);
    assert(SoundockCaptureMixTimedWindow(
        destinations, 2u, 50u, &config, sources, views, 3u, 1400u,
        mic, 4u, scratch, 4u) == 4u);
    assert(SoundockRouteReadCommonCycle(&clients[0]->routes, &caches[0], 100u, 2u, first, 4u) == 4u);
    assert(SoundockRouteReadCommonCycle(&clients[1]->routes, &caches[1], 100u, 2u, second, 4u) == 4u);
    for(unsigned frame = 0u; frame < 4u; ++frame)
    {
        assert(first[frame * 2u] == .1875f && first[frame * 2u + 1u] == -.0625f);
        assert(second[frame * 2u] == .125f && second[frame * 2u + 1u] == 0.0f);
    }
    for(unsigned i = 0u; i < 3u; ++i)
        SoundockTimedTapRingDestroy(rings[i]);
    for(unsigned i = 0u; i < 2u; ++i)
        SoundockAppRingClientDestroy(clients[i]);
}

static void TestTimedCaptureGraph(void)
{
    SoundockAppRingClient *clients[] = {
        SoundockAppRingClientCreateForDevice(1u), SoundockAppRingClientCreateForDevice(2u)};
    assert(clients[0] && clients[1]);
    for(unsigned i = 0u; i < 2u; ++i)
    {
        SoundockConsumerSnapshot snapshot = {
            .revision = 1u, .generation = 60u, .count = 1u,
            .clients = {{100u, (int32_t)(10u + i), 1u}}};
        InstallSnapshot(clients[i], snapshot);
    }
    const AudioObjectID processes[] = {1010u, 1011u};
    const bool selection[] = {false, true, true, false};
    const unsigned before = descriptions;
    SoundockAppRingClient *duplicateClients[] = {clients[0], clients[0]};
    assert(!SoundockTimedCaptureGraphCreate(
        duplicateClients, 2u, 60u, processes, 2u, selection, true, 4u, 100.0));
    const AudioObjectID duplicateProcesses[] = {1010u, 1010u};
    assert(!SoundockTimedCaptureGraphCreate(
        clients, 2u, 60u, duplicateProcesses, 2u, selection, true, 4u, 100.0));
    assert(descriptions == before);
    SoundockTimedCaptureGraph *graph = SoundockTimedCaptureGraphCreate(
        clients, 2u, 60u, processes, 2u, selection, true, 4u, 100.0);
    assert(graph && descriptions == before);
    assert(SoundockTimedCaptureGraphStartTaps(graph));
    assert(descriptions == before + 2u);
    const float a[] = {.125f, -.125f, .125f, -.125f, .125f, -.125f, .125f, -.125f};
    const float b[] = {.25f, -.25f, .25f, -.25f, .25f, -.25f, .25f, -.25f};
    const float mic[] = {.125f, .125f, .125f, .125f, .125f, .125f, .125f, .125f};
    AudioBufferList input = {
        .mNumberBuffers = 1u,
        .mBuffers = {{.mNumberChannels = 2u, .mDataByteSize = sizeof(a), .mData = (void *)a}}
    };
    AudioTimeStamp timestamp = {.mHostTime = 1000u, .mFlags = kAudioTimeStampHostTimeValid};
    assert(SoundockSystemTapIOProc(0u, NULL, &input, &timestamp, NULL, NULL, graph->taps[0]) == noErr);
    input.mBuffers[0].mData = (void *)b;
    timestamp.mHostTime = 1100u;
    assert(SoundockSystemTapIOProc(0u, NULL, &input, &timestamp, NULL, NULL, graph->taps[1]) == noErr);
    assert(SoundockTimedCaptureGraphWriteMicrophone(graph, mic, 4u) == 4u);
    assert(SoundockTimedCaptureGraphRender(graph, 1000u) == 4u);
    SoundockRouteCycleCache caches[2];
    SoundockRouteCycleCacheInit(&caches[0]);
    SoundockRouteCycleCacheInit(&caches[1]);
    float first[8], second[8];
    assert(SoundockRouteReadCommonCycle(&clients[0]->routes, &caches[0], 100u, 1u, first, 4u) == 4u);
    assert(SoundockRouteReadCommonCycle(&clients[1]->routes, &caches[1], 100u, 1u, second, 4u) == 4u);
    assert(first[0] == .0625f && first[1] == .0625f);
    for(unsigned frame = 1u; frame < 4u; ++frame)
        assert(first[frame * 2u] == .1875f && first[frame * 2u + 1u] == -.0625f);
    for(unsigned frame = 0u; frame < 4u; ++frame)
        assert(second[frame * 2u] == .125f && second[frame * 2u + 1u] == 0.0f);
    assert(SoundockTimedCaptureGraphGetWarnings(graph) == 0u);
    assert(SoundockSystemTapIOProc(0u, NULL, &input, NULL, NULL, NULL, graph->taps[0]) == noErr);
    assert((SoundockTimedCaptureGraphGetWarnings(graph) &
            SOUNDOCK_TIMED_GRAPH_WARNING_TIMESTAMP) != 0u);
    assert(SoundockTimedCaptureGraphWriteMicrophone(graph, mic, 4u) == 4u);
    assert(SoundockTimedCaptureGraphRender(graph, 1000u) == 0u); // repeated window
    assert(SoundockTapRingGetStats(graph->microphone_ring).fill_frames == 4u);
    atomic_store(&clients[0]->routes.bank->valid, 0u);
    assert(SoundockTimedCaptureGraphRender(graph, 1400u) == 0u);
    assert(SoundockTapRingGetStats(graph->microphone_ring).fill_frames == 4u);
    SoundockTimedCaptureGraphDestroy(graph);
    for(unsigned i = 0u; i < 2u; ++i)
        SoundockAppRingClientDestroy(clients[i]);
}

int main(void)
{
    @autoreleasepool
    {
        TestRoutingSelection();
        TestIndependentDeviceBanks();
        TestTimedTapCallback();
        TestTimedMultiDestinationMix();
        TestTimedCaptureGraph();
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

        SoundockAppRingClient *client = SoundockAppRingClientCreate();
        assert(client != NULL);
        SoundockConsumerSnapshot multiple = {
            .revision = 1u,
            .generation = 10u,
            .count = 4u,
            .clients = {
                { 100u, 10, 1u },
                { 101u, 11, 2u },
                { 102u, 10, 3u },
                { 103u, 12, 4u }
            }
        };
        InstallSnapshot(client, multiple);
        const uint32_t client_ids[] = { 100u, 101u, 102u, 103u };
        SoundockCaptureRoutes *routes = SoundockCaptureRoutesCreate(client);
        assert(routes != NULL);

        for(unsigned microphone = 0u; microphone < 2u; ++microphone)
        {
            const unsigned before = descriptions;
            assert(SoundockCaptureRoutesConfigure(routes, microphone != 0u, false));
            assert(descriptions == before + 1u);
            AssertIncludedProcesses((AudioObjectID[]){1010u, 1011u, 1012u}, 3u);
            SimulateCommonSystem(routes);
            if(microphone != 0u)
            {
                float mic[8] = { 0, 0, 0, 0, 0, 0, 0.2f, 0.2f };
                assert(SoundockCaptureRoutesWriteMicrophone(routes, mic, 4u) == 4u);
            }
            AssertCommonMix(client, client_ids, 4u, microphone != 0u);
        }

        fail_resolution = true;
        const unsigned before_failed_resolution = descriptions;
        assert(SoundockCaptureRoutesChanged(routes));
        assert(!SoundockCaptureRoutesConfigure(routes, true, false));
        assert(descriptions == before_failed_resolution);
        float mic[8] = { 0.5f };
        float output[8] = { 0 };
        assert(SoundockCaptureRoutesWriteMicrophone(routes, mic, 4u) == 0u);
        assert(SoundockRouteRead(&client->routes, 100u, output, 4u) == 0u);
        fail_resolution = false;

        SoundockConsumerSnapshot single = {
            .revision = 2u,
            .generation = 11u,
            .count = 1u,
            .clients = {{ 200u, 10, 4u }}
        };
        InstallSnapshot(client, single);
        const unsigned before_single = descriptions;
        assert(SoundockCaptureRoutesConfigure(routes, false, false));
        assert(descriptions == before_single + 1u);
        AssertIncludedProcesses((AudioObjectID[]){1010u}, 1u);
        SimulateCommonSystem(routes);
        const uint32_t single_client_id[] = { 200u };
        AssertCommonMix(client, single_client_id, 1u, false);
        SoundockCaptureRoutesDestroy(routes);
        SoundockAppRingClientDestroy(client);
        puts("Production inclusive CATapDescription, N-process common mix, mic fan-out, "
             "single-process self mix and unresolved-process silence passed");
    }
}
