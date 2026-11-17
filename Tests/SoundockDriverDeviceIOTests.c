// Check the HAL adapter's device/stream selection and callback contract.
// RoutesTests owns cycle caching, epochs and lifetime races; the property and
// lifecycle suites own enumeration, identities, notifications and publication.
#include <assert.h>
#include <stdlib.h>
#include <string.h>

#include "../Sources/Driver/SoundockDriver.c"

static SoundockRouteBank *MakeBank(int32_t pid, uint64_t generation)
{
    SoundockConsumerSnapshot snapshot = {
        .revision = generation,
        .generation = generation,
        .count = 1u,
        .clients = {{100u, pid, 1u}}
    };
    const size_t size = SoundockRouteBankSize(snapshot.count);
    void *bank = NULL;
    assert(posix_memalign(&bank, 128u, size) == 0);
    assert(SoundockRouteBankInitialize(bank, size, snapshot));
    return bank;
}

static void InitDevice(SoundockDriverDeviceIO *device, int32_t pid)
{
    memset(device, 0, sizeof(*device));
    assert(pthread_mutex_init(&device->clock_mutex, NULL) == 0);
    assert(SoundockDriverPrepareDeviceIO(device, 1u, 500.0));
    SoundockRouteViewInit(&device->control.routes);
    for (unsigned i = 0; i < SOUNDOCK_MAX_CLIENTS; ++i)
        atomic_init(&device->control.observed_process_input[i], 0u);
    device->control.routes.bank = MakeBank(pid, 42u);
    device->control.routes.size = SoundockRouteBankSize(1u);
    SoundockRouteOpen(&device->control.routes);
}

static void DestroyDevice(SoundockDriverDeviceIO *device)
{
    SoundockRouteClose(&device->control.routes);
    free(device->control.routes.bank);
    device->control.routes.bank = NULL;
    device->control.routes.size = 0u;
    assert(pthread_mutex_destroy(&device->clock_mutex) == 0);
}

static void AssertSamples(const float *actual, float left, float right)
{
    assert(actual[0] == left && actual[1] == right);
    assert(actual[2] == left && actual[3] == right);
}

int main(void)
{
    static SoundockDriverDeviceIO second;
    assert(pthread_mutex_destroy(&gDeviceIO.clock_mutex) == 0);
    InitDevice(&gDeviceIO, 30);
    InitDevice(&second, 40);
    second.key = 2u;
    assert(SoundockDriverPublishDeviceIO(&second));
    SoundockDriverDeviceIdentity identity;
    assert(SoundockDriverIdentityForKey(2u, &identity));
    AudioServerPlugInDriverRef driver = SoundockDriver_Create(NULL, kAudioServerPlugInTypeUUID);
    Boolean will_do = false, in_place = true;
    assert((*driver)->WillDoIOOperation(driver, kObjectID_Device, 100u,
        kAudioServerPlugInIOOperationProcessInput, &will_do, &in_place) == noErr);
    assert(will_do && !in_place);

    const float first_pcm[4] = {0.25f, -0.25f, 0.25f, -0.25f};
    const float second_pcm[4] = {-0.5f, 0.5f, -0.5f, 0.5f};
    assert(SoundockRouteWriteCommon(&gDeviceIO.control.routes, 42u, first_pcm, 2u) == 2u);
    assert(SoundockRouteWriteCommon(&second.control.routes, 42u, second_pcm, 2u) == 2u);
    AudioServerPlugInIOCycleInfo cycle = {.mIOCycleCounter = 7u};
    float main_buffer[4] = {1, 1, 1, 1};
    float output[4];
    assert((*driver)->DoIOOperation(driver, kObjectID_Device, kObjectID_Stream_Input, 100u,
        kAudioServerPlugInIOOperationProcessInput, 2u, &cycle, main_buffer, output) == noErr);
    AssertSamples(output, 0.25f, -0.25f);
    AssertSamples(main_buffer, 1.0f, 1.0f);
    assert(atomic_load(&gDeviceIO.control.observed_process_input[0]) == 100u);
    assert((*driver)->DoIOOperation(driver, identity.device, identity.stream, 100u,
        kAudioServerPlugInIOOperationProcessInput, 2u, &cycle, NULL, output) == noErr);
    AssertSamples(output, -0.5f, 0.5f);
    assert((*driver)->DoIOOperation(driver, identity.device, kObjectID_Stream_Input, 100u,
        kAudioServerPlugInIOOperationProcessInput, 2u, &cycle, NULL, output) == kAudioHardwareBadObjectError);
    assert((*driver)->DoIOOperation(driver, kObjectID_Device, kObjectID_Stream_Input, 100u,
        kAudioServerPlugInIOOperationReadInput, 2u, &cycle, main_buffer, NULL) == noErr);
    AssertSamples(main_buffer, 0.0f, 0.0f);
    SoundockDriverProcessDeviceInput(&gDeviceIO, 100u, 2u, NULL, NULL, output);
    AssertSamples(output, 0.0f, 0.0f);
    DestroyDevice(&gDeviceIO);
    DestroyDevice(&second);
    puts("HAL device/stream dispatch, out-of-place delivery and RT observation passed");
    return 0;
}
