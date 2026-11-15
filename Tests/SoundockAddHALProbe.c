// Manual development-HAL test. The helper authenticates this executable as the
// development app, so stop Soundock Dev before running it. Adds at most input 3.
#include <CoreAudio/CoreAudio.h>
#include <CoreFoundation/CoreFoundation.h>
#include <stdio.h>
#include <unistd.h>
#include "SoundockAppRingClient.h"

static bool third_device_exists(void)
{
    CFStringRef uid = CFSTR("com.kskwtnk.soundock.device.dev.3");
    AudioObjectPropertyAddress address = {kAudioHardwarePropertyTranslateUIDToDevice,
        kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    AudioDeviceID device = kAudioObjectUnknown;
    UInt32 size = sizeof(device);
    return AudioObjectGetPropertyData(kAudioObjectSystemObject, &address, sizeof(uid),
                                      &uid, &size, &device) == noErr &&
           device != kAudioObjectUnknown;
}

int main(void)
{
    if (third_device_exists()) {
        puts("Input 3 already exists; no device added.");
        return 0;
    }
    SoundockAppRingClient *client = SoundockAppRingClientCreate();
    SoundockAppRingClient *second = SoundockAppRingClientCreateForDevice(2u);
    if (!client || !second || !SoundockAppRingClientStart(client) ||
        !SoundockAppRingClientStart(second)) {
        fprintf(stderr, "Could not start the development control client.\n");
        SoundockAppRingClientDestroy(second);
        SoundockAppRingClientDestroy(client);
        return 1;
    }
    for (unsigned i = 0; i < 300 && SoundockAppRingClientGetState(client) !=
         kSoundockAppRingClientConnected; ++i) usleep(100000);
    bool sent = SoundockAppRingClientRequestAddDevice(client);
    if (sent)
        for (unsigned i = 0; i < 300 && !third_device_exists(); ++i) usleep(100000);
    bool found = third_device_exists();
    SoundockAppRingClientDestroy(second);
    SoundockAppRingClientDestroy(client);
    if (!sent || !found) {
        fprintf(stderr, "Input 3 was not confirmed (request sent: %d).\n", sent);
        return 1;
    }
    puts("PASS: input 3 published by the installed development driver.");
    return 0;
}
