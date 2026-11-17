#include <CoreAudio/AudioServerPlugIn.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>

extern void *SoundockDriver_Create(CFAllocatorRef allocator, CFUUIDRef requested_type_uuid);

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

    puts("Soundock driver property tests passed.");
    return 0;
}
