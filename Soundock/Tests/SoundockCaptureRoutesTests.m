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
static AudioObjectID excluded[64];
static bool fail_resolution;
static OSStatus FakeProperty(AudioObjectID object, const AudioObjectPropertyAddress *a, UInt32 qs,
                             const void *q, UInt32 *size, void *out)
{
    (void)size;
    if (a->mSelector == kAudioHardwarePropertyTranslatePIDToProcessObject)
    {
        assert(qs == sizeof(pid_t));
        *(AudioObjectID *)out = fail_resolution ? 0 : (AudioObjectID) * (const pid_t *)q + 1000;
        return noErr;
    }
    if (a->mSelector == kAudioProcessPropertyPID)
    {
        *(pid_t *)out = (pid_t)object - 1000;
        return noErr;
    }
    if (a->mSelector == kAudioTapPropertyFormat)
    {
        *(AudioStreamBasicDescription *)out = (AudioStreamBasicDescription){
            48000, kAudioFormatLinearPCM, kAudioFormatFlagsNativeFloatPacked, 8, 1, 8, 2, 32, 0};
        return noErr;
    }
    if (a->mSelector == kAudioTapPropertyUID)
    {
        *(CFStringRef *)out = CFStringCreateWithFormat(NULL, NULL, CFSTR("fake-%u"), object);
        return noErr;
    }
    if (a->mSelector == kAudioDevicePropertyDeviceIsAlive)
    {
        *(UInt32 *)out = 1u;
        return noErr;
    }
    return kAudioHardwareUnknownPropertyError;
}
static OSStatus FakeTap(CATapDescription *description, AudioObjectID *id)
{
    assert(description.processes.count == 1);
    assert(description.isPrivate);
    assert(description.isExclusive);
    excluded[descriptions] = description.processes[0].unsignedIntValue;
    *id = ++descriptions + 2000;
    return noErr;
}
static OSStatus FakeDestroy(AudioObjectID object)
{
    (void)object;
    return noErr;
}
static OSStatus FakeAggregate(CFDictionaryRef d, AudioObjectID *id)
{
    NSDictionary *description = (__bridge NSDictionary *)d;
    NSNumber *stacked = description[
        [NSString stringWithUTF8String:kAudioAggregateDeviceIsStackedKey]];
    NSArray *taps = description[
        [NSString stringWithUTF8String:kAudioAggregateDeviceTapListKey]];
    assert(stacked.boolValue);
    assert(taps.count > 0u);
    assert(taps.count <= SOUNDOCK_MAX_CLIENTS);
    *id = 3000 + descriptions;
    return noErr;
}
static OSStatus FakeProc(AudioObjectID d, AudioDeviceIOProc cb, void *ctx, AudioDeviceIOProcID *id)
{
    (void)d;
    (void)cb;
    *id = (AudioDeviceIOProcID)ctx;
    return noErr;
}
static OSStatus FakeIO(AudioObjectID d, AudioDeviceIOProcID p)
{
    (void)d;
    (void)p;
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
typedef struct TestTapBufferList
{
    UInt32 mNumberBuffers;
    AudioBuffer mBuffers[SOUNDOCK_MAX_CLIENTS];
} TestTapBufferList;
static void simulate(SoundockCaptureRoutes *routes, bool flattened)
{
    float sources[SOUNDOCK_MAX_CLIENTS][8] = {{0}};
    float flat[SOUNDOCK_MAX_CLIENTS * 8] = {0};
    TestTapBufferList data = {.mNumberBuffers = routes->active_route_count};
    for (unsigned i = 0; i < routes->active_route_count; i++)
    {
        SoundockCaptureRoute *route =
            &routes->routes[routes->active_route_indices[i]];
        for (unsigned frame = 0; frame < 3; frame++)
            if ((int32_t)(10 + frame) != route->pid)
                sources[i][2 * frame] = sources[i][2 * frame + 1] = 0.2f;
        data.mBuffers[i] = (AudioBuffer){
            .mNumberChannels = 2,
            .mDataByteSize = sizeof(sources[i]),
            .mData = sources[i]
        };
    }
    if (flattened)
    {
        for (unsigned frame = 0; frame < 4; frame++)
            for (unsigned i = 0; i < routes->active_route_count; i++)
            {
                flat[frame * routes->active_route_count * 2 + i * 2] = sources[i][frame * 2];
                flat[frame * routes->active_route_count * 2 + i * 2 + 1] =
                    sources[i][frame * 2 + 1];
            }
        data.mNumberBuffers = 1;
        data.mBuffers[0] = (AudioBuffer){
            .mNumberChannels = routes->active_route_count * 2,
            .mDataByteSize = routes->active_route_count * sizeof(sources[0]),
            .mData = flat
        };
    }
    assert(SoundockCaptureRoutesIOProc(
        0, NULL, (AudioBufferList *)&data, NULL, NULL, NULL, routes) == noErr);
}
int main(void)
{
    @autoreleasepool
    {
        SoundockAppRingClient *client = SoundockAppRingClientCreate();
        SoundockConsumerSnapshot snapshot = {
            .revision = 1,
            .generation = 10,
            .count = 4,
            .clients = {{100, 10, 1}, {101, 11, 2}, {102, 12, 3}, {103, 10, 4}}};
        size_t size = SoundockRouteBankSize(4);
        size = (size + 16383) & ~(size_t)16383;
        void *memory = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_ANON | MAP_SHARED, -1, 0);
        assert(memory != MAP_FAILED);
        assert(SoundockRouteBankInitialize(memory, size, snapshot));
        client->routes.bank = memory;
        client->routes.size = size;
        atomic_store(&client->routes.gate, 0);
        SoundockCaptureRoutes *routes = SoundockCaptureRoutesCreate(client);
        for (unsigned mic = 0; mic < 2; mic++)
        {
            assert(SoundockCaptureRoutesConfigure(routes, mic));
            assert(routes->count == 3);
            for (unsigned i = 0; i < 3; i++)
                assert(excluded[descriptions - 3 + i] == 1010 + i);
            simulate(routes, mic != 0);
            for (unsigned i = 0; i < 3; i++)
            {
                SoundockRealtimeSnapshot diagnostic = {0};
                assert(SoundockSystemTapGetRealtimeSnapshot(
                    routes->routes[i].tap, &diagnostic));
                assert(diagnostic.callback_count == 1u);
                assert(diagnostic.frame_count == 4u);
                assert(diagnostic.written_frame_count == 4u);
                assert(fabs(diagnostic.input_peak - 0.2) < 0.000001);
            }
            SoundockCaptureRoutesLogDiagnostics(routes);
            if (mic)
            {
                float microphone[8] = {0, 0, 0, 0, 0, 0, 0.2f, 0.2f};
                SoundockCaptureRoutesWriteMicrophone(routes, microphone, 4);
            }
            for (unsigned i = 0; i < 4; i++)
            {
                float out[8];
                assert(SoundockRouteRead(&client->routes, 100 + i, out, 4) == 4);
                for (unsigned j = 0; j < 3; j++)
                    assert(out[2 * j] == (j == (i == 3 ? 0 : i) ? 0 : 0.1f));
                assert(out[6] == (mic ? 0.1f : 0));
            }
        }
        fail_resolution = true;
        assert(SoundockCaptureRoutesChanged(routes));
        assert(!SoundockCaptureRoutesConfigure(routes, true));
        unsigned before = descriptions;
        float microphone[8] = {0.5f}, out[8];
        SoundockCaptureRoutesWriteMicrophone(routes, microphone, 4);
        assert(SoundockRouteRead(&client->routes, 100, out, 4) == 0 && out[0] == 0);
        assert(descriptions == before);
        SoundockCaptureRoutesDestroy(routes);
        SoundockAppRingClientDestroy(client);
        puts("Production CATapDescription singleton exclusion, one-aggregate tap buffer mapping, "
             "capture sharing, mic fan-out and unresolved-process silence passed");
    }
}
