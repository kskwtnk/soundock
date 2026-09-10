#define OS_OBJECT_USE_OBJC 0
// Execute the production tap description and callbacks with simulated HAL APIs.
// No real capture, permissions, devices, or coreaudiod changes are performed.
#import "../SoundockApp/SoundockSystemTap.h"
#import <CoreAudio/AudioHardwareTapping.h>
#import <CoreAudio/CATapDescription.h>
#import <Foundation/Foundation.h>

#include <assert.h>
#include <string.h>

static unsigned descriptions;
static AudioObjectID included_processes[64];
static unsigned included_process_count;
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
    assert(description.processes.count > 0u);
    assert(description.processes.count <= 64u);
    assert(description.isPrivate);
    assert(!description.isExclusive);
    assert(description.isMixdown);
    assert(!description.isMono);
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
#include "../SoundockApp/SoundockSystemTap.m"
#undef AudioObjectGetPropertyData
#include "../Shared/SoundockAppRingClient.c"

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
    atomic_store(&client->routes.gate, 0u);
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

static void AssertCommonMix(
    SoundockAppRingClient *client,
    const uint32_t *client_ids,
    unsigned client_count,
    bool microphone)
{
    for(unsigned index = 0u; index < client_count; ++index)
    {
        float output[8] = { 0 };
        assert(SoundockRouteRead(
            &client->routes, client_ids[index], output, 4u) == 4u);
        assert(output[0] == 0.1f);
        assert(output[2] == 0.0f);
        assert(output[4] == 0.0f);
        assert(output[6] == (microphone ? 0.1f : 0.0f));
    }
}

int main(void)
{
    @autoreleasepool
    {
        SoundockAppRingClient *client = SoundockAppRingClientCreate();
        assert(client != NULL);
        SoundockConsumerSnapshot pair = {
            .revision = 1u,
            .generation = 10u,
            .count = 3u,
            .clients = {
                { 100u, 10, 1u },
                { 101u, 11, 2u },
                { 102u, 10, 3u }
            }
        };
        InstallSnapshot(client, pair);
        const uint32_t pair_client_ids[] = { 100u, 101u, 102u };
        SoundockCaptureRoutes *routes = SoundockCaptureRoutesCreate(client);
        assert(routes != NULL);

        for(unsigned microphone = 0u; microphone < 2u; ++microphone)
        {
            const unsigned before = descriptions;
            assert(SoundockCaptureRoutesConfigure(routes, microphone != 0u));
            assert(routes->count == 2u);
            assert(descriptions == before + 1u);
            assert(included_process_count == 2u);
            assert(included_processes[0] == 1010u);
            assert(included_processes[1] == 1011u);
            SimulateCommonSystem(routes);
            if(microphone != 0u)
            {
                float mic[8] = { 0, 0, 0, 0, 0, 0, 0.2f, 0.2f };
                assert(SoundockCaptureRoutesWriteMicrophone(routes, mic, 4u) == 4u);
            }
            AssertCommonMix(client, pair_client_ids, 3u, microphone != 0u);
        }

        fail_resolution = true;
        const unsigned before_failed_resolution = descriptions;
        assert(SoundockCaptureRoutesChanged(routes));
        assert(!SoundockCaptureRoutesConfigure(routes, true));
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
        assert(SoundockCaptureRoutesConfigure(routes, false));
        assert(routes->count == 1u && routes->common.running);
        assert(descriptions == before_single + 1u);
        assert(included_process_count == 1u && included_processes[0] == 1010u);
        SimulateCommonSystem(routes);
        const uint32_t single_client_id[] = { 200u };
        AssertCommonMix(client, single_client_id, 1u, false);
        assert(SoundockCaptureRoutesConfigure(routes, true));
        SimulateCommonSystem(routes);
        float single_mic[8] = { 0.2f, 0.2f, 0, 0, 0, 0, 0, 0 };
        assert(SoundockCaptureRoutesWriteMicrophone(routes, single_mic, 4u) == 4u);
        assert(SoundockRouteRead(&client->routes, 200u, output, 4u) == 4u);
        assert(output[0] == 0.2f && output[2] == 0.0f);

        SoundockConsumerSnapshot too_many = {
            .revision = 3u,
            .generation = 12u,
            .count = 3u,
            .clients = {
                { 300u, 10, 5u },
                { 301u, 11, 6u },
                { 302u, 12, 7u }
            }
        };
        InstallSnapshot(client, too_many);
        const unsigned before_three = descriptions;
        assert(SoundockCaptureRoutesConfigure(routes, true));
        assert(routes->count == 3u);
        assert(SoundockCaptureRoutesGetFailureFlags(routes) == 0u);
        assert(descriptions == before_three + 1u);
        assert(included_process_count == 3u);
        assert(included_processes[0] == 1010u);
        assert(included_processes[1] == 1011u);
        assert(included_processes[2] == 1012u);
        SimulateCommonSystem(routes);
        float three_mic[8] = { 0, 0, 0, 0, 0, 0, 0.2f, 0.2f };
        assert(SoundockCaptureRoutesWriteMicrophone(routes, three_mic, 4u) == 4u);
        const uint32_t three_client_ids[] = { 300u, 301u, 302u };
        AssertCommonMix(client, three_client_ids, 3u, true);

        SoundockCaptureRoutesDestroy(routes);
        SoundockAppRingClientDestroy(client);
        puts("Production inclusive CATapDescription, N-process common mix, mic fan-out, "
             "single-process self mix and unresolved-process silence passed");
    }
}
