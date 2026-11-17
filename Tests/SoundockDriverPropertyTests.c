#include <CoreAudio/AudioServerPlugIn.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../Sources/Driver/SoundockDriver.c"

static void TestPropertyContract(AudioServerPlugInDriverRef driver)
{
    AudioObjectPropertyAddress address = {
        kAudioDevicePropertyLatency, kAudioObjectPropertyScopeGlobal, 0};
    Boolean settable = true;
    UInt32 size = 0;
    // Preserve the existing difference between Has and the Get/Settable APIs.
    assert(!(*driver)->HasProperty(driver, 3u, 0, &address));
    assert((*driver)->IsPropertySettable(driver, 3u, 0, &address, &settable) == noErr);
    assert(!settable);
    assert((*driver)->GetPropertyDataSize(driver, 3u, 0, &address, 0, NULL, &size) == noErr);
    assert(size == sizeof(UInt32));

    address.mSelector = kAudioPlugInPropertyTranslateUIDToDevice;
    CFStringRef uid = CFSTR("com.kskwtnk.soundock.device");
    AudioObjectID object = 0;
    assert((*driver)->GetPropertyData(driver, 1u, 0, &address, sizeof(uid), &uid,
        sizeof(object), &size, &object) == noErr && object == 3u);
    assert((*driver)->GetPropertyData(driver, 1u, 0, &address, 0, NULL,
        sizeof(object), &size, &object) == kAudioHardwareBadPropertySizeError);

    address.mSelector = kAudioPlugInPropertyDeviceList;
    UInt32 guarded[2] = {0u, 0xabcdefu};
    assert((*driver)->GetPropertyData(driver, 1u, 0, &address, 0, NULL,
        sizeof(UInt32), &size, guarded) == noErr);
    assert(size == sizeof(UInt32) && guarded[0] == 3u && guarded[1] == 0xabcdefu);

    address.mSelector = kAudioLevelControlPropertyConvertScalarToDecibels;
    Float32 scalar = 2.0f;
    assert((*driver)->GetPropertyData(driver, 5u, 0, &address, 0, NULL,
        sizeof(scalar), &size, &scalar) == noErr && scalar == 6.0f);

    address.mSelector = kAudioStreamPropertyPhysicalFormat;
    AudioStreamBasicDescription format;
    memset(&format, 0, sizeof(format));
    format.mReserved = 0xabcdefu;
    assert((*driver)->GetPropertyData(driver, 4u, 0, &address, 0, NULL,
        sizeof(format), &size, &format) == noErr);
    assert(size == sizeof(format) && format.mSampleRate == 48000.0 && format.mReserved == 0xabcdefu);
    assert((*driver)->SetPropertyData(driver, 4u, 0, &address, 0, NULL,
        sizeof(format), &format) == noErr);
    format.mSampleRate = 44100.0;
    assert((*driver)->SetPropertyData(driver, 4u, 0, &address, 0, NULL,
        sizeof(format), &format) == kAudioHardwareIllegalOperationError);
}

static AudioObjectID control_notification_object;
static UInt32 control_notification_count;
static AudioObjectPropertyAddress control_notification_addresses[2];

static OSStatus TestControlChanged(AudioServerPlugInHostRef host, AudioObjectID object,
    UInt32 count, const AudioObjectPropertyAddress *addresses)
{
    (void)host;
    control_notification_object = object;
    control_notification_count = count;
    assert(count <= 2u);
    memcpy(control_notification_addresses, addresses, count * sizeof(*addresses));
    return noErr;
}

static void TestControlProperties(AudioServerPlugInDriverRef driver,
    SoundockDriverDeviceIdentity identity)
{
    const AudioServerPlugInHostInterface host = {.PropertiesChanged = TestControlChanged};
    gPlugIn_Host = &host;
    AudioObjectPropertyAddress address = {
        kAudioLevelControlPropertyScalarValue, kAudioObjectPropertyScopeGlobal, 0};
    Float32 value = 0.5f;
    assert((*driver)->SetPropertyData(driver, identity.volume, 0, &address, 0, NULL,
        sizeof(value), &value) == noErr);
    assert(control_notification_object == identity.volume && control_notification_count == 2u);
    assert(control_notification_addresses[0].mSelector == kAudioLevelControlPropertyScalarValue);
    assert(control_notification_addresses[1].mSelector == kAudioLevelControlPropertyDecibelValue);
    control_notification_count = 0;
    assert((*driver)->SetPropertyData(driver, identity.volume, 0, &address, 0, NULL,
        sizeof(value), &value) == noErr);
    assert(control_notification_count == 0u);
    assert((*driver)->SetPropertyData(driver, identity.volume, 0, &address, 0, NULL,
        sizeof(value) - 1u, &value) == kAudioHardwareBadPropertySizeError);
    UInt32 written = 0;
    assert((*driver)->GetPropertyData(driver, identity.volume, 0, &address, 0, NULL,
        sizeof(value), &written, &value) == noErr && value == 0.5f);
    assert(gDeviceIO.input_volume == 0.0f);
    gPlugIn_Host = NULL;
}

