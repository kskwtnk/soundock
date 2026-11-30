// Exercise device creation and host storage through real app/helper/driver
// control clients on anonymous XPC, without installing a HAL driver.
#define SOUNDOCK_CONTROL_MULTI_LIBRARY 1
#include "SoundockControlMultiLocalTests.c"
#include "../Sources/Driver/SoundockDriver.c"

static _Atomic(uint64_t) stored_count;
static _Atomic(bool) fail_storage;
static _Atomic(unsigned) plugin_changes, box_changes, name_changes;

static void TestRemoveRequest(void *context)
{
    dispatch_semaphore_signal((dispatch_semaphore_t)context);
}

static OSStatus TestHostRead(AudioServerPlugInHostRef host, CFStringRef key,
                             CFPropertyListRef *out)
{
    (void)host;
    *out = NULL;
    if (CFEqual(key, SoundockDriverDeviceCountStorageKey()))
    {
        const SInt64 value = (SInt64)atomic_load(&stored_count);
        if (value)
            *out = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt64Type, &value);
    }
    return noErr;
}

static OSStatus TestHostWrite(AudioServerPlugInHostRef host, CFStringRef key,
                              CFPropertyListRef value)
{
    (void)host;
    assert(CFEqual(key, SoundockDriverDeviceCountStorageKey()));
    if (atomic_load(&fail_storage))
        return kAudioHardwareUnspecifiedError;
    SInt64 count = 0;
    assert(CFGetTypeID(value) == CFNumberGetTypeID());
    assert(CFNumberGetValue((CFNumberRef)value, kCFNumberSInt64Type, &count));
    assert(count > 0);
    atomic_store(&stored_count, (uint64_t)count);
    return noErr;
}

static OSStatus TestHostChanged(AudioServerPlugInHostRef host, AudioObjectID object,
                                UInt32 count, const AudioObjectPropertyAddress *addresses)
{
    (void)host;
    assert(addresses);
    if (object == kObjectID_PlugIn)
    {
        assert(count == 2u && addresses[1].mSelector == kAudioPlugInPropertyDeviceList);
        atomic_fetch_add(&plugin_changes, 1u);
    }
    else if (object == kObjectID_Box)
    {
        assert(count == 1u && addresses[0].mSelector == kAudioBoxPropertyDeviceList);
        atomic_fetch_add(&box_changes, 1u);
    }
    else
    {
        assert(object == kObjectID_Device && count == 1u &&
               addresses[0].mSelector == kAudioObjectPropertyName);
        atomic_fetch_add(&name_changes, 1u);
    }
    return noErr;
}

static uint64_t WaitSingle(SoundockAppRingClient *app)
{
    for (unsigned attempt = 0u; attempt < 12000u; ++attempt)
    {
        SoundockConsumerSnapshot snapshot;
        if (SoundockAppRingClientCopyConsumers(app, &snapshot))
            return snapshot.generation;
        usleep(1000u);
    }
    fprintf(stderr, "timed out waiting for primary device mapping\n");
    exit(EXIT_FAILURE);
}

static void StartHelper(void)
{
    helper_queue = dispatch_queue_create("soundock.lifecycle-test", DISPATCH_QUEUE_SERIAL);
    xpc_connection_t listener = xpc_connection_create(NULL, helper_queue);
    xpc_connection_set_event_handler(listener, ^(xpc_object_t event) {
        if (xpc_get_type(event) == XPC_TYPE_CONNECTION)
            SoundockAcceptConnection((xpc_connection_t)event);
    });
    xpc_connection_activate(listener);
    endpoint = xpc_endpoint_create(listener);
    // Listener and endpoint remain alive until process exit, as does the
    // driver's process-lifetime catalog.
}

