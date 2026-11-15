// Exercise the actual ProcessInput delivery helper with two independent
// device states. No HAL driver is installed or loaded into coreaudiod.
#include <assert.h>
#include <pthread.h>
#include <sched.h>
#include <stdlib.h>
#include <string.h>

#include "../Sources/Driver/SoundockDriver.c"

static unsigned plugin_notifications, box_notifications, name_notifications;
static OSStatus TestPropertiesChanged(AudioServerPlugInHostRef host, AudioObjectID object,
                                      UInt32 count, const AudioObjectPropertyAddress *addresses)
{
    (void)host;
    assert(addresses != NULL);
    if (object == kObjectID_PlugIn)
    {
        assert(count == 2u);
        assert(addresses[0].mSelector == kAudioObjectPropertyOwnedObjects);
        assert(addresses[1].mSelector == kAudioPlugInPropertyDeviceList);
        ++plugin_notifications;
    }
    else if (object == kObjectID_Box)
    {
        assert(count == 1u);
        assert(addresses[0].mSelector == kAudioBoxPropertyDeviceList);
        ++box_notifications;
    }
    else
    {
        assert(object == kObjectID_Device && count == 1u);
        assert(addresses[0].mSelector == kAudioObjectPropertyName);
        ++name_notifications;
    }
    return noErr;
}

