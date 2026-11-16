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
    memcpy(gAppDevices, manifest, sizeof(manifest));
    gAppDeviceCount = device_count;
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
    assert(SoundockInputCaptureGraphGetDestinationCount(inputGraph) == 2u);
    assert(SoundockInputCaptureGraphGetDestinationCount(NULL) == 0u);
    SoundockCaptureDiagnosticsSnapshot diagnostics;
    uint64_t diagnosticKey = 0u;
    for (uint32_t i = 0u; i < 2u; ++i)
    {
        // A snapshot is populated even before tap/mix statistics are ready.
        (void)SoundockInputCaptureGraphGetDestinationDiagnostics(
            inputGraph, i, &diagnosticKey, &diagnostics);
        assert(diagnosticKey == i + 1u);
        assert(diagnostics.consumers.generation == 100u);
        assert(diagnostics.process_count == 1u);
        assert(diagnostics.process_object_ids[0] == graphProcesses[1u - i]);
    }
    assert(!SoundockInputCaptureGraphGetDestinationDiagnostics(
        inputGraph, 2u, &diagnosticKey, &diagnostics));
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
    SoundockSystemTapWriteFrames(inputGraph->routes[0]->common.tap, graphMic, 2u);
    assert(SoundockRingFillFrames(SoundockRouteRing(devices[0]->routes.bank, 0u)) == 0u);
    SoundockInputCaptureGraphActivate(inputGraph);
    SoundockSystemTapWriteFrames(inputGraph->routes[0]->common.tap, graphMic, 2u);
    SoundockRouteCycleCache graphCache;
    SoundockRouteCycleCacheInit(&graphCache);
    float graphOutput[4];
    assert(SoundockRouteReadCommonCycle(&devices[0]->routes, &graphCache, 100u, 2u,
                                         graphOutput, 2u) == 2u);
    assert(graphOutput[0] == 0.125f && graphOutput[1] == -0.125f);
    SoundockInputCaptureGraphDestroy(inputGraph);

    const float sample[samples] = {0.25f, -0.125f, 0.25f, -0.125f};
    assert(SoundockAppRingClientWriteCommon(devices[2], 99u, sample, frame_count) == 0u);
    changed.generation = 101u;
    InstallSnapshot(devices[2], changed);
    assert(SoundockAppRingClientWriteCommon(devices[2], 100u, sample, frame_count) == 0u);
    changed.generation = 100u;
    InstallSnapshot(devices[2], changed);

    // The driver consumes only ring zero. More than one ring capacity of
    // continuous writes must still report success for a shared device, rather
    // than fail because its other per-client ABI rings are never consumed.
    enum { long_frames = 512, long_samples = long_frames * 2 };
    for(uint64_t cycle = 6u; cycle < 42u; ++cycle)
    {
        float input[long_samples] = {0};
        float block[long_samples];
        assert(SoundockAppRingClientWriteCommon(devices[0], 100u, input, long_frames)
               == long_frames);
        assert(SoundockRouteReadCommonCycle(
            &devices[0]->routes, &caches[0], 100u, cycle, block, long_frames)
            == long_frames);
    }
    assert(SoundockRingFillFrames(SoundockRouteRing(devices[0]->routes.bank, 1u)) == 0u);
    atomic_store(&devices[0]->routes.bank->valid, 0u);
    assert(!SoundockAppRingClientCopyTopology(
        devices, device_count, topology, &topology_generation));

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
        const AudioObjectID included[] = {1010u, 1011u};
        assert(SoundockSystemTapStart(tap, included, 2u));
        assert(!tap_exclusive && included_process_count == 2u);
        assert(included_processes[0] == included[0] && included_processes[1] == included[1]);
        unsigned before_invalid = descriptions;
        assert(!SoundockSystemTapStart(tap, NULL, 1u));
        assert(tap->tap_id == kAudioObjectUnknown && tap->io_proc_id == NULL);
        assert(!SoundockSystemTapStart(tap, NULL, 0u));
        const AudioObjectID invalid[] = {1010u, kAudioObjectUnknown};
        assert(!SoundockSystemTapStart(tap, invalid, 2u));
        assert(descriptions == before_invalid);
        SoundockSystemTapDestroy(tap);
        SoundockTapRingDestroy(tap_ring);

        puts("Per-input tap selection, microphone fan-out and shared cycle passed");
    }
}