int main(int argc, char **argv)
{
    const char *mode = argc > 1 ? argv[1] : "";
    const uint64_t restoreCount = strcmp(mode, "--restore-one") == 0 ? 1u :
        (strcmp(mode, "--restore-two") == 0 ? 2u :
        (strcmp(mode, "--restore") == 0 ? 3u : 0u));
    const bool restore = restoreCount != 0u;
    atomic_init(&stored_count, restoreCount);
    atomic_init(&fail_storage, false);
    StartHelper();
    static const AudioServerPlugInHostInterface host = {
        .PropertiesChanged = TestHostChanged,
        .CopyFromStorage = TestHostRead,
        .WriteToStorage = TestHostWrite
    };
    AudioServerPlugInDriverRef driver = SoundockDriver_Create(NULL, kAudioServerPlugInTypeUUID);
    assert(driver && (*driver)->Initialize(driver, &host) == noErr);
    assert(gDeviceListCount == (restore ? restoreCount : 1u));
    uint64_t restoredCount = 0u;
    atomic_store(&stored_count, 17u);
    assert(SoundockDriverReadDeviceCount(&restoredCount));
    assert(restoredCount == SOUNDOCK_MAX_INPUTS && atomic_load(&stored_count) == 17u);
    atomic_store(&stored_count, restoreCount);

    SoundockAppRingClient *apps[4] = {
        SoundockAppRingClientCreateForDevice(1u), NULL, NULL, NULL};
    assert(apps[0] && SoundockAppRingClientStart(apps[0]));
    if (!restore)
    {
        // A new install publishes only input 1 and keeps it.
        __block bool removedAtMinimum = true;
        dispatch_sync(gDeviceOwnerQueue, ^{ removedAtMinimum = SoundockDriverRemoveLastDevice(); });
        assert(!removedAtMinimum && gDeviceListCount == 1u && atomic_load(&stored_count) == 0u);
        WaitManifest(apps[0], 1u);
        (void)WaitSingle(apps[0]);
        atomic_store(&fail_storage, true);
        __block bool added = true;
        dispatch_sync(gDeviceOwnerQueue, ^{ added = SoundockDriverAddDevice(); });
        assert(!added && gDeviceListCount == 1u && atomic_load(&stored_count) == 0u);
        atomic_store(&fail_storage, false);
        WaitManifest(apps[0], 1u);

        // Numbering input 1 and removing input 2 rename input 1 back and forth.
        dispatch_sync(gDeviceOwnerQueue, ^{ added = SoundockDriverAddDevice(); });
        assert(added && gDeviceListCount == 2u && atomic_load(&stored_count) == 2u);
        assert(atomic_load(&name_changes) == 1u);
        WaitManifest(apps[0], 2u);
        apps[1] = SoundockAppRingClientCreateForDevice(2u);
        assert(apps[1] && SoundockAppRingClientStart(apps[1]));
        (void)WaitTopology(apps, 2u, 0u, (uint32_t[]){0u, 0u});
        assert(SoundockAppRingClientRequestRemoveLastDevice(apps[0]));
        WaitManifest(apps[0], 1u);
        dispatch_sync(gDeviceOwnerQueue, ^{});
        assert(gDeviceListCount == 1u && atomic_load(&stored_count) == 1u);
        assert(atomic_load(&name_changes) == 2u);
        SoundockAppRingClientDestroy(apps[1]);
        apps[1] = NULL;
        (void)WaitSingle(apps[0]);
        dispatch_sync(gDeviceOwnerQueue, ^{ added = SoundockDriverAddDevice(); });
        assert(added && gDeviceListCount == 2u && atomic_load(&stored_count) == 2u);
        assert(atomic_load(&name_changes) == 3u);
        WaitManifest(apps[0], 2u);
        apps[1] = SoundockAppRingClientCreateForDevice(2u);
        assert(apps[1] && SoundockAppRingClientStart(apps[1]));
        (void)WaitTopology(apps, 2u, 0u, (uint32_t[]){0u, 0u});

        dispatch_semaphore_t removed = dispatch_semaphore_create(0);
        assert(removed);
        SoundockDriverControlClientSetRemoveLastDeviceHandler(
            &gDeviceIO.control, TestRemoveRequest, removed);
        assert(!SoundockAppRingClientRequestRemoveLastDevice(apps[1]));
        assert(SoundockAppRingClientRequestRemoveLastDevice(apps[0]));
        assert(dispatch_semaphore_wait(
            removed, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC)) == 0);
        SoundockDriverControlClientSetRemoveLastDeviceHandler(
            &gDeviceIO.control, SoundockDriverRequestRemoveLastDevice, gDeviceOwnerQueue);
        dispatch_release(removed);
        WaitManifest(apps[0], 2u);
        (void)WaitTopology(apps, 2u, 0u, (uint32_t[]){0u, 0u});

        dispatch_sync(gDeviceOwnerQueue, ^{ added = SoundockDriverAddDevice(); });
        assert(added && gDeviceListCount == 3u && atomic_load(&stored_count) == 3u);
        WaitManifest(apps[0], 3u);
        apps[2] = SoundockAppRingClientCreateForDevice(3u);
        assert(apps[2] && SoundockAppRingClientStart(apps[2]));
        (void)WaitTopology(apps, 3u, 0u, (uint32_t[]){0u, 0u, 0u});

        // The same transaction is also reachable through the authenticated
        // app -> helper -> primary driver control request.
        assert(SoundockAppRingClientRequestAddDevice(apps[0]));
        WaitManifest(apps[0], 4u);
        dispatch_sync(gDeviceOwnerQueue, ^{});
        assert(gDeviceListCount == 4u && atomic_load(&stored_count) == 4u);
        assert(atomic_load(&plugin_changes) == 5u);
        assert(atomic_load(&box_changes) == 5u);
        assert(atomic_load(&name_changes) == 3u);
    }
    else
    {
        WaitManifest(apps[0], restoreCount);
        if (restoreCount >= 2u)
        {
            apps[1] = SoundockAppRingClientCreateForDevice(2u);
            assert(apps[1] && SoundockAppRingClientStart(apps[1]));
        }
        if (restoreCount == 3u)
        {
            apps[2] = SoundockAppRingClientCreateForDevice(3u);
            assert(apps[2] && SoundockAppRingClientStart(apps[2]));
        }
        assert(atomic_load(&plugin_changes) == 0u); // Initial HAL scan owns discovery.
    }
    if (!restore)
    {
        apps[3] = SoundockAppRingClientCreateForDevice(4u);
        assert(apps[3] && SoundockAppRingClientStart(apps[3]));
    }
    const size_t expectedCount = restore ? (size_t)restoreCount : 4u;
    (void)WaitTopology(apps, expectedCount, 0u, (uint32_t[]){0u, 0u, 0u, 0u});

    if (!restore)
    {
        SoundockDriverDeviceIdentity lastIdentity;
        assert(SoundockDriverIdentityForKey(4u, &lastIdentity));
        SoundockDriverDeviceIO *last = SoundockDriverFindDeviceIO(lastIdentity.device);
        assert(last);
        AudioServerPlugInClientInfo info = {.mClientID = 123u, .mProcessID = getpid()};
        assert((*driver)->AddDeviceClient(driver, lastIdentity.device, &info) == noErr);
        assert((*driver)->StartIO(driver, lastIdentity.device, info.mClientID) == noErr);
        __block bool removedDevice = true;
        dispatch_sync(gDeviceOwnerQueue, ^{ removedDevice = SoundockDriverRemoveLastDevice(); });
        assert(!removedDevice && gDeviceListCount == 4u);
        assert((*driver)->StopIO(driver, lastIdentity.device, info.mClientID) == noErr);
        atomic_store(&fail_storage, true);
        dispatch_sync(gDeviceOwnerQueue, ^{ removedDevice = SoundockDriverRemoveLastDevice(); });
        assert(!removedDevice && gDeviceListCount == 4u && atomic_load(&stored_count) == 4u);
        atomic_store(&fail_storage, false);
        assert(SoundockAppRingClientRequestRemoveLastDevice(apps[0]));
        WaitManifest(apps[0], 3u);
        dispatch_sync(gDeviceOwnerQueue, ^{});
        assert(gDeviceListCount == 3u && atomic_load(&stored_count) == 3u);
        assert(!SoundockDriverFindDeviceIO(lastIdentity.device));
        assert((*driver)->AddDeviceClient(driver, lastIdentity.device, &info) ==
               kAudioHardwareBadObjectError);
        assert((*driver)->RemoveDeviceClient(driver, lastIdentity.device, &info) == noErr);
        float retiredOutput[4] = {1.0f, 1.0f, 1.0f, 1.0f};
        AudioServerPlugInIOCycleInfo retiredCycle = {0};
        assert((*driver)->DoIOOperation(
            driver, lastIdentity.device, lastIdentity.stream, info.mClientID,
            kAudioServerPlugInIOOperationProcessInput, 2u, &retiredCycle, NULL, retiredOutput) ==
            kAudioHardwareBadObjectError);
        assert(retiredOutput[0] == 0.0f && retiredOutput[1] == 0.0f &&
               retiredOutput[2] == 0.0f && retiredOutput[3] == 0.0f);
        SoundockAppRingClientDestroy(apps[3]);
        apps[3] = NULL;
        (void)WaitTopology(apps, 3u, 0u, (uint32_t[]){0u, 0u, 0u});
        __block bool addedAgain = false;
        dispatch_sync(gDeviceOwnerQueue, ^{ addedAgain = SoundockDriverAddDevice(); });
        assert(addedAgain && SoundockDriverFindDeviceIO(lastIdentity.device) == last);
        WaitManifest(apps[0], 4u);
        apps[3] = SoundockAppRingClientCreateForDevice(4u);
        assert(apps[3] && SoundockAppRingClientStart(apps[3]));
        (void)WaitTopology(apps, 4u, 0u, (uint32_t[]){0u, 0u, 0u, 0u});
    }

    AudioObjectPropertyAddress listAddress = {
        kAudioPlugInPropertyDeviceList, kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain};
    AudioObjectID objects[4] = {0};
    UInt32 written = 0u;
    assert((*driver)->GetPropertyData(
        driver, kObjectID_PlugIn, 0, &listAddress, 0u, NULL,
        sizeof(objects), &written, objects) == noErr);
    assert(written == expectedCount * sizeof(AudioObjectID));
    for (uint64_t i = 0u; i < expectedCount; ++i)
    {
        SoundockDriverDeviceIdentity identity;
        assert(SoundockDriverIdentityForKey(i + 1u, &identity));
        assert(objects[i] == identity.device);
    }
    if (!restore)
    {
        SoundockDriverDeviceIdentity lastIdentity;
        assert(SoundockDriverIdentityForKey(4u, &lastIdentity));
        AudioServerPlugInClientInfo info = {.mClientID = 456u, .mProcessID = getpid()};
        const uint64_t previousGeneration =
            WaitTopology(apps, 4u, 0u, (uint32_t[]){0u, 0u, 0u, 0u});
        dispatch_group_t race = dispatch_group_create();
        __block OSStatus addStatus = kAudioHardwareUnspecifiedError;
        __block bool removed = false;
        dispatch_group_async(race, dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            addStatus = (*driver)->AddDeviceClient(driver, lastIdentity.device, &info);
        });
        dispatch_group_async(race, gDeviceOwnerQueue, ^{
            removed = SoundockDriverRemoveLastDevice();
        });
        assert(dispatch_group_wait(race, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC)) == 0);
        dispatch_release(race);
        if (removed)
        {
            assert(addStatus == noErr || addStatus == kAudioHardwareBadObjectError);
            if (addStatus == noErr)
                assert((*driver)->RemoveDeviceClient(driver, lastIdentity.device, &info) == noErr);
            __block bool added = false;
            dispatch_sync(gDeviceOwnerQueue, ^{ added = SoundockDriverAddDevice(); });
            assert(added);
        }
        else
        {
            assert(addStatus == noErr);
            assert((*driver)->RemoveDeviceClient(driver, lastIdentity.device, &info) == noErr);
        }
        WaitManifest(apps[0], 4u);
        (void)WaitTopology(apps, 4u, removed ? previousGeneration : 0u,
                           (uint32_t[]){0u, 0u, 0u, 0u});

        info.mClientID = 457u;
        assert((*driver)->AddDeviceClient(driver, lastIdentity.device, &info) == noErr);
        race = dispatch_group_create();
        __block OSStatus startStatus = kAudioHardwareUnspecifiedError;
        removed = false;
        dispatch_group_async(race, dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            startStatus = (*driver)->StartIO(driver, lastIdentity.device, info.mClientID);
        });
        dispatch_group_async(race, gDeviceOwnerQueue, ^{
            removed = SoundockDriverRemoveLastDevice();
        });
        assert(dispatch_group_wait(race, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC)) == 0);
        dispatch_release(race);
        if (removed)
        {
            assert(startStatus == kAudioHardwareBadObjectError);
            assert((*driver)->RemoveDeviceClient(driver, lastIdentity.device, &info) == noErr);
            __block bool added = false;
            dispatch_sync(gDeviceOwnerQueue, ^{ added = SoundockDriverAddDevice(); });
            assert(added);
            WaitManifest(apps[0], 4u);
        }
        else
        {
            assert(startStatus == noErr);
            assert((*driver)->StopIO(driver, lastIdentity.device, info.mClientID) == noErr);
            assert((*driver)->RemoveDeviceClient(driver, lastIdentity.device, &info) == noErr);
        }
    }
    for (unsigned i = 0u; i < expectedCount; ++i)
        SoundockAppRingClientDestroy(apps[i]);
    dispatch_sync(gDeviceOwnerQueue, ^{});
    for (uint64_t key = 1u; key <= gDeviceListCount; ++key)
    {
        SoundockDriverDeviceIdentity identity;
        assert(SoundockDriverIdentityForKey(key, &identity));
        SoundockDriverDeviceIO *device = SoundockDriverFindDeviceIO(identity.device);
        assert(device);
        SoundockDriverControlClientStop(&device->control);
    }
    dispatch_release(gDeviceOwnerQueue);
    gDeviceOwnerQueue = NULL;
    puts(restore ? "Stored multi-device catalog restore passed"
                 : "Device add, storage rollback, XPC request and HAL property tests passed");
    return 0;
}
