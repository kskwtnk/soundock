// Exercise device creation and host storage through real app/helper/driver
// control clients on anonymous XPC, without installing a HAL driver.
#define SOUNDOCK_CONTROL_MULTI_LIBRARY 1
#include "SoundockControlMultiLocalTests.c"
#include "../Sources/Driver/SoundockDriver.c"

static _Atomic(uint64_t) stored_count;
static _Atomic(bool) fail_storage;
static _Atomic(unsigned) plugin_changes, box_changes, name_changes;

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
    const bool restore = argc > 1 && strcmp(argv[1], "--restore") == 0;
    atomic_init(&stored_count, restore ? 3u : 0u);
    atomic_init(&fail_storage, false);
    StartHelper();
    static const AudioServerPlugInHostInterface host = {
        .PropertiesChanged = TestHostChanged,
        .CopyFromStorage = TestHostRead,
        .WriteToStorage = TestHostWrite
    };
    AudioServerPlugInDriverRef driver = SoundockDriver_Create(NULL, kAudioServerPlugInTypeUUID);
    assert(driver && (*driver)->Initialize(driver, &host) == noErr);
    assert(gDeviceListCount == (restore ? 3u : 2u));
    uint64_t restoredCount = 0u;
    atomic_store(&stored_count, 17u);
    assert(SoundockDriverReadDeviceCount(&restoredCount));
    assert(restoredCount == SOUNDOCK_MAX_INPUTS && atomic_load(&stored_count) == 17u);
    atomic_store(&stored_count, restore ? 3u : 0u);

    SoundockAppRingClient *apps[4] = {
        SoundockAppRingClientCreateForDevice(1u), NULL, NULL, NULL};
    assert(apps[0] && SoundockAppRingClientStart(apps[0]));
    if (!restore)
    {
        WaitManifest(apps[0], 2u);
        apps[1] = SoundockAppRingClientCreateForDevice(2u);
        assert(apps[1] && SoundockAppRingClientStart(apps[1]));
        (void)WaitTopology(apps, 2u, 0u, (uint32_t[]){0u, 0u});
        (void)WaitSingle(apps[0]);
        atomic_store(&fail_storage, true);
        __block bool added = true;
        dispatch_sync(gDeviceOwnerQueue, ^{ added = SoundockDriverAddDevice(); });
        assert(!added && gDeviceListCount == 2u && atomic_load(&stored_count) == 0u);
        atomic_store(&fail_storage, false);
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
        assert(atomic_load(&plugin_changes) == 2u);
        assert(atomic_load(&box_changes) == 2u);
        assert(atomic_load(&name_changes) == 0u);
    }
    else
    {
        WaitManifest(apps[0], 3u);
        apps[1] = SoundockAppRingClientCreateForDevice(2u);
        assert(apps[1] && SoundockAppRingClientStart(apps[1]));
        apps[2] = SoundockAppRingClientCreateForDevice(3u);
        assert(apps[2] && SoundockAppRingClientStart(apps[2]));
        assert(atomic_load(&plugin_changes) == 0u); // Initial HAL scan owns discovery.
    }
    if (!restore)
    {
        apps[3] = SoundockAppRingClientCreateForDevice(4u);
        assert(apps[3] && SoundockAppRingClientStart(apps[3]));
    }
    const size_t expectedCount = restore ? 3u : 4u;
    (void)WaitTopology(apps, expectedCount, 0u, (uint32_t[]){0u, 0u, 0u, 0u});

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