static SoundockRouteBank *MakeBank(int32_t pid, uint64_t generation)
{
    SoundockConsumerSnapshot snapshot = {
        .revision = generation,
        .generation = generation,
        .count = 2u,
        .clients = {{100u, pid, 1u}, {101u, pid + 1, 2u}}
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
    device->control.routes.size = SoundockRouteBankSize(2u);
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

typedef struct RaceDevice {
    SoundockDriverDeviceIO device;
    _Atomic(uint64_t) generation;
    _Atomic(bool) done;
    _Atomic(unsigned) delivered;
    float sample;
} RaceDevice;

static void *RaceWriter(void *context)
{
    RaceDevice *race = context;
    const float input[4] = {race->sample, -race->sample, race->sample, -race->sample};
    while (!atomic_load_explicit(&race->done, memory_order_acquire))
        (void)SoundockRouteWriteCommon(
            &race->device.control.routes, atomic_load(&race->generation), input, 2u);
    return NULL;
}

static void *RaceReader(void *context)
{
    RaceDevice *race = context;
    AudioServerPlugInIOCycleInfo cycle = {0};
    while (!atomic_load_explicit(&race->done, memory_order_acquire))
    {
        float output[4] = {0};
        ++cycle.mIOCycleCounter;
        SoundockDriverProcessDeviceInput(&race->device, 100u, 2u, &cycle, NULL, output);
        if (output[0] != 0.0f)
        {
            AssertSamples(output, race->sample, -race->sample);
            atomic_fetch_add(&race->delivered, 1u);
        }
        else
            AssertSamples(output, 0.0f, 0.0f);
    }
    return NULL;
}

static void TestConcurrentDeviceReplacement(void)
{
    RaceDevice *first = calloc(1u, sizeof(*first));
    RaceDevice *second = calloc(1u, sizeof(*second));
    assert(first && second);
    InitDevice(&first->device, 10);
    InitDevice(&second->device, 20);
    first->sample = 0.25f;
    second->sample = -0.5f;
    atomic_init(&first->generation, 42u);
    atomic_init(&second->generation, 42u);
    atomic_init(&first->done, false);
    atomic_init(&second->done, false);
    atomic_init(&first->delivered, 0u);
    atomic_init(&second->delivered, 0u);
    pthread_t writers[2], readers[2];
    assert(pthread_create(&writers[0], NULL, RaceWriter, first) == 0);
    assert(pthread_create(&writers[1], NULL, RaceWriter, second) == 0);
    assert(pthread_create(&readers[0], NULL, RaceReader, first) == 0);
    assert(pthread_create(&readers[1], NULL, RaceReader, second) == 0);
    while (!atomic_load(&first->delivered) || !atomic_load(&second->delivered))
        sched_yield();

    // Replace one device's bank repeatedly while both devices deliver PCM.
    // Revocation closes its lifetime gate before unmapping the old bank.
    for (uint64_t generation = 43u; generation < 143u; ++generation)
    {
        SoundockRouteBank *next = MakeBank(10, generation);
        SoundockRouteView *view = &first->device.control.routes;
        atomic_store_explicit(&view->bank->valid, 0u, memory_order_release);
        SoundockRouteClose(view);
        free(view->bank);
        view->bank = next;
        view->size = SoundockRouteBankSize(2u);
        atomic_store(&first->generation, generation);
        SoundockRouteOpen(view);
    }
    assert(atomic_load(&second->delivered) > 0u);
    atomic_store_explicit(&first->done, true, memory_order_release);
    atomic_store_explicit(&second->done, true, memory_order_release);
    for (unsigned i = 0; i < 2u; ++i)
    {
        assert(pthread_join(writers[i], NULL) == 0);
        assert(pthread_join(readers[i], NULL) == 0);
    }
    DestroyDevice(&first->device);
    DestroyDevice(&second->device);
    free(first);
    free(second);
}

static void TestDeviceIdentity(void)
{
    SoundockDriverDeviceIdentity identity, previous = {0};
    assert(!SoundockDriverIdentityForKey(0u, &identity));
    assert(!SoundockDriverIdentityForKey(UINT64_MAX, &identity));
    assert(!SoundockDriverPrepareDeviceIO(NULL, 1u, 500.0));
    uint64_t roundtrip = 0u;
    for (uint64_t key = 1u; key <= 1000u; ++key)
    {
        assert(SoundockDriverIdentityForKey(key, &identity));
        assert(identity.key == key && identity.device > previous.mute);
        assert(identity.stream == identity.device + 1u);
        assert(identity.volume == identity.device + 2u);
        assert(identity.mute == identity.device + 3u);
        assert(SoundockDriverKeyForDeviceObject(identity.device, &roundtrip));
        assert(roundtrip == key);
        assert(!SoundockDriverKeyForDeviceObject(identity.stream, &roundtrip));
        assert(!SoundockDriverKeyForDeviceObject(identity.volume, &roundtrip));
        assert(!SoundockDriverKeyForDeviceObject(identity.mute, &roundtrip));
        previous = identity;
    }
    const uint64_t last = 2u +
        (UINT32_MAX - (SOUNDOCK_ADDITIONAL_OBJECT_BASE + 3u)) /
            SOUNDOCK_ADDITIONAL_OBJECT_STRIDE;
    assert(SoundockDriverIdentityForKey(last, &identity));
    assert(SoundockDriverKeyForDeviceObject(identity.device, &roundtrip) && roundtrip == last);
    assert(!SoundockDriverIdentityForKey(last + 1u, &identity));
    assert(!SoundockDriverKeyForDeviceObject(0u, &roundtrip));
    assert(!SoundockDriverKeyForDeviceObject(12u, &roundtrip));

    CFStringRef primary = SoundockDriverCopyDeviceUID(CFSTR(kDevice_UID), 1u);
    CFStringRef second = SoundockDriverCopyDeviceUID(CFSTR(kDevice_UID), 2u);
    CFStringRef debug_second =
        SoundockDriverCopyDeviceUID(CFSTR("com.kskwtnk.soundock.device.dev"), 2u);
    assert(primary && second && debug_second);
    assert(CFEqual(primary, CFSTR(kDevice_UID)));
    assert(CFEqual(second, CFSTR("com.kskwtnk.soundock.device.2")));
    assert(CFEqual(debug_second, CFSTR("com.kskwtnk.soundock.device.dev.2")));
    assert(!CFEqual(second, debug_second));
    CFRelease(primary);
    CFRelease(second);
    CFRelease(debug_second);
}

static void TestDeviceCatalog(void)
{
    // Lookup is bounded to the supported input range.
    static SoundockDriverDeviceIO catalogDevices[4];
    const uint64_t keys[] = {3u, 4u, 15u, 16u};
    SoundockDriverDeviceIdentity identity;
    for (unsigned i = 0u; i < 4u; ++i)
    {
        catalogDevices[i].key = keys[i];
        assert(SoundockDriverIdentityForKey(keys[i], &identity));
        assert(SoundockDriverFindDeviceIO(identity.device) == NULL);
        assert(SoundockDriverPublishDeviceIO(&catalogDevices[i]));
        assert(SoundockDriverFindDeviceIO(identity.device) == &catalogDevices[i]);
    }
    assert(SoundockDriverIdentityForKey(17u, &identity));
    assert(SoundockDriverFindDeviceIO(identity.device) == NULL);
    assert(!SoundockDriverReserveDeviceKey(17u));
}

int main(void)
{
    TestDeviceIdentity();
    SoundockDriverDeviceIO first, second;
    InitDevice(&first, 10);
    InitDevice(&second, 20);
    const float first_pcm[4] = {0.25f, -0.25f, 0.25f, -0.25f};
    const float second_pcm[4] = {-0.5f, 0.5f, -0.5f, 0.5f};
    assert(SoundockRouteWriteCommon(&first.control.routes, 42u, first_pcm, 2u) == 2u);
    assert(SoundockRouteWriteCommon(&second.control.routes, 42u, second_pcm, 2u) == 2u);

    AudioServerPlugInIOCycleInfo cycle = {.mIOCycleCounter = 7u};
    float output[4];
    SoundockDriverProcessDeviceInput(&first, 100u, 2u, &cycle, NULL, output);
    AssertSamples(output, 0.25f, -0.25f);
    SoundockDriverProcessDeviceInput(&second, 100u, 2u, &cycle, NULL, output);
    AssertSamples(output, -0.5f, 0.5f);
    // The same client IDs and cycle number do not join the device caches.
    SoundockDriverProcessDeviceInput(&first, 101u, 2u, &cycle, NULL, output);
    AssertSamples(output, 0.25f, -0.25f);
    SoundockDriverProcessDeviceInput(&second, 101u, 2u, &cycle, NULL, output);
    AssertSamples(output, -0.5f, 0.5f);

    // Resetting the first device's cycle cache cannot reset the second one.
    SoundockRouteCycleCacheReset(&first.cycle_cache);
    const float restarted[4] = {0.75f, -0.75f, 0.75f, -0.75f};
    assert(SoundockRouteWriteCommon(&first.control.routes, 42u, restarted, 2u) == 2u);
    SoundockDriverProcessDeviceInput(&first, 100u, 2u, &cycle, NULL, output);
    AssertSamples(output, 0.75f, -0.75f);
    SoundockDriverProcessDeviceInput(&second, 100u, 2u, &cycle, NULL, output);
    AssertSamples(output, -0.5f, 0.5f);

    // A missing cycle, unknown client or revoked bank must never return a
    // different device's cached data.
    SoundockDriverProcessDeviceInput(&first, 100u, 2u, NULL, NULL, output);
    AssertSamples(output, 0.0f, 0.0f);
    SoundockDriverProcessDeviceInput(&first, 999u, 2u, &cycle, NULL, output);
    AssertSamples(output, 0.0f, 0.0f);
    atomic_store(&second.control.routes.bank->valid, 0u);
    SoundockDriverProcessDeviceInput(&second, 100u, 2u, &cycle, NULL, output);
    AssertSamples(output, 0.0f, 0.0f);
    SoundockDriverProcessDeviceInput(&first, 100u, 2u, &cycle, NULL, output);
    AssertSamples(output, 0.75f, -0.75f);

    DestroyDevice(&first);
    DestroyDevice(&second);

    // Exercise the installed interface's DoIOOperation dispatch as well as
    // the device-local helper, without starting Core Audio or a control peer.
    static SoundockDriverDeviceIO publishedSecond;
    assert(pthread_mutex_destroy(&gDeviceIO.clock_mutex) == 0);
    InitDevice(&gDeviceIO, 30);
    InitDevice(&publishedSecond, 40);
    publishedSecond.key = 2u;
    const AudioServerPlugInHostInterface host = {.PropertiesChanged = TestPropertiesChanged};
    gPlugIn_Host = &host;
    assert(SoundockDriverPublishDeviceIO(&gDeviceIO));
    assert(SoundockDriverPublishDeviceIO(&publishedSecond));
    assert(SoundockDriverPublishDeviceIO(&publishedSecond)); // idempotent
    assert(plugin_notifications == 1u && box_notifications == 1u && name_notifications == 1u);
    gPlugIn_Host = NULL;
    SoundockDriverDeviceIO duplicate = {.key = 2u};
    assert(!SoundockDriverPublishDeviceIO(&duplicate));
    SoundockDriverDeviceIdentity secondIdentity;
    assert(SoundockDriverIdentityForKey(2u, &secondIdentity));
    assert(SoundockDriverFindDeviceIO(secondIdentity.device) == &publishedSecond);
    assert(SoundockRouteWriteCommon(&gDeviceIO.control.routes, 42u, first_pcm, 2u) == 2u);
    assert(SoundockRouteWriteCommon(&publishedSecond.control.routes, 42u, second_pcm, 2u) == 2u);
    AudioServerPlugInDriverRef driver = SoundockDriver_Create(NULL, kAudioServerPlugInTypeUUID);
    assert(driver != NULL);
    AudioObjectPropertyAddress deviceListAddress = {
        kAudioPlugInPropertyDeviceList, kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain};
    UInt32 listSize = 0u;
    assert((*driver)->GetPropertyDataSize(
        driver, kObjectID_PlugIn, 0, &deviceListAddress, 0u, NULL, &listSize) == noErr);
    assert(listSize == 2u * sizeof(AudioObjectID));
    AudioObjectID deviceList[2] = {0};
    UInt32 listWritten = 0u;
    assert((*driver)->GetPropertyData(
        driver, kObjectID_PlugIn, 0, &deviceListAddress, 0u, NULL,
        sizeof(deviceList), &listWritten, deviceList) == noErr);
    assert(listWritten == sizeof(deviceList));
    assert(deviceList[0] == kObjectID_Device && deviceList[1] == secondIdentity.device);
    AudioObjectPropertyAddress pluginOwnedAddress = {
        kAudioObjectPropertyOwnedObjects, kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain};
    assert((*driver)->GetPropertyDataSize(
        driver, kObjectID_PlugIn, 0, &pluginOwnedAddress, 0u, NULL, &listSize) == noErr);
    assert(listSize == 3u * sizeof(AudioObjectID));
    AudioObjectID pluginObjects[3] = {0};
    assert((*driver)->GetPropertyData(
        driver, kObjectID_PlugIn, 0, &pluginOwnedAddress, 0u, NULL,
        sizeof(pluginObjects), &listWritten, pluginObjects) == noErr);
    assert(listWritten == sizeof(pluginObjects) && pluginObjects[0] == kObjectID_Box &&
           pluginObjects[1] == kObjectID_Device && pluginObjects[2] == secondIdentity.device);
    assert((*driver)->GetPropertyData(
        driver, kObjectID_PlugIn, 0, &deviceListAddress, 0u, NULL,
        sizeof(AudioObjectID), &listWritten, deviceList) == noErr);
    assert(listWritten == sizeof(AudioObjectID) && deviceList[0] == kObjectID_Device);
    AudioObjectPropertyAddress boxListAddress = {
        kAudioBoxPropertyDeviceList, kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain};
    assert((*driver)->GetPropertyDataSize(
        driver, kObjectID_Box, 0, &boxListAddress, 0u, NULL, &listSize) == noErr);
    assert(listSize == 2u * sizeof(AudioObjectID));
    assert((*driver)->GetPropertyData(
        driver, kObjectID_Box, 0, &boxListAddress, 0u, NULL,
        sizeof(deviceList), &listWritten, deviceList) == noErr);
    assert(listWritten == sizeof(deviceList) && deviceList[1] == secondIdentity.device);
    AudioObjectPropertyAddress translateAddress = {
        kAudioPlugInPropertyTranslateUIDToDevice, kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain};
    CFStringRef qualifier = CFSTR("com.kskwtnk.soundock.device.2");
    AudioObjectID translated = kAudioObjectUnknown;
    assert((*driver)->GetPropertyData(
        driver, kObjectID_PlugIn, 0, &translateAddress, sizeof(qualifier), &qualifier,
        sizeof(translated), &listWritten, &translated) == noErr);
    assert(translated == secondIdentity.device);
    qualifier = CFSTR("com.kskwtnk.soundock.device.3");
    assert((*driver)->GetPropertyData(
        driver, kObjectID_PlugIn, 0, &translateAddress, sizeof(qualifier), &qualifier,
        sizeof(translated), &listWritten, &translated) == noErr);
    assert(translated == kAudioObjectUnknown);
    AudioObjectPropertyAddress uidAddress = {
        kAudioDevicePropertyDeviceUID, kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain};
    CFStringRef uid = NULL;
    UInt32 written = 0u;
    assert((*driver)->GetPropertyData(
        driver, kObjectID_Device, 0, &uidAddress, 0u, NULL, sizeof(uid), &written, &uid) == noErr);
    assert(written == sizeof(uid) && uid && CFEqual(uid, CFSTR(kDevice_UID)));
    CFRelease(uid);
    AudioObjectPropertyAddress ownedAddress = {
        kAudioObjectPropertyOwnedObjects, kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain};
    UInt32 size = 0u;
    assert((*driver)->HasProperty(driver, secondIdentity.device, 0, &ownedAddress));
    assert((*driver)->GetPropertyDataSize(
        driver, secondIdentity.device, 0, &ownedAddress, 0u, NULL, &size) == noErr);
    assert(size == 3u * sizeof(AudioObjectID));
    AudioObjectID ownedObjects[3] = {0};
    assert((*driver)->GetPropertyData(
        driver, secondIdentity.device, 0, &ownedAddress, 0u, NULL,
        sizeof(ownedObjects), &written, ownedObjects) == noErr);
    assert(written == sizeof(ownedObjects));
    assert(ownedObjects[0] == secondIdentity.stream &&
           ownedObjects[1] == secondIdentity.volume && ownedObjects[2] == secondIdentity.mute);
    AudioObjectID owned = kAudioObjectUnknown;
    assert((*driver)->GetPropertyData(
        driver, secondIdentity.device, 0, &ownedAddress, 0u, NULL,
        sizeof(owned), &written, &owned) == noErr);
    assert(written == sizeof(owned) && owned == secondIdentity.stream);
    assert((*driver)->GetPropertyData(
        driver, secondIdentity.device, 0, &uidAddress, 0u, NULL,
        sizeof(uid), &written, &uid) == noErr);
    assert(uid && CFEqual(uid, CFSTR("com.kskwtnk.soundock.device.2")));
    CFRelease(uid);
    AudioObjectPropertyAddress nameAddress = {
        kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain};
    CFStringRef name = NULL;
    assert((*driver)->GetPropertyData(
        driver, secondIdentity.device, 0, &nameAddress, 0u, NULL,
        sizeof(name), &written, &name) == noErr);
    assert(name && CFEqual(name, CFSTR("Soundock 2")));
    CFRelease(name);
    assert((*driver)->GetPropertyData(
        driver, kObjectID_Device, 0, &nameAddress, 0u, NULL,
        sizeof(name), &written, &name) == noErr);
    assert(name && CFEqual(name, CFSTR("Soundock 1")));
    CFRelease(name);
    AudioObjectPropertyAddress ownerAddress = {
        kAudioObjectPropertyOwner, kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain};
    assert((*driver)->GetPropertyData(
        driver, secondIdentity.stream, 0, &ownerAddress, 0u, NULL,
        sizeof(owned), &written, &owned) == noErr);
    assert(owned == secondIdentity.device);
    assert((*driver)->GetPropertyData(
        driver, secondIdentity.volume, 0, &ownerAddress, 0u, NULL,
        sizeof(owned), &written, &owned) == noErr);
    assert(owned == secondIdentity.device);
    assert((*driver)->GetPropertyData(
        driver, secondIdentity.mute, 0, &ownerAddress, 0u, NULL,
        sizeof(owned), &written, &owned) == noErr);
    assert(owned == secondIdentity.device);
    AudioObjectPropertyAddress activeAddress = {
        kAudioStreamPropertyIsActive, kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain};
    UInt32 active = 0u, changedCount = 0u;
    AudioObjectPropertyAddress changed[2];
    assert(SoundockDriver_SetStreamPropertyData(
        driver, secondIdentity.stream, 0, &activeAddress, 0u, NULL,
        sizeof(active), &active, &changedCount, changed) == noErr);
    assert(changedCount == 1u);
    assert((*driver)->GetPropertyData(
        driver, kObjectID_Stream_Input, 0, &activeAddress, 0u, NULL,
        sizeof(active), &written, &active) == noErr && active == 1u);
    assert((*driver)->GetPropertyData(
        driver, secondIdentity.stream, 0, &activeAddress, 0u, NULL,
        sizeof(active), &written, &active) == noErr && active == 0u);
    AudioObjectPropertyAddress volumeAddress = {
        kAudioLevelControlPropertyScalarValue, kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain};
    Float32 volume = 0.75f;
    assert(SoundockDriver_SetControlPropertyData(
        driver, secondIdentity.volume, 0, &volumeAddress, 0u, NULL,
        sizeof(volume), &volume, &changedCount, changed) == noErr);
    assert(changedCount > 0u);
    assert((*driver)->GetPropertyData(
        driver, kObjectID_Volume_Input_Master, 0, &volumeAddress, 0u, NULL,
        sizeof(volume), &written, &volume) == noErr && volume == 0.0f);
    assert((*driver)->GetPropertyData(
        driver, secondIdentity.volume, 0, &volumeAddress, 0u, NULL,
        sizeof(volume), &written, &volume) == noErr && volume == 0.75f);
    AudioObjectPropertyAddress muteAddress = {
        kAudioBooleanControlPropertyValue, kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain};
    UInt32 muted = 1u;
    assert(SoundockDriver_SetControlPropertyData(
        driver, secondIdentity.mute, 0, &muteAddress, 0u, NULL,
        sizeof(muted), &muted, &changedCount, changed) == noErr);
    assert(changedCount > 0u);
    assert((*driver)->GetPropertyData(
        driver, kObjectID_Mute_Input_Master, 0, &muteAddress, 0u, NULL,
        sizeof(muted), &written, &muted) == noErr && muted == 0u);
    assert((*driver)->GetPropertyData(
        driver, secondIdentity.mute, 0, &muteAddress, 0u, NULL,
        sizeof(muted), &written, &muted) == noErr && muted == 1u);
    assert((*driver)->DoIOOperation(
        driver, kObjectID_Device, kObjectID_Stream_Input, 100u,
        kAudioServerPlugInIOOperationProcessInput, 2u, &cycle, NULL, output) == noErr);
    AssertSamples(output, 0.25f, -0.25f);
    assert((*driver)->DoIOOperation(
        driver, kObjectID_Device, kObjectID_Stream_Input, 101u,
        kAudioServerPlugInIOOperationProcessInput, 2u, &cycle, NULL, output) == noErr);
    AssertSamples(output, 0.25f, -0.25f);
    assert((*driver)->DoIOOperation(
        driver, secondIdentity.device, secondIdentity.stream, 100u,
        kAudioServerPlugInIOOperationProcessInput, 2u, &cycle, NULL, output) == noErr);
    AssertSamples(output, -0.5f, 0.5f);
    assert((*driver)->DoIOOperation(
        driver, secondIdentity.device, kObjectID_Stream_Input, 100u,
        kAudioServerPlugInIOOperationProcessInput, 2u, &cycle, NULL, output)
        == kAudioHardwareBadObjectError);
    atomic_store(&gDeviceIO.control.routes.bank->valid, 0u);
    assert((*driver)->DoIOOperation(
        driver, kObjectID_Device, kObjectID_Stream_Input, 100u,
        kAudioServerPlugInIOOperationProcessInput, 2u, &cycle, NULL, output) == noErr);
    AssertSamples(output, 0.0f, 0.0f);
    assert((*driver)->DoIOOperation(
        driver, secondIdentity.device, secondIdentity.stream, 101u,
        kAudioServerPlugInIOOperationProcessInput, 2u, &cycle, NULL, output) == noErr);
    AssertSamples(output, -0.5f, 0.5f);
    DestroyDevice(&gDeviceIO);
    DestroyDevice(&publishedSecond);
    TestDeviceCatalog();
    TestConcurrentDeviceReplacement();
    puts("Device-local ProcessInput cache, generation and revoke tests passed");
    return 0;
}
