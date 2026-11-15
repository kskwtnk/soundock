#ifndef SOUNDOCK_DRIVER_DEVICE_IDENTITY_H
#define SOUNDOCK_DRIVER_DEVICE_IDENTITY_H

#include <CoreFoundation/CoreFoundation.h>
#include <stdbool.h>
#include <stdint.h>

// Object IDs are local to this plug-in and do not persist across a driver
// process restart. Keep the existing device and control IDs for input 1.
#define SOUNDOCK_PRIMARY_DEVICE_OBJECT 3u
#define SOUNDOCK_PRIMARY_STREAM_OBJECT 4u
#define SOUNDOCK_PRIMARY_VOLUME_OBJECT 5u
#define SOUNDOCK_PRIMARY_MUTE_OBJECT 6u
#define SOUNDOCK_ADDITIONAL_OBJECT_BASE 13u
#define SOUNDOCK_ADDITIONAL_OBJECT_STRIDE 4u

typedef struct SoundockDriverDeviceIdentity {
    uint64_t key;
    uint32_t device;
    uint32_t stream;
    uint32_t volume;
    uint32_t mute;
} SoundockDriverDeviceIdentity;

// The key must itself be persisted by the future device catalog. Object ID
// exhaustion is an inherent 32-bit HAL limit, not a configured device cap.
static inline bool SoundockDriverIdentityForKey(
    uint64_t key, SoundockDriverDeviceIdentity *identity)
{
    if (!identity || !key)
        return false;
    if (key == 1u)
    {
        *identity = (SoundockDriverDeviceIdentity){
            key, SOUNDOCK_PRIMARY_DEVICE_OBJECT, SOUNDOCK_PRIMARY_STREAM_OBJECT,
            SOUNDOCK_PRIMARY_VOLUME_OBJECT, SOUNDOCK_PRIMARY_MUTE_OBJECT};
        return true;
    }
    const uint64_t index = key - 2u;
    if (index > (UINT32_MAX - (SOUNDOCK_ADDITIONAL_OBJECT_BASE + 3u)) /
                    SOUNDOCK_ADDITIONAL_OBJECT_STRIDE)
        return false;
    const uint32_t base = SOUNDOCK_ADDITIONAL_OBJECT_BASE +
        (uint32_t)index * SOUNDOCK_ADDITIONAL_OBJECT_STRIDE;
    *identity = (SoundockDriverDeviceIdentity){key, base, base + 1u, base + 2u, base + 3u};
    return true;
}

static inline bool SoundockDriverKeyForDeviceObject(uint32_t object, uint64_t *key)
{
    if (!key)
        return false;
    if (object == SOUNDOCK_PRIMARY_DEVICE_OBJECT)
    {
        *key = 1u;
        return true;
    }
    if (object < SOUNDOCK_ADDITIONAL_OBJECT_BASE ||
        (object - SOUNDOCK_ADDITIONAL_OBJECT_BASE) % SOUNDOCK_ADDITIONAL_OBJECT_STRIDE)
        return false;
    const uint64_t candidate =
        2u + (object - SOUNDOCK_ADDITIONAL_OBJECT_BASE) / SOUNDOCK_ADDITIONAL_OBJECT_STRIDE;
    SoundockDriverDeviceIdentity identity;
    if (!SoundockDriverIdentityForKey(candidate, &identity) || identity.device != object)
        return false;
    *key = candidate;
    return true;
}

static inline bool SoundockDriverKeyForStreamObject(uint32_t object, uint64_t *key)
{
    if (object == SOUNDOCK_PRIMARY_STREAM_OBJECT)
    {
        if (!key)
            return false;
        *key = 1u;
        return true;
    }
    if (object <= SOUNDOCK_ADDITIONAL_OBJECT_BASE)
        return false;
    return SoundockDriverKeyForDeviceObject(object - 1u, key);
}

// Returns a retained UID. Preserve the existing UID for input 1 so saved app
// selections survive migration; additional inputs use a deterministic suffix.
static inline CFStringRef SoundockDriverCopyDeviceUID(CFStringRef base, uint64_t key)
{
    SoundockDriverDeviceIdentity identity;
    if (!base || !SoundockDriverIdentityForKey(key, &identity))
        return NULL;
    if (key == 1u)
        return CFRetain(base);
    return CFStringCreateWithFormat(
        kCFAllocatorDefault, NULL, CFSTR("%@.%llu"), base, (unsigned long long)key);
}

#endif
