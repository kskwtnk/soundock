#include <CoreAudio/AudioServerPlugIn.h>
#include <assert.h>
#include <stdio.h>

extern void *SoundockDriver_Create(CFAllocatorRef allocator, CFUUIDRef requested_type_uuid);

int main(void)
{
    AudioServerPlugInDriverRef driver = SoundockDriver_Create(NULL, kAudioServerPlugInTypeUUID);
    assert(driver != NULL);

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