static void TestAdditionalProperties(AudioServerPlugInDriverRef driver)
{
    // A property-only device: no control connection or hardware IO is started.
    static SoundockDriverDeviceIO second = {.key = 2u};
    assert(SoundockDriverPublishDeviceIO(&second));
    const AudioObjectID devices[] = {3u, 13u};
    const CFStringRef names[] = {CFSTR("Soundock 1"), CFSTR("Soundock 2")};
    const CFStringRef uids[] = {CFSTR(kDevice_UID), CFSTR(kDevice_UID ".2")};
    UInt32 written = 0;
    AudioObjectPropertyAddress address = {
        kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal, 0};
    for (unsigned i = 0; i < 2u; ++i)
    {
        CFStringRef value = NULL;
        address.mSelector = kAudioObjectPropertyName;
        assert((*driver)->GetPropertyData(driver, devices[i], 0, &address, 0, NULL,
            sizeof(value), &written, &value) == noErr && CFEqual(value, names[i]));
        CFRelease(value);
        address.mSelector = kAudioDevicePropertyDeviceUID;
        assert((*driver)->GetPropertyData(driver, devices[i], 0, &address, 0, NULL,
            sizeof(value), &written, &value) == noErr && CFEqual(value, uids[i]));
        CFRelease(value);
    }
    address.mSelector = kAudioObjectPropertyOwnedObjects;
    AudioObjectID owned[3] = {0};
    assert((*driver)->GetPropertyData(driver, devices[1], 0, &address, 0, NULL,
        sizeof(owned), &written, owned) == noErr);
    assert(written == sizeof(owned) && owned[0] == 14u && owned[1] == 15u && owned[2] == 16u);
    address.mSelector = kAudioPlugInPropertyTranslateUIDToDevice;
    CFStringRef uid = uids[1];
    AudioObjectID object = 0;
    assert((*driver)->GetPropertyData(driver, 1u, 0, &address, sizeof(uid), &uid,
        sizeof(object), &written, &object) == noErr && object == devices[1]);
    uid = CFSTR(kDevice_UID ".3");
    assert((*driver)->GetPropertyData(driver, 1u, 0, &address, sizeof(uid), &uid,
        sizeof(object), &written, &object) == noErr && object == kAudioObjectUnknown);
    CFStringRef debug = SoundockDriverCopyDeviceUID(CFSTR("com.kskwtnk.soundock.device.dev"), 2u);
    assert(CFEqual(debug, CFSTR("com.kskwtnk.soundock.device.dev.2")));
    CFRelease(debug);
    SoundockDriverDeviceIdentity identity;
    assert(SoundockDriverIdentityForKey(2u, &identity));
    TestControlProperties(driver, identity);
}

int main(void)
{
    AudioServerPlugInDriverRef driver = SoundockDriver_Create(NULL, kAudioServerPlugInTypeUUID);
    assert(driver != NULL);
    TestPropertyContract(driver);

    AudioObjectPropertyAddress owned_objects = {
        kAudioObjectPropertyOwnedObjects,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain,
    };
    UInt32 size = 0;
    assert((*driver)->GetPropertyDataSize(driver, kAudioObjectPlugInObject, 0,
                                          &owned_objects, 0, NULL, &size) == noErr);
    assert(size == 2 * sizeof(AudioObjectID));

    AudioObjectID objects[2] = {kAudioObjectUnknown, kAudioObjectUnknown};
    UInt32 written = 0;
    assert((*driver)->GetPropertyData(driver, kAudioObjectPlugInObject, 0,
                                     &owned_objects, 0, NULL, sizeof(objects),
                                     &written, objects) == noErr);
    assert(written == sizeof(objects));
    assert(objects[0] != kAudioObjectUnknown);
    assert(objects[1] != kAudioObjectUnknown);
    assert(objects[0] != objects[1]);

    AudioObjectPropertyAddress base_class = {
        kAudioObjectPropertyBaseClass,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain,
    };
    for (size_t index = 0; index < 2; ++index)
    {
        assert((*driver)->GetPropertyDataSize(driver, objects[index], 0,
                                              &base_class, 0, NULL, &size) == noErr);
        assert(size == sizeof(AudioClassID));
    }

    assert((*driver)->GetPropertyDataSize(driver, objects[1], 0,
                                          &owned_objects, 0, NULL, &size) == noErr);
    assert(size == 3 * sizeof(AudioObjectID));
    AudioObjectID device_objects[3] = {
        kAudioObjectUnknown, kAudioObjectUnknown, kAudioObjectUnknown,
    };
    assert((*driver)->GetPropertyData(driver, objects[1], 0, &owned_objects,
                                     0, NULL, sizeof(device_objects), &written,
                                     device_objects) == noErr);
    assert(written == sizeof(device_objects));
    assert(device_objects[0] == 4u && device_objects[1] == 5u && device_objects[2] == 6u);
    for (size_t index = 0; index < 3; ++index)
    {
        assert(device_objects[index] != kAudioObjectUnknown);
        assert((*driver)->GetPropertyDataSize(driver, device_objects[index], 0,
                                              &base_class, 0, NULL, &size) == noErr);
        assert(size == sizeof(AudioClassID));
    }

    AudioObjectPropertyAddress resource_bundle = {
        kAudioPlugInPropertyResourceBundle,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain,
    };
    CFStringRef bundle = NULL;
    assert((*driver)->GetPropertyData(driver, kAudioObjectPlugInObject, 0,
                                     &resource_bundle, 0, NULL,
                                     sizeof(AudioObjectID), &written, &bundle) ==
           kAudioHardwareBadPropertySizeError);

    TestAdditionalProperties(driver);
    puts("HAL property identity, qualifiers, buffers and control notifications passed");
    return 0;
}
