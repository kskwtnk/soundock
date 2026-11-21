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
static AudioObjectID tap_processes[8];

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
    assert(descriptions < 8u);
    tap_processes[descriptions] = included_processes[0];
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

// Only the app writer boundary is substituted. The production graph, tap
// description, activation gates and mixer remain under test; XPC/bank/cycle
// semantics belong to ControlMultiLocalTests and RoutesTests.
struct SoundockAppRingClient
{
    unsigned writes;
    float last[4];
};

bool SoundockAppRingClientHasGeneration(SoundockAppRingClient *client, uint64_t generation)
{
    return client && generation == 100u;
}

bool SoundockAppRingClientCopyConsumers(SoundockAppRingClient *client, SoundockConsumerSnapshot *out)
{
    *out = (SoundockConsumerSnapshot){.generation = 100u, .count = 1u};
    return client != NULL;
}

uint32_t SoundockAppRingClientWriteCommon(SoundockAppRingClient *client, uint64_t generation,
    const float *samples, uint32_t frames)
{
    assert(client && generation == 100u && frames == 2u);
    ++client->writes;
    memcpy(client->last, samples, sizeof(client->last));
    return frames;
}

static void TestCaptureWiring(void)
{
    SoundockAppRingClient first = {0}, second = {0};
    SoundockAppRingClient *clients[] = {&first, &second};
    const AudioObjectID processes[] = {1010u, 1011u};
    const bool selection[] = {false, true, true, false};
    const float microphone[] = {0.25f, -0.25f, 0.25f, -0.25f};
    SoundockInputCaptureGraph *graph = SoundockInputCaptureGraphCreate(
        clients, 2u, 100u, processes, 2u, selection, true);
    assert(graph && SoundockInputCaptureGraphStart(graph));
    assert(descriptions == 2u && !tap_exclusive);
    assert(tap_processes[0] == processes[1] && tap_processes[1] == processes[0]);
    assert(SoundockInputCaptureGraphWriteMicrophone(graph, microphone, 2u) == 0u);
    assert(first.writes == 0u && second.writes == 0u);
    SoundockInputCaptureGraphActivate(graph);
    assert(SoundockInputCaptureGraphWriteMicrophone(graph, microphone, 2u) == 2u);
    assert(first.writes == 1u && second.writes == 1u);
    assert(first.last[0] == 0.125f && second.last[1] == -0.125f);
    const float system[] = {0.5f, -0.5f, 0.5f, -0.5f};
    assert(SoundockTapRingWriteFrames(graph->routes[0].ring, system, 2u) == 2u);
    assert(SoundockInputCaptureGraphWriteMicrophone(graph, microphone, 2u) == 2u);
    assert(first.writes == 2u && second.writes == 2u);
    assert(first.last[0] == 0.375f && first.last[1] == -0.375f);
    assert(second.last[0] == 0.125f && second.last[1] == -0.125f);
    SoundockInputCaptureGraphDestroy(graph);

    graph = SoundockInputCaptureGraphCreate(clients, 1u, 100u, processes, 2u, selection, false);
    assert(graph && SoundockInputCaptureGraphStart(graph));
    SoundockSystemTapWriteFrames(graph->routes[0].tap, microphone, 2u);
    assert(first.writes == 2u);
    SoundockInputCaptureGraphActivate(graph);
    SoundockSystemTapWriteFrames(graph->routes[0].tap, microphone, 2u);
    assert(first.writes == 3u && first.last[0] == 0.125f);
    SoundockInputCaptureGraphDestroy(graph);

    SoundockAppRingClient *partial[] = {&first, NULL};
    assert(!SoundockInputCaptureGraphCreate(partial, 2u, 100u, processes, 2u, selection, true));
    graph = SoundockInputCaptureGraphCreate(clients, 1u, 100u, NULL, 0u, NULL, true);
    assert(graph && SoundockInputCaptureGraphStart(graph) && !graph->routes[0].tap);
    SoundockInputCaptureGraphActivate(graph);
    assert(SoundockInputCaptureGraphWriteMicrophone(graph, microphone, 2u) == 2u);
    assert(first.writes == 4u && first.last[0] == 0.125f);
    SoundockInputCaptureGraphDestroy(graph);
}

int main(void)
{
    @autoreleasepool
    {
        TestCaptureWiring();
        SoundockTapRing *ring = SoundockTapRingCreate(SOUNDOCK_ROUTE_FRAMES);
        SoundockSystemTap *tap = SoundockSystemTapCreate(ring, 4096u);
        const AudioObjectID included[] = {1010u, 1011u};
        assert(tap && SoundockSystemTapStart(tap, included, 2u));
        assert(!tap_exclusive && included_process_count == 2u);
        assert(included_processes[0] == included[0] && included_processes[1] == included[1]);
        const unsigned before = descriptions;
        assert(!SoundockSystemTapStart(tap, NULL, 1u));
        assert(tap->tap_id == kAudioObjectUnknown && tap->io_proc_id == NULL);
        assert(!SoundockSystemTapStart(tap, NULL, 0u));
        const AudioObjectID invalid[] = {1010u, kAudioObjectUnknown};
        assert(!SoundockSystemTapStart(tap, invalid, 2u) && descriptions == before);
        SoundockSystemTapDestroy(tap);
        SoundockTapRingDestroy(ring);
        puts("Tap selection, activation and mix writer wiring passed");
    }
}
