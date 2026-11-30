/*
See the LICENSE.txt file for this sample’s licensing information.

Abstract:
A minimal user-space driver.
*/

/*==================================================================================================
	SoundockDriver.c
==================================================================================================*/

//==================================================================================================
//	Includes
//==================================================================================================

//	System Includes
#include <CoreAudio/AudioServerPlugIn.h>
#include <dispatch/dispatch.h>
#include <mach/mach_time.h>
#include <math.h>
#include <os/log.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syslog.h>

#include "SoundockDriverControlClient.h"
#include "SoundockDriverDeviceIdentity.h"
#include "../ControlProtocol/SoundockControlProtocol.h"

//==================================================================================================
#pragma mark -
#pragma mark Macros
//==================================================================================================

#if TARGET_RT_BIG_ENDIAN
	#define	FourCCToCString(the4CC)	{ ((char*)&the4CC)[0], ((char*)&the4CC)[1], ((char*)&the4CC)[2], ((char*)&the4CC)[3], 0 }
#else
	#define	FourCCToCString(the4CC)	{ ((char*)&the4CC)[3], ((char*)&the4CC)[2], ((char*)&the4CC)[1], ((char*)&the4CC)[0], 0 }
#endif

#if DEBUG

	#define	DebugMsg(inFormat, ...)	printf(inFormat "\n", ## __VA_ARGS__)

	#define	FailIf(inCondition, inHandler, inMessage)									\
			if(inCondition)																\
			{																			\
				DebugMsg(inMessage);													\
				goto inHandler;															\
			}

	#define	FailWithAction(inCondition, inAction, inHandler, inMessage)					\
			if(inCondition)																\
			{																			\
				DebugMsg(inMessage);													\
				{ inAction; }															\
				goto inHandler;															\
			}

#else

	#define	DebugMsg(inFormat, ...)
	
	#define	FailIf(inCondition, inHandler, inMessage)									\
			if(inCondition)																\
			{																			\
				goto inHandler;															\
			}

	#define	FailWithAction(inCondition, inAction, inHandler, inMessage)					\
			if(inCondition)																\
			{																			\
				{ inAction; }															\
				goto inHandler;															\
			}

#endif

//==================================================================================================
#pragma mark -
#pragma mark SoundockDriver State
//==================================================================================================

enum
{
	kObjectID_PlugIn					= kAudioObjectPlugInObject,
	kObjectID_Box						= 2,
	kObjectID_Device					= SOUNDOCK_PRIMARY_DEVICE_OBJECT,
	kObjectID_Stream_Input				= SOUNDOCK_PRIMARY_STREAM_OBJECT,
	kObjectID_Volume_Input_Master		= SOUNDOCK_PRIMARY_VOLUME_OBJECT,
	kObjectID_Mute_Input_Master			= SOUNDOCK_PRIMARY_MUTE_OBJECT
};

// State for the plug-in and its currently published device. Device IO state is
// kept together so a device's cache, control connection and clock cannot be
// accidentally shared with another device.
#ifndef SOUNDOCK_BOX_UID
#define SOUNDOCK_BOX_UID "com.kskwtnk.soundock.box"
#endif
#ifndef SOUNDOCK_DEVICE_UID
#define SOUNDOCK_DEVICE_UID "com.kskwtnk.soundock.device"
#endif
#ifndef SOUNDOCK_DEVICE_MODEL_UID
#define SOUNDOCK_DEVICE_MODEL_UID "com.kskwtnk.soundock.device-model"
#endif
#ifndef SOUNDOCK_DEVICE_NAME_KEY
#define SOUNDOCK_DEVICE_NAME_KEY "DeviceName"
#endif

static pthread_mutex_t						gPlugIn_StateMutex				= PTHREAD_MUTEX_INITIALIZER;
static UInt32								gPlugIn_RefCount				= 0;
static AudioServerPlugInHostRef				gPlugIn_Host					= NULL;

#define										kBox_UID						SOUNDOCK_BOX_UID
static CFStringRef							gBox_Name						= NULL;
static Boolean								gBox_Acquired					= true;

#define										kDevice_UID						SOUNDOCK_DEVICE_UID
#define										kDevice_ModelUID				SOUNDOCK_DEVICE_MODEL_UID
typedef struct SoundockDriverDeviceIO
{
    uint64_t key;
    _Atomic(bool) published;
    pthread_mutex_t clock_mutex;
    UInt64 io_is_running;
    Float64 host_ticks_per_frame;
    UInt64 number_timestamps;
    UInt64 anchor_host_time;
    bool stream_active;
    Float32 input_volume;
    bool input_muted;
    SoundockDriverControlClient control;
    SoundockRouteCycleCache cycle_cache;
} SoundockDriverDeviceIO;
static SoundockDriverDeviceIO gDeviceIO = {
    .key = 1u, .published = true, .clock_mutex = PTHREAD_MUTEX_INITIALIZER, .stream_active = true};
static UInt32 gDeviceListCount = 1u;
static bool gDeviceInitialization;
static bool gDeviceStorageUnavailable;
static dispatch_queue_t gDeviceOwnerQueue;

static _Atomic(SoundockDriverDeviceIO *) gDeviceCatalog[SOUNDOCK_MAX_INPUTS];
_Static_assert(ATOMIC_POINTER_LOCK_FREE == 2, "device lookup must be lock-free");

// Non-RT, before publishing the device or starting its control connection.
// Its clock mutex must already be initialized by the owner.
static bool SoundockDriverPrepareDeviceIO(
    SoundockDriverDeviceIO *device, uint64_t key, Float64 ticksPerFrame)
{
    SoundockDriverDeviceIdentity identity;
    if (!device || !SoundockDriverIdentityForKey(key, &identity) ||
        !isfinite(ticksPerFrame) || ticksPerFrame <= 0.0)
        return false;
    device->key = key;
    atomic_init(&device->published, false);
    device->io_is_running = 0u;
    device->host_ticks_per_frame = ticksPerFrame;
    device->number_timestamps = 0u;
    device->anchor_host_time = 0u;
    device->stream_active = true;
    device->input_volume = 0.0f;
    device->input_muted = false;
    SoundockRouteCycleCacheInit(&device->cycle_cache);
    return true;
}

static bool SoundockDriverReserveDeviceKey(uint64_t key)
{
    if (key < 2u || key > SOUNDOCK_MAX_INPUTS)
        return false;
    pthread_mutex_lock(&gPlugIn_StateMutex);
    const bool available = key == (uint64_t)gDeviceListCount + 1u;
    pthread_mutex_unlock(&gPlugIn_StateMutex);
    return available;
}

// Non-RT. Device states remain valid for the driver process lifetime.
// Keys are contiguous; property enumeration reads the count under the mutex.
// The owner coordinates the complete control manifest before publication.
static bool SoundockDriverPublishDeviceIO(SoundockDriverDeviceIO *device)
{
    SoundockDriverDeviceIdentity identity;
    if (!device || device->key > SOUNDOCK_MAX_INPUTS ||
        !SoundockDriverIdentityForKey(device->key, &identity))
        return false;
    if (device->key == 1u)
        return device == &gDeviceIO;
    pthread_mutex_lock(&gPlugIn_StateMutex);
    const size_t index = (size_t)device->key - 1u;
    SoundockDriverDeviceIO *existing =
        atomic_load_explicit(&gDeviceCatalog[index], memory_order_acquire);
    if (existing && existing != device)
    {
        pthread_mutex_unlock(&gPlugIn_StateMutex);
        return false;
    }
    if (existing && atomic_load_explicit(&existing->published, memory_order_acquire))
    {
        pthread_mutex_unlock(&gPlugIn_StateMutex);
        return true;
    }
    if (device->key != (uint64_t)gDeviceListCount + 1u)
    {
        pthread_mutex_unlock(&gPlugIn_StateMutex);
        return false;
    }
    atomic_store_explicit(&gDeviceCatalog[index], device, memory_order_release);
    atomic_store_explicit(&device->published, true, memory_order_release);
    ++gDeviceListCount;
    const bool numberPrimary = gDeviceListCount == 2u;
    const bool notifyHost = !gDeviceInitialization;
    pthread_mutex_unlock(&gPlugIn_StateMutex);
    if (notifyHost && gPlugIn_Host)
    {
        const AudioObjectPropertyAddress pluginChanges[] = {
            {kAudioObjectPropertyOwnedObjects, kAudioObjectPropertyScopeGlobal,
             kAudioObjectPropertyElementMain},
            {kAudioPlugInPropertyDeviceList, kAudioObjectPropertyScopeGlobal,
             kAudioObjectPropertyElementMain}
        };
        const AudioObjectPropertyAddress boxChange = {
            kAudioBoxPropertyDeviceList, kAudioObjectPropertyScopeGlobal,
            kAudioObjectPropertyElementMain};
        gPlugIn_Host->PropertiesChanged(gPlugIn_Host, kObjectID_PlugIn, 2u, pluginChanges);
        gPlugIn_Host->PropertiesChanged(gPlugIn_Host, kObjectID_Box, 1u, &boxChange);
        if (numberPrimary)
        {
            const AudioObjectPropertyAddress nameChange = {
                kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal,
                kAudioObjectPropertyElementMain};
            gPlugIn_Host->PropertiesChanged(gPlugIn_Host, kObjectID_Device, 1u, &nameChange);
        }
    }
    return true;
}

static SoundockDriverDeviceIO *SoundockDriverFindRetainedDeviceIO(AudioObjectID deviceID)
{
    uint64_t key;
    if (!SoundockDriverKeyForDeviceObject(deviceID, &key))
        return NULL;
    if (key == 1u)
        return &gDeviceIO;
    if (key > SOUNDOCK_MAX_INPUTS)
        return NULL;
    return atomic_load_explicit(&gDeviceCatalog[key - 1u], memory_order_acquire);
}

static SoundockDriverDeviceIO *SoundockDriverFindDeviceIO(AudioObjectID deviceID)
{
    SoundockDriverDeviceIO *device = SoundockDriverFindRetainedDeviceIO(deviceID);
    return device && (device == &gDeviceIO ||
        atomic_load_explicit(&device->published, memory_order_acquire)) ? device : NULL;
}
static SoundockDriverDeviceIO *SoundockDriverFindStreamIO(AudioObjectID streamID)
{
    uint64_t key;
    SoundockDriverDeviceIdentity identity;
    if (!SoundockDriverKeyForStreamObject(streamID, &key) ||
        !SoundockDriverIdentityForKey(key, &identity))
        return NULL;
    return SoundockDriverFindDeviceIO(identity.device);
}

// Additional devices expose the same input volume/mute control classes as
// the primary device, but retain their own state and owning device ID.
static SoundockDriverDeviceIO *SoundockDriverFindAdditionalControlIO(
    AudioObjectID objectID, AudioObjectID *canonical)
{
    if (objectID < SOUNDOCK_ADDITIONAL_OBJECT_BASE)
        return NULL;
    const UInt32 offset = (objectID - SOUNDOCK_ADDITIONAL_OBJECT_BASE) %
        SOUNDOCK_ADDITIONAL_OBJECT_STRIDE;
    if (offset != 2u && offset != 3u)
        return NULL;
    SoundockDriverDeviceIO *device = SoundockDriverFindDeviceIO(objectID - offset);
    if (device && canonical)
        *canonical = offset == 2u ? kObjectID_Volume_Input_Master : kObjectID_Mute_Input_Master;
    return device;
}

// Both helpers require gPlugIn_StateMutex; they are used only for non-RT
// property queries. HAL may provide a buffer smaller than the current list.
static UInt32 SoundockDriverCopyDeviceListLocked(AudioObjectID *output, UInt32 capacity)
{
    UInt32 written = 0u;
    for (uint64_t key = 1u; key <= gDeviceListCount && written < capacity; ++key)
    {
        SoundockDriverDeviceIdentity identity;
        if (SoundockDriverIdentityForKey(key, &identity))
            output[written++] = identity.device;
    }
    return written;
}

static AudioObjectID SoundockDriverFindDeviceUIDLocked(CFStringRef uid)
{
    if (!uid || CFGetTypeID(uid) != CFStringGetTypeID())
        return kAudioObjectUnknown;
    for (uint64_t key = 1u; key <= gDeviceListCount; ++key)
    {
        SoundockDriverDeviceIdentity identity;
        CFStringRef expected = SoundockDriverCopyDeviceUID(CFSTR(kDevice_UID), key);
        if (!expected)
            continue;
        const bool matches = CFEqual(expected, uid);
        CFRelease(expected);
        if (matches && SoundockDriverIdentityForKey(key, &identity))
            return identity.device;
    }
    return kAudioObjectUnknown;
}
static Float64								gDevice_SampleRate				= 48000.0;
static const UInt32							kDevice_RingBufferSize			= 16384;
static const Float32						kVolume_MinDB					= -96.0;
static const Float32						kVolume_MaxDB					= 6.0;

// Published device keys are contiguous. Re-adding a removed last device
// restores its UID; the count is stored by the HAL host across reboots.
static CFStringRef SoundockDriverDeviceCountStorageKey(void)
{
    return CFSTR("soundock input count v1");
}

static bool SoundockDriverHasDeviceCapacity(uint64_t count)
{
    return count > 0u && count <= SOUNDOCK_MAX_INPUTS;
}

static bool SoundockDriverWriteDeviceCount(uint64_t count)
{
    if (!gPlugIn_Host || !gPlugIn_Host->WriteToStorage || count > INT64_MAX)
        return false;
    const SInt64 signedCount = (SInt64)count;
    CFNumberRef number = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt64Type, &signedCount);
    if (!number)
        return false;
    const OSStatus status = gPlugIn_Host->WriteToStorage(
        gPlugIn_Host, SoundockDriverDeviceCountStorageKey(), number);
    CFRelease(number);
    return status == noErr;
}

static bool SoundockDriverReadDeviceCount(uint64_t *count)
{
    if (!count || !gPlugIn_Host || !gPlugIn_Host->CopyFromStorage)
        return false;
    CFPropertyListRef stored = NULL;
    const OSStatus status = gPlugIn_Host->CopyFromStorage(
        gPlugIn_Host, SoundockDriverDeviceCountStorageKey(), &stored);
    if (status != noErr)
    {
        if (stored)
            CFRelease(stored);
        gDeviceStorageUnavailable = true;
        os_log_error(OS_LOG_DEFAULT, "Soundock device count storage unavailable: %d", (int)status);
        *count = 1u;
        return true;
    }
    if (!stored)
    {
        // New and single-input installs publish only input 1.
        *count = 1u;
        return true;
    }
    SInt64 value = 0;
    const bool valid = CFGetTypeID(stored) == CFNumberGetTypeID() &&
        !CFNumberIsFloatType((CFNumberRef)stored) &&
        CFNumberGetValue((CFNumberRef)stored, kCFNumberSInt64Type, &value) &&
        value > 0;
    CFRelease(stored);
    if (valid)
    {
        // Keep the stored value intact if an older development build exposed
        // more inputs. Those beyond the current limit are not published.
        if ((uint64_t)value > SOUNDOCK_MAX_INPUTS)
            os_log_error(OS_LOG_DEFAULT, "Soundock stored input count exceeds limit");
        *count = (uint64_t)value > SOUNDOCK_MAX_INPUTS ? SOUNDOCK_MAX_INPUTS : (uint64_t)value;
    }
    return valid;
}

static SoundockDriverDeviceIO *SoundockDriverAllocateDevice(uint64_t key, Float64 ticksPerFrame)
{
    SoundockDriverDeviceIO *device = calloc(1u, sizeof(*device));
    if (!device)
        return NULL;
    if (pthread_mutex_init(&device->clock_mutex, NULL) != 0)
    {
        free(device);
        return NULL;
    }
    if (!SoundockDriverPrepareDeviceIO(device, key, ticksPerFrame))
    {
        pthread_mutex_destroy(&device->clock_mutex);
        free(device);
        return NULL;
    }
    return device;
}

static void SoundockDriverDiscardUnpublishedDevice(SoundockDriverDeviceIO *device)
{
    if (!device)
        return;
    SoundockDriverControlClientStop(&device->control);
    pthread_mutex_destroy(&device->clock_mutex);
    free(device);
}

// Called only on the device-owner queue. All allocations and the catalog slot
// are prepared before any persistent or visible device change.
static bool SoundockDriverAddDevice(void)
{
    if (gDeviceStorageUnavailable)
        return false;
    pthread_mutex_lock(&gPlugIn_StateMutex);
    const size_t count = gDeviceListCount;
    pthread_mutex_unlock(&gPlugIn_StateMutex);
    const uint64_t key = (uint64_t)count + 1u;
    SoundockDriverDeviceIO *added = NULL;
    bool stored = false;
    bool started = false;
    bool announced = false;
    bool success = false;
    bool reused = false;
    uint64_t manifest[SOUNDOCK_MAX_INPUTS];
    if (!SoundockDriverHasDeviceCapacity(key) ||
        !SoundockDriverReserveDeviceKey(key))
        goto done;
    for (size_t i = 0u; i <= count; ++i)
        manifest[i] = i + 1u;
    added = atomic_load_explicit(&gDeviceCatalog[key - 1u], memory_order_acquire);
    reused = added != NULL;
    if (!added)
    {
        pthread_mutex_lock(&gDeviceIO.clock_mutex);
        const Float64 ticksPerFrame = gDeviceIO.host_ticks_per_frame;
        pthread_mutex_unlock(&gDeviceIO.clock_mutex);
        added = SoundockDriverAllocateDevice(key, ticksPerFrame);
    }
    if (!added)
        goto done;
    if (!SoundockDriverWriteDeviceCount(key))
        goto done;
    stored = true;
    if (!SoundockDriverControlClientUpdateManifest(&gDeviceIO.control, manifest, count + 1u))
        goto rollback;
    announced = true;
    if (reused)
        SoundockDriverControlClientResume(&added->control);
    else
    {
        if (!SoundockDriverControlClientStartWithManifest(
                &added->control, key, manifest, count + 1u))
            goto rollback;
        started = true;
    }
    if (!SoundockDriverPublishDeviceIO(added))
        goto rollback;
    success = true;
    goto done;

rollback:
    if (reused && announced)
        SoundockDriverControlClientSuspend(&added->control);
    if (announced &&
        !SoundockDriverControlClientUpdateManifest(&gDeviceIO.control, manifest, count))
        os_log_error(OS_LOG_DEFAULT, "Soundock failed to restore device topology");
    if (stored && !SoundockDriverWriteDeviceCount((uint64_t)count))
        os_log_error(OS_LOG_DEFAULT, "Soundock failed to restore persisted device count");
done:
    if (!success && added && !reused)
    {
        if (!started)
            memset(&added->control, 0, sizeof(added->control));
        SoundockDriverDiscardUnpublishedDevice(added);
    }
    return success;
}

// Device state and its control endpoint stay alive until driver exit. This
// avoids invalidating pointers already held by HAL callbacks and permits the
// same UID to be published again. Idle HAL registrations do not prevent
// removal; StartIO and registration serialize with this transaction.
static bool SoundockDriverRemoveLastDevice(void)
{
    if (gDeviceStorageUnavailable)
        return false;
    pthread_mutex_lock(&gPlugIn_StateMutex);
    const UInt32 count = gDeviceListCount;
    if (count <= 1u)
    {
        pthread_mutex_unlock(&gPlugIn_StateMutex);
        return false;
    }
    SoundockDriverDeviceIO *device =
        atomic_load_explicit(&gDeviceCatalog[count - 1u], memory_order_acquire);
    if (!device || device->io_is_running)
    {
        pthread_mutex_unlock(&gPlugIn_StateMutex);
        return false;
    }
    uint64_t manifest[SOUNDOCK_MAX_INPUTS];
    for (UInt32 i = 0u; i < count - 1u; ++i)
        manifest[i] = i + 1u;
    if (!SoundockDriverWriteDeviceCount(count - 1u))
    {
        pthread_mutex_unlock(&gPlugIn_StateMutex);
        return false;
    }
    SoundockDriverControlClientSuspend(&device->control);
    if (!SoundockDriverControlClientUpdateManifest(&gDeviceIO.control, manifest, count - 1u))
    {
        SoundockDriverControlClientResume(&device->control);
        if (!SoundockDriverWriteDeviceCount(count))
            os_log_error(OS_LOG_DEFAULT, "Soundock failed to restore persisted device count");
        pthread_mutex_unlock(&gPlugIn_StateMutex);
        return false;
    }
    atomic_store_explicit(&device->published, false, memory_order_release);
    --gDeviceListCount;
    const bool unnumberPrimary = gDeviceListCount == 1u;
    pthread_mutex_unlock(&gPlugIn_StateMutex);
    if (gPlugIn_Host)
    {
        const AudioObjectPropertyAddress pluginChanges[] = {
            {kAudioObjectPropertyOwnedObjects, kAudioObjectPropertyScopeGlobal,
             kAudioObjectPropertyElementMain},
            {kAudioPlugInPropertyDeviceList, kAudioObjectPropertyScopeGlobal,
             kAudioObjectPropertyElementMain}
        };
        const AudioObjectPropertyAddress boxChange = {
            kAudioBoxPropertyDeviceList, kAudioObjectPropertyScopeGlobal,
            kAudioObjectPropertyElementMain};
        gPlugIn_Host->PropertiesChanged(gPlugIn_Host, kObjectID_PlugIn, 2u, pluginChanges);
        gPlugIn_Host->PropertiesChanged(gPlugIn_Host, kObjectID_Box, 1u, &boxChange);
        if (unnumberPrimary)
        {
            const AudioObjectPropertyAddress nameChange = {
                kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal,
                kAudioObjectPropertyElementMain};
            gPlugIn_Host->PropertiesChanged(gPlugIn_Host, kObjectID_Device, 1u, &nameChange);
        }
    }
    return true;
}

static void SoundockDriverRequestRemoveLastDevice(void *context)
{
    dispatch_queue_t queue = context;
    if (queue)
        dispatch_async(queue, ^{
            if (!SoundockDriverRemoveLastDevice())
                os_log_error(OS_LOG_DEFAULT, "Soundock could not remove the last input device");
        });
}

static void SoundockDriverRequestAddDevice(void *context)
{
    dispatch_queue_t queue = context;
    if (queue)
        dispatch_async(queue, ^{
            if (!SoundockDriverAddDevice())
                os_log_error(OS_LOG_DEFAULT, "Soundock could not add an input device");
        });
}

// Restore the persisted catalog before Initialize returns, so HAL's initial
// property scan sees a complete list and no add notifications are required.
static bool SoundockDriverStartStoredDevices(Float64 ticksPerFrame)
{
    uint64_t storedCount = 0u;
    if (!SoundockDriverReadDeviceCount(&storedCount) ||
        storedCount > SIZE_MAX / sizeof(uint64_t) ||
        storedCount > SIZE_MAX / sizeof(SoundockDriverDeviceIO *))
        return false;
    const size_t count = (size_t)storedCount;
    uint64_t *manifest = calloc(count, sizeof(*manifest));
    SoundockDriverDeviceIO **devices = calloc(count, sizeof(*devices));
    if (!manifest || !devices)
    {
        free(manifest);
        free(devices);
        return false;
    }
    for (size_t i = 0u; i < count; ++i)
        manifest[i] = i + 1u;
    devices[0] = &gDeviceIO;
    bool success = true;
    pthread_mutex_lock(&gPlugIn_StateMutex);
    gDeviceInitialization = true;
    pthread_mutex_unlock(&gPlugIn_StateMutex);
    for (size_t i = 1u; i < count; ++i)
    {
        if (!SoundockDriverReserveDeviceKey(manifest[i]))
        {
            success = false;
            break;
        }
        SoundockDriverDeviceIO *device =
            SoundockDriverAllocateDevice(manifest[i], ticksPerFrame);
        if (!device)
        {
            success = false;
            break;
        }
        if (!SoundockDriverPublishDeviceIO(device))
        {
            SoundockDriverDiscardUnpublishedDevice(device);
            success = false;
            break;
        }
        devices[i] = device;
    }
    pthread_mutex_lock(&gPlugIn_StateMutex);
    gDeviceInitialization = false;
    pthread_mutex_unlock(&gPlugIn_StateMutex);
    size_t started = 0u;
    if (success)
    {
        for (; started < count; ++started)
            if (!SoundockDriverControlClientStartWithManifest(
                    &devices[started]->control, manifest[started], manifest, count))
            {
                success = false;
                break;
            }
    }
    if (success)
    {
        SoundockDriverControlClientSetAddDeviceHandler(
            &gDeviceIO.control, SoundockDriverRequestAddDevice, gDeviceOwnerQueue);
        SoundockDriverControlClientSetRemoveLastDeviceHandler(
            &gDeviceIO.control, SoundockDriverRequestRemoveLastDevice, gDeviceOwnerQueue);
    }
    else
        for (size_t i = 0u; i < started; ++i)
            SoundockDriverControlClientStop(&devices[i]->control);
    free(manifest);
    free(devices);
    return success;
}

//==================================================================================================
#pragma mark -
#pragma mark AudioServerPlugInDriverInterface Implementation
//==================================================================================================

#pragma mark Prototypes

//	Entry points for the COM methods
void*				SoundockDriver_Create(CFAllocatorRef inAllocator, CFUUIDRef inRequestedTypeUUID);
static HRESULT		SoundockDriver_QueryInterface(void* inDriver, REFIID inUUID, LPVOID* outInterface);
static ULONG		SoundockDriver_AddRef(void* inDriver);
static ULONG		SoundockDriver_Release(void* inDriver);
static OSStatus		SoundockDriver_Initialize(AudioServerPlugInDriverRef inDriver, AudioServerPlugInHostRef inHost);
static OSStatus		SoundockDriver_CreateDevice(AudioServerPlugInDriverRef inDriver, CFDictionaryRef inDescription, const AudioServerPlugInClientInfo* inClientInfo, AudioObjectID* outDeviceObjectID);
static OSStatus		SoundockDriver_DestroyDevice(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID);
static OSStatus		SoundockDriver_AddDeviceClient(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, const AudioServerPlugInClientInfo* inClientInfo);
static OSStatus		SoundockDriver_RemoveDeviceClient(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, const AudioServerPlugInClientInfo* inClientInfo);
static OSStatus		SoundockDriver_PerformDeviceConfigurationChange(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt64 inChangeAction, void* inChangeInfo);
static OSStatus		SoundockDriver_AbortDeviceConfigurationChange(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt64 inChangeAction, void* inChangeInfo);
static Boolean		SoundockDriver_HasProperty(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress);
static OSStatus		SoundockDriver_IsPropertySettable(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, Boolean* outIsSettable);
static OSStatus		SoundockDriver_GetPropertyDataSize(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32* outDataSize);
static OSStatus		SoundockDriver_GetPropertyData(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32 inDataSize, UInt32* outDataSize, void* outData);
static OSStatus		SoundockDriver_SetPropertyData(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32 inDataSize, const void* inData);
static OSStatus		SoundockDriver_StartIO(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID);
static OSStatus		SoundockDriver_StopIO(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID);
static OSStatus		SoundockDriver_GetZeroTimeStamp(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID, Float64* outSampleTime, UInt64* outHostTime, UInt64* outSeed);
static OSStatus		SoundockDriver_WillDoIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID, UInt32 inOperationID, Boolean* outWillDo, Boolean* outWillDoInPlace);
static OSStatus		SoundockDriver_BeginIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID, UInt32 inOperationID, UInt32 inIOBufferFrameSize, const AudioServerPlugInIOCycleInfo* inIOCycleInfo);
static OSStatus		SoundockDriver_DoIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, AudioObjectID inStreamObjectID, UInt32 inClientID, UInt32 inOperationID, UInt32 inIOBufferFrameSize, const AudioServerPlugInIOCycleInfo* inIOCycleInfo, void* ioMainBuffer, void* ioSecondaryBuffer);
static OSStatus		SoundockDriver_EndIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID, UInt32 inOperationID, UInt32 inIOBufferFrameSize, const AudioServerPlugInIOCycleInfo* inIOCycleInfo);

#pragma mark The Interface

static AudioServerPlugInDriverInterface	gAudioServerPlugInDriverInterface =
{
	NULL,
	SoundockDriver_QueryInterface,
	SoundockDriver_AddRef,
	SoundockDriver_Release,
	SoundockDriver_Initialize,
	SoundockDriver_CreateDevice,
	SoundockDriver_DestroyDevice,
	SoundockDriver_AddDeviceClient,
	SoundockDriver_RemoveDeviceClient,
	SoundockDriver_PerformDeviceConfigurationChange,
	SoundockDriver_AbortDeviceConfigurationChange,
	SoundockDriver_HasProperty,
	SoundockDriver_IsPropertySettable,
	SoundockDriver_GetPropertyDataSize,
	SoundockDriver_GetPropertyData,
	SoundockDriver_SetPropertyData,
	SoundockDriver_StartIO,
	SoundockDriver_StopIO,
	SoundockDriver_GetZeroTimeStamp,
	SoundockDriver_WillDoIOOperation,
	SoundockDriver_BeginIOOperation,
	SoundockDriver_DoIOOperation,
	SoundockDriver_EndIOOperation
};
static AudioServerPlugInDriverInterface*	gAudioServerPlugInDriverInterfacePtr	= &gAudioServerPlugInDriverInterface;
static AudioServerPlugInDriverRef			gAudioServerPlugInDriverRef				= &gAudioServerPlugInDriverInterfacePtr;

#pragma mark Factory

void*	SoundockDriver_Create(CFAllocatorRef inAllocator, CFUUIDRef inRequestedTypeUUID)
{
	//	This is the CFPlugIn factory function. Its job is to create the implementation for the given
	//	type provided that the type is supported. Because this driver is simple and all its
	//	initialization is handled via static iniitalization when the bundle is loaded, all that
	//	needs to be done is to return the AudioServerPlugInDriverRef that points to the driver's
	//	interface. A more complicated driver would create any base line objects it needs to satisfy
	//	the IUnknown methods that are used to discover that actual interface to talk to the driver.
	//	The majority of the driver's initilization should be handled in the Initialize() method of
	//	the driver's AudioServerPlugInDriverInterface.
	
	#pragma unused(inAllocator)
    void* theAnswer = NULL;
    if(CFEqual(inRequestedTypeUUID, kAudioServerPlugInTypeUUID))
    {
		theAnswer = gAudioServerPlugInDriverRef;
    }
    return theAnswer;
}

#pragma mark Inheritence

static HRESULT	SoundockDriver_QueryInterface(void* inDriver, REFIID inUUID, LPVOID* outInterface)
{
	//	This function is called by the HAL to get the interface to talk to the plug-in through.
	//	AudioServerPlugIns are required to support the IUnknown interface and the
	//	AudioServerPlugInDriverInterface. As it happens, all interfaces must also provide the
	//	IUnknown interface, so we can always just return the single interface we made with
	//	gAudioServerPlugInDriverInterfacePtr regardless of which one is asked for.

	//	declare the local variables
	HRESULT theAnswer = 0;
	CFUUIDRef theRequestedUUID = NULL;
	
	//	validate the arguments
	FailWithAction(inDriver != gAudioServerPlugInDriverRef, theAnswer = kAudioHardwareBadObjectError, Done, "SoundockDriver_QueryInterface: bad driver reference");
	FailWithAction(outInterface == NULL, theAnswer = kAudioHardwareIllegalOperationError, Done, "SoundockDriver_QueryInterface: no place to store the returned interface");

	//	make a CFUUIDRef from inUUID
	theRequestedUUID = CFUUIDCreateFromUUIDBytes(NULL, inUUID);
	FailWithAction(theRequestedUUID == NULL, theAnswer = kAudioHardwareIllegalOperationError, Done, "SoundockDriver_QueryInterface: failed to create the CFUUIDRef");

	//	AudioServerPlugIns only support two interfaces, IUnknown (which has to be supported by all
	//	CFPlugIns and AudioServerPlugInDriverInterface (which is the actual interface the HAL will
	//	use).
	if(CFEqual(theRequestedUUID, IUnknownUUID) || CFEqual(theRequestedUUID, kAudioServerPlugInDriverInterfaceUUID))
	{
		pthread_mutex_lock(&gPlugIn_StateMutex);
		++gPlugIn_RefCount;
		pthread_mutex_unlock(&gPlugIn_StateMutex);
		*outInterface = gAudioServerPlugInDriverRef;
	}
	else
	{
		theAnswer = E_NOINTERFACE;
	}
	
	//	make sure to release the UUID we created
	CFRelease(theRequestedUUID);
		
Done:
	return theAnswer;
}

static ULONG	SoundockDriver_AddRef(void* inDriver)
{
	//	This call returns the resulting reference count after the increment.
	
	//	declare the local variables
	ULONG theAnswer = 0;
	
	//	check the arguments
	FailIf(inDriver != gAudioServerPlugInDriverRef, Done, "SoundockDriver_AddRef: bad driver reference");

	//	decrement the refcount
	pthread_mutex_lock(&gPlugIn_StateMutex);
	if(gPlugIn_RefCount < UINT32_MAX)
	{
		++gPlugIn_RefCount;
	}
	theAnswer = gPlugIn_RefCount;
	pthread_mutex_unlock(&gPlugIn_StateMutex);

Done:
	return theAnswer;
}

static ULONG	SoundockDriver_Release(void* inDriver)
{
	//	This call returns the resulting reference count after the decrement.

	//	declare the local variables
	ULONG theAnswer = 0;
	
	//	check the arguments
	FailIf(inDriver != gAudioServerPlugInDriverRef, Done, "SoundockDriver_Release: bad driver reference");

	//	increment the refcount
	pthread_mutex_lock(&gPlugIn_StateMutex);
	if(gPlugIn_RefCount > 0)
	{
		--gPlugIn_RefCount;
		//	Note that we don't do anything special if the refcount goes to zero as the HAL
		//	will never fully release a plug-in it opens. We keep managing the refcount so that
		//	the API semantics are correct though.
	}
	theAnswer = gPlugIn_RefCount;
	pthread_mutex_unlock(&gPlugIn_StateMutex);

Done:
	return theAnswer;
}

#pragma mark Basic Operations

static OSStatus	SoundockDriver_Initialize(AudioServerPlugInDriverRef inDriver, AudioServerPlugInHostRef inHost)
{
	//	The job of this method is, as the name implies, to get the driver initialized. One specific
	//	thing that needs to be done is to store the AudioServerPlugInHostRef so that it can be used
	//	later. Note that when this call returns, the HAL will scan the various lists the driver
	//	maintains (such as the device list) to get the inital set of objects the driver is
	//	publishing. So, there is no need to notifiy the HAL about any objects created as part of the
	//	execution of this method.

	//	declare the local variables
	OSStatus theAnswer = 0;
	
	//	check the arguments
	FailWithAction(inDriver != gAudioServerPlugInDriverRef, theAnswer = kAudioHardwareBadObjectError, Done, "SoundockDriver_Initialize: bad driver reference");
	
	//	store the AudioServerPlugInHostRef
	gPlugIn_Host = inHost;
	
	//	initialize the box acquired property from the settings
	CFPropertyListRef theSettingsData = NULL;
	gPlugIn_Host->CopyFromStorage(gPlugIn_Host, CFSTR("box acquired"), &theSettingsData);
	if(theSettingsData != NULL)
	{
		if(CFGetTypeID(theSettingsData) == CFBooleanGetTypeID())
		{
			gBox_Acquired = CFBooleanGetValue((CFBooleanRef)theSettingsData);
		}
		else if(CFGetTypeID(theSettingsData) == CFNumberGetTypeID())
		{
			SInt32 theValue = 0;
			CFNumberGetValue((CFNumberRef)theSettingsData, kCFNumberSInt32Type, &theValue);
			gBox_Acquired = theValue ? 1 : 0;
		}
		CFRelease(theSettingsData);
	}
	
	//	initialize the box name from the settings
	gPlugIn_Host->CopyFromStorage(gPlugIn_Host, CFSTR("box acquired"), &theSettingsData);
	if(theSettingsData != NULL)
	{
		if(CFGetTypeID(theSettingsData) == CFStringGetTypeID())
		{
			gBox_Name = (CFStringRef)theSettingsData;
			CFRetain(gBox_Name);
		}
		CFRelease(theSettingsData);
	}
	
	//	set the box name directly as a last resort
	if(gBox_Name == NULL)
	{
		gBox_Name = CFSTR("Null Box");
	}
	
	//	calculate the host ticks per frame
	struct mach_timebase_info theTimeBaseInfo;
	mach_timebase_info(&theTimeBaseInfo);
	Float64 theHostClockFrequency = (Float64)theTimeBaseInfo.denom / (Float64)theTimeBaseInfo.numer;
	theHostClockFrequency *= 1000000000.0;
	FailWithAction(!SoundockDriverPrepareDeviceIO(
		&gDeviceIO, 1u, theHostClockFrequency / gDevice_SampleRate),
		theAnswer = kAudioHardwareUnspecifiedError, Done, "SoundockDriver_Initialize: invalid device clock");
	gDeviceOwnerQueue = dispatch_queue_create("com.kskwtnk.soundock.driver-devices", DISPATCH_QUEUE_SERIAL);
	FailWithAction(gDeviceOwnerQueue == NULL, theAnswer = kAudioHardwareUnspecifiedError, Done, "SoundockDriver_Initialize: cannot create device queue");
	if(!SoundockDriverStartStoredDevices(theHostClockFrequency / gDevice_SampleRate))
	{
		dispatch_release(gDeviceOwnerQueue);
		gDeviceOwnerQueue = NULL;
		theAnswer = kAudioHardwareUnspecifiedError;
		goto Done;
	}
	
Done:
	return theAnswer;
}

static OSStatus	SoundockDriver_CreateDevice(AudioServerPlugInDriverRef inDriver, CFDictionaryRef inDescription, const AudioServerPlugInClientInfo* inClientInfo, AudioObjectID* outDeviceObjectID)
{
	//	This method is used to tell a driver that implements the Transport Manager semantics to
	//	create an AudioEndpointDevice from a set of AudioEndpoints. Since this driver is not a
	//	Transport Manager, we just check the arguments and return
	//	kAudioHardwareUnsupportedOperationError.
	
	#pragma unused(inDescription, inClientInfo, outDeviceObjectID)
	
	//	declare the local variables
	OSStatus theAnswer = kAudioHardwareUnsupportedOperationError;
	
	//	check the arguments
	FailWithAction(inDriver != gAudioServerPlugInDriverRef, theAnswer = kAudioHardwareBadObjectError, Done, "SoundockDriver_CreateDevice: bad driver reference");

Done:
	return theAnswer;
}

static OSStatus	SoundockDriver_DestroyDevice(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID)
{
	//	This method is used to tell a driver that implements the Transport Manager semantics to
	//	destroy an AudioEndpointDevice. Since this driver is not a Transport Manager, we just check
	//	the arguments and return kAudioHardwareUnsupportedOperationError.
	
	#pragma unused(inDeviceObjectID)
	
	//	declare the local variables
	OSStatus theAnswer = kAudioHardwareUnsupportedOperationError;
	
	//	check the arguments
	FailWithAction(inDriver != gAudioServerPlugInDriverRef, theAnswer = kAudioHardwareBadObjectError, Done, "SoundockDriver_DestroyDevice: bad driver reference");

Done:
	return theAnswer;
}

static OSStatus	SoundockDriver_AddDeviceClient(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, const AudioServerPlugInClientInfo* inClientInfo)
{
    // Register identity on the non-RT serialized control queue.
	//	declare the local variables
	OSStatus theAnswer = 0;
    SoundockDriverDeviceIO *device = SoundockDriverFindDeviceIO(inDeviceObjectID);
	
	//	check the arguments
	FailWithAction(inDriver != gAudioServerPlugInDriverRef, theAnswer = kAudioHardwareBadObjectError, Done, "SoundockDriver_AddDeviceClient: bad driver reference");
	FailWithAction(device == NULL, theAnswer = kAudioHardwareBadObjectError, Done, "SoundockDriver_AddDeviceClient: bad device ID");

	if(inClientInfo) {
        pthread_mutex_lock(&gPlugIn_StateMutex);
        if (device->key != 1u && !atomic_load_explicit(&device->published, memory_order_acquire))
            theAnswer = kAudioHardwareBadObjectError;
        else
            SoundockDriverControlClientAdd(&device->control,
                inClientInfo->mClientID, inClientInfo->mProcessID);
        pthread_mutex_unlock(&gPlugIn_StateMutex);
    }

Done:
	return theAnswer;
}

static OSStatus	SoundockDriver_RemoveDeviceClient(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, const AudioServerPlugInClientInfo* inClientInfo)
{
    // Removing identity revokes delivery before this call returns.
	//	declare the local variables
	OSStatus theAnswer = 0;
    // HAL can release an idle registration after the device is unpublished.
    SoundockDriverDeviceIO *device = SoundockDriverFindRetainedDeviceIO(inDeviceObjectID);
	
	//	check the arguments
	FailWithAction(inDriver != gAudioServerPlugInDriverRef, theAnswer = kAudioHardwareBadObjectError, Done, "SoundockDriver_RemoveDeviceClient: bad driver reference");
	FailWithAction(device == NULL, theAnswer = kAudioHardwareBadObjectError, Done, "SoundockDriver_RemoveDeviceClient: bad device ID");

	if(inClientInfo) {
        pthread_mutex_lock(&gPlugIn_StateMutex);
        SoundockDriverControlClientRemove(&device->control, inClientInfo->mClientID);
        pthread_mutex_unlock(&gPlugIn_StateMutex);
    }

Done:
	return theAnswer;
}

static OSStatus	SoundockDriver_PerformDeviceConfigurationChange(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt64 inChangeAction, void* inChangeInfo)
{
	//	This method is called to tell the device that it can perform the configuation change that it
	//	had requested via a call to the host method, RequestDeviceConfigurationChange(). The
	//	arguments, inChangeAction and inChangeInfo are the same as what was passed to
	//	RequestDeviceConfigurationChange().
	//
	//	The HAL guarantees that IO will be stopped while this method is in progress. The HAL will
	//	also handle figuring out exactly what changed for the non-control related properties. This
	//	means that the only notifications that would need to be sent here would be for either
	//	custom properties the HAL doesn't know about or for controls.
	//
	//	For the device implemented by this driver, only sample rate changes go through this process
	//	as it is the only state that can be changed for the device that isn't a control. For this
	//	change, the new sample rate is passed in the inChangeAction argument.
	
	#pragma unused(inChangeInfo)

	//	declare the local variables
	OSStatus theAnswer = 0;
	SoundockDriverDeviceIO *device = SoundockDriverFindDeviceIO(inDeviceObjectID);
	
	//	check the arguments
	FailWithAction(inDriver != gAudioServerPlugInDriverRef, theAnswer = kAudioHardwareBadObjectError, Done, "SoundockDriver_PerformDeviceConfigurationChange: bad driver reference");
	FailWithAction(device == NULL, theAnswer = kAudioHardwareBadObjectError, Done, "SoundockDriver_PerformDeviceConfigurationChange: bad device ID");
	FailWithAction(inChangeAction != 48000, theAnswer = kAudioHardwareBadObjectError, Done, "SoundockDriver_PerformDeviceConfigurationChange: bad sample rate");
	
	//	lock the state mutex
	pthread_mutex_lock(&gPlugIn_StateMutex);
	
	//	change the sample rate
	gDevice_SampleRate = inChangeAction;
	
	//	recalculate the state that depends on the sample rate
	struct mach_timebase_info theTimeBaseInfo;
	mach_timebase_info(&theTimeBaseInfo);
	Float64 theHostClockFrequency = (Float64)theTimeBaseInfo.denom / (Float64)theTimeBaseInfo.numer;
	theHostClockFrequency *= 1000000000.0;
	pthread_mutex_lock(&device->clock_mutex);
	device->host_ticks_per_frame = theHostClockFrequency / gDevice_SampleRate;
	pthread_mutex_unlock(&device->clock_mutex);

	//	unlock the state mutex
	pthread_mutex_unlock(&gPlugIn_StateMutex);
	
Done:
	return theAnswer;
}

static OSStatus	SoundockDriver_AbortDeviceConfigurationChange(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt64 inChangeAction, void* inChangeInfo)
{
	//	This method is called to tell the driver that a request for a config change has been denied.
	//	This provides the driver an opportunity to clean up any state associated with the request.
	//	For this driver, an aborted config change requires no action. So we just check the arguments
	//	and return

	#pragma unused(inChangeAction, inChangeInfo)

	//	declare the local variables
	OSStatus theAnswer = 0;
	
	//	check the arguments
	FailWithAction(inDriver != gAudioServerPlugInDriverRef, theAnswer = kAudioHardwareBadObjectError, Done, "SoundockDriver_PerformDeviceConfigurationChange: bad driver reference");
	FailWithAction(SoundockDriverFindDeviceIO(inDeviceObjectID) == NULL, theAnswer = kAudioHardwareBadObjectError, Done, "SoundockDriver_PerformDeviceConfigurationChange: bad device ID");

Done:
	return theAnswer;
}

#pragma mark Property Operations

// One definition per object/selector. HasProperty intentionally has narrower
// scope/element checks for a few device properties than the other entry points;
// retain that published behavior rather than silently changing the HAL contract.
enum SoundockPropertyObjectKind
{
    kPropertyPlugIn = 1u << 0,
    kPropertyBox = 1u << 1,
    kPropertyDevice = 1u << 2,
    kPropertyStream = 1u << 3,
    kPropertyVolume = 1u << 4,
    kPropertyMute = 1u << 5,
    kPropertyControls = kPropertyVolume | kPropertyMute,
    kPropertyAll = kPropertyPlugIn | kPropertyBox | kPropertyDevice |
                   kPropertyStream | kPropertyControls
};

enum SoundockPropertyValue
{
    kValueWord,
    kValueString,
    kValueBaseClass,
    kValueClass,
    kValueOwner,
    kValueName,
    kValueElementName,
    kValueObjects,
    kValueTranslateBox,
    kValueTranslateDevice,
    kValueBoxUID,
    kValueDeviceUID,
    kValueAcquired,
    kValueRunning,
    kValueRate,
    kValueRates,
    kValueStereoChannels,
    kValueLayout,
    kValueStreamActive,
    kValueFormat,
    kValueFormats,
    kValueScalar,
    kValueDecibels,
    kValueDecibelRange,
    kValueScalarToDecibels,
    kValueDecibelsToScalar,
    kValueMuted
};

enum SoundockPropertySetter
{
    kSetNone,
    kSetBoxName,
    kSetIdentify,
    kSetAcquired,
    kSetRate,
    kSetStreamActive,
    kSetFormat,
    kSetScalar,
    kSetDecibels,
    kSetMuted
};

enum SoundockPropertyHasRestriction
{
    kHasAnyAddress,
    kHasInputScope,
    kHasChannelElement
};

typedef struct SoundockProperty
{
    unsigned objects;
    AudioObjectPropertySelector selector;
    UInt32 size;
    enum SoundockPropertyValue value;
    UInt32 word;
    CFStringRef string;
    enum SoundockPropertySetter setter;
    enum SoundockPropertyHasRestriction has_restriction;
} SoundockProperty;

typedef struct SoundockPropertyObject
{
    unsigned kind;
    SoundockDriverDeviceIO *device;
    SoundockDriverDeviceIdentity identity;
} SoundockPropertyObject;

// Fixed values and sizes are data. Variable lists and stateful values use the
// small handlers below; no allocation or property dispatch is added to IO.
static const SoundockProperty gProperties[] = {
    {.objects = kPropertyAll, .selector = kAudioObjectPropertyBaseClass,
        .size = sizeof(AudioClassID), .value = kValueBaseClass
    },
    {.objects = kPropertyAll, .selector = kAudioObjectPropertyClass,
        .size = sizeof(AudioClassID), .value = kValueClass
    },
    {.objects = kPropertyAll, .selector = kAudioObjectPropertyOwner,
        .size = sizeof(AudioObjectID), .value = kValueOwner
    },
    {.objects = kPropertyAll, .selector = kAudioObjectPropertyOwnedObjects,
        .size = 0, .value = kValueObjects
    },
    {.objects = kPropertyPlugIn | kPropertyBox, .selector = kAudioObjectPropertyManufacturer,
        .size = sizeof(CFStringRef), .value = kValueString,
        .string = CFSTR("Apple Inc.")
    },
    {.objects = kPropertyDevice, .selector = kAudioObjectPropertyManufacturer,
        .size = sizeof(CFStringRef), .value = kValueString,
        .string = CFSTR("ManufacturerName")
    },
    {.objects = kPropertyPlugIn, .selector = kAudioPlugInPropertyBoxList,
        .size = sizeof(AudioObjectID), .value = kValueObjects
    },
    {.objects = kPropertyPlugIn, .selector = kAudioPlugInPropertyTranslateUIDToBox,
        .size = sizeof(AudioObjectID), .value = kValueTranslateBox
    },
    {.objects = kPropertyPlugIn, .selector = kAudioPlugInPropertyDeviceList,
        .size = 0, .value = kValueObjects
    },
    {.objects = kPropertyPlugIn, .selector = kAudioPlugInPropertyTranslateUIDToDevice,
        .size = sizeof(AudioObjectID), .value = kValueTranslateDevice
    },
    {.objects = kPropertyPlugIn, .selector = kAudioPlugInPropertyResourceBundle,
        .size = sizeof(CFStringRef), .value = kValueString,
        .string = CFSTR("")
    },
    {.objects = kPropertyBox, .selector = kAudioObjectPropertyName,
        .size = sizeof(CFStringRef), .value = kValueName,
        .setter = kSetBoxName
    },
    {.objects = kPropertyBox, .selector = kAudioObjectPropertyModelName,
        .size = sizeof(CFStringRef), .value = kValueString,
        .string = CFSTR("Null Model")
    },
    {.objects = kPropertyBox, .selector = kAudioObjectPropertyIdentify,
        .size = sizeof(UInt32), .value = kValueWord,
        .setter = kSetIdentify
    },
    {.objects = kPropertyBox, .selector = kAudioObjectPropertySerialNumber,
        .size = sizeof(CFStringRef), .value = kValueString,
        .string = CFSTR("00000001")
    },
    {.objects = kPropertyBox, .selector = kAudioObjectPropertyFirmwareVersion,
        .size = sizeof(CFStringRef), .value = kValueString,
        .string = CFSTR("1.0")
    },
    {.objects = kPropertyBox, .selector = kAudioBoxPropertyBoxUID,
        .size = sizeof(CFStringRef), .value = kValueBoxUID
    },
    {.objects = kPropertyBox | kPropertyDevice, .selector = kAudioBoxPropertyTransportType,
        .size = sizeof(UInt32), .value = kValueWord,
        .word = kAudioDeviceTransportTypeVirtual
    },
    {.objects = kPropertyBox, .selector = kAudioBoxPropertyHasAudio,
        .size = sizeof(UInt32), .value = kValueWord,
        .word = 1
    },
    {.objects = kPropertyBox, .selector = kAudioBoxPropertyHasVideo,
        .size = sizeof(UInt32), .value = kValueWord
    },
    {.objects = kPropertyBox, .selector = kAudioBoxPropertyHasMIDI,
        .size = sizeof(UInt32), .value = kValueWord
    },
    {.objects = kPropertyBox, .selector = kAudioBoxPropertyIsProtected,
        .size = sizeof(UInt32), .value = kValueWord
    },
    {.objects = kPropertyBox, .selector = kAudioBoxPropertyAcquired,
        .size = sizeof(UInt32), .value = kValueAcquired,
        .setter = kSetAcquired
    },
    {.objects = kPropertyBox, .selector = kAudioBoxPropertyAcquisitionFailed,
        .size = sizeof(UInt32), .value = kValueWord
    },
    {.objects = kPropertyBox, .selector = kAudioBoxPropertyDeviceList,
        .size = 0, .value = kValueObjects
    },
    {.objects = kPropertyDevice, .selector = kAudioObjectPropertyName,
        .size = sizeof(CFStringRef), .value = kValueName
    },
    {.objects = kPropertyDevice, .selector = kAudioObjectPropertyElementName,
        .size = sizeof(CFStringRef), .value = kValueElementName,
        .has_restriction = kHasChannelElement
    },
    {.objects = kPropertyDevice, .selector = kAudioDevicePropertyDeviceUID,
        .size = sizeof(CFStringRef), .value = kValueDeviceUID
    },
    {.objects = kPropertyDevice, .selector = kAudioDevicePropertyModelUID,
        .size = sizeof(CFStringRef), .value = kValueString,
        .string = CFSTR(kDevice_ModelUID)
    },
    {.objects = kPropertyDevice, .selector = kAudioDevicePropertyRelatedDevices,
        .size = sizeof(AudioObjectID), .value = kValueObjects
    },
    {.objects = kPropertyDevice, .selector = kAudioDevicePropertyClockDomain,
        .size = sizeof(UInt32), .value = kValueWord
    },
    {.objects = kPropertyDevice, .selector = kAudioDevicePropertyDeviceIsAlive,
        .size = sizeof(UInt32), .value = kValueWord,
        .word = 1
    },
    {.objects = kPropertyDevice, .selector = kAudioDevicePropertyDeviceIsRunning,
        .size = sizeof(UInt32), .value = kValueRunning
    },
    {.objects = kPropertyDevice, .selector = kAudioDevicePropertyDeviceCanBeDefaultDevice,
        .size = sizeof(UInt32), .value = kValueWord,
        .word = 1, .has_restriction = kHasInputScope
    },
    {.objects = kPropertyDevice, .selector = kAudioDevicePropertyDeviceCanBeDefaultSystemDevice,
        .size = sizeof(UInt32), .value = kValueWord,
        .has_restriction = kHasInputScope
    },
    {.objects = kPropertyDevice, .selector = kAudioDevicePropertyLatency,
        .size = sizeof(UInt32), .value = kValueWord,
        .has_restriction = kHasInputScope
    },
    {.objects = kPropertyDevice, .selector = kAudioDevicePropertyStreams,
        .size = 0, .value = kValueObjects
    },
    {.objects = kPropertyDevice, .selector = kAudioObjectPropertyControlList,
        .size = 2u * sizeof(AudioObjectID), .value = kValueObjects
    },
    {.objects = kPropertyDevice, .selector = kAudioDevicePropertySafetyOffset,
        .size = sizeof(UInt32), .value = kValueWord,
        .has_restriction = kHasInputScope
    },
    {.objects = kPropertyDevice, .selector = kAudioDevicePropertyNominalSampleRate,
        .size = sizeof(Float64), .value = kValueRate,
        .setter = kSetRate
    },
    {.objects = kPropertyDevice, .selector = kAudioDevicePropertyAvailableNominalSampleRates,
        .size = sizeof(AudioValueRange), .value = kValueRates
    },
    {.objects = kPropertyDevice, .selector = kAudioDevicePropertyIsHidden,
        .size = sizeof(UInt32), .value = kValueWord
    },
    {.objects = kPropertyDevice, .selector = kAudioDevicePropertyPreferredChannelsForStereo,
        .size = 2u * sizeof(UInt32), .value = kValueStereoChannels,
        .has_restriction = kHasInputScope
    },
    {.objects = kPropertyDevice, .selector = kAudioDevicePropertyPreferredChannelLayout,
        .size = offsetof(AudioChannelLayout, mChannelDescriptions) + 2u * sizeof(AudioChannelDescription), .value = kValueLayout,
        .has_restriction = kHasInputScope
    },
    {.objects = kPropertyDevice, .selector = kAudioDevicePropertyZeroTimeStampPeriod,
        .size = sizeof(UInt32), .value = kValueWord,
        .word = kDevice_RingBufferSize
    },
    {.objects = kPropertyStream, .selector = kAudioObjectPropertyName,
        .size = sizeof(CFStringRef), .value = kValueString,
        .string = CFSTR("InputStreamName")
    },
    {.objects = kPropertyStream, .selector = kAudioStreamPropertyIsActive,
        .size = sizeof(UInt32), .value = kValueStreamActive,
        .setter = kSetStreamActive
    },
    {.objects = kPropertyStream, .selector = kAudioStreamPropertyDirection,
        .size = sizeof(UInt32), .value = kValueWord,
        .word = 1
    },
    {.objects = kPropertyStream, .selector = kAudioStreamPropertyTerminalType,
        .size = sizeof(UInt32), .value = kValueWord,
        .word = kAudioStreamTerminalTypeMicrophone
    },
    {.objects = kPropertyStream, .selector = kAudioStreamPropertyStartingChannel,
        .size = sizeof(UInt32), .value = kValueWord,
        .word = 1
    },
    {.objects = kPropertyStream, .selector = kAudioStreamPropertyLatency,
        .size = sizeof(UInt32), .value = kValueWord
    },
    {.objects = kPropertyStream, .selector = kAudioStreamPropertyVirtualFormat,
        .size = sizeof(AudioStreamBasicDescription), .value = kValueFormat,
        .setter = kSetFormat
    },
    {.objects = kPropertyStream, .selector = kAudioStreamPropertyPhysicalFormat,
        .size = sizeof(AudioStreamBasicDescription), .value = kValueFormat,
        .setter = kSetFormat
    },
    {.objects = kPropertyStream, .selector = kAudioStreamPropertyAvailableVirtualFormats,
        .size = sizeof(AudioStreamRangedDescription), .value = kValueFormats
    },
    {.objects = kPropertyStream, .selector = kAudioStreamPropertyAvailablePhysicalFormats,
        .size = sizeof(AudioStreamRangedDescription), .value = kValueFormats
    },
    {.objects = kPropertyControls, .selector = kAudioControlPropertyScope,
        .size = sizeof(AudioObjectPropertyScope), .value = kValueWord,
        .word = kAudioObjectPropertyScopeInput
    },
    {.objects = kPropertyControls, .selector = kAudioControlPropertyElement,
        .size = sizeof(AudioObjectPropertyElement), .value = kValueWord,
        .word = kAudioObjectPropertyElementMain
    },
    {.objects = kPropertyVolume, .selector = kAudioLevelControlPropertyScalarValue,
        .size = sizeof(Float32), .value = kValueScalar,
        .setter = kSetScalar
    },
    {.objects = kPropertyVolume, .selector = kAudioLevelControlPropertyDecibelValue,
        .size = sizeof(Float32), .value = kValueDecibels,
        .setter = kSetDecibels
    },
    {.objects = kPropertyVolume, .selector = kAudioLevelControlPropertyDecibelRange,
        .size = sizeof(AudioValueRange), .value = kValueDecibelRange
    },
    {.objects = kPropertyVolume, .selector = kAudioLevelControlPropertyConvertScalarToDecibels,
        .size = sizeof(Float32), .value = kValueScalarToDecibels
    },
    {.objects = kPropertyVolume, .selector = kAudioLevelControlPropertyConvertDecibelsToScalar,
        .size = sizeof(Float32), .value = kValueDecibelsToScalar
    },
    {.objects = kPropertyMute, .selector = kAudioBooleanControlPropertyValue,
        .size = sizeof(UInt32), .value = kValueMuted,
        .setter = kSetMuted
    }
};

static bool SoundockDriverResolvePropertyObject(AudioObjectID id, SoundockPropertyObject *object)
{
    *object = (SoundockPropertyObject){0};
    switch (id)
    {
        case kObjectID_PlugIn:
            object->kind = kPropertyPlugIn;
            return true;
        case kObjectID_Box:
            object->kind = kPropertyBox;
            return true;
        case kObjectID_Volume_Input_Master:
        case kObjectID_Mute_Input_Master:
            object->device = &gDeviceIO;
            object->kind = id == kObjectID_Volume_Input_Master ? kPropertyVolume : kPropertyMute;
            break;
        default:
        {
            object->device = SoundockDriverFindDeviceIO(id);
            if (object->device)
                object->kind = kPropertyDevice;
            else if ((object->device = SoundockDriverFindStreamIO(id)))
                object->kind = kPropertyStream;
            else
            {
                AudioObjectID canonical;
                object->device = SoundockDriverFindAdditionalControlIO(id, &canonical);
                if (!object->device)
                    return false;
                object->kind = canonical == kObjectID_Volume_Input_Master ? kPropertyVolume : kPropertyMute;
            }
            break;
        }
    }
    return SoundockDriverIdentityForKey(object->device->key, &object->identity);
}

static const SoundockProperty *SoundockDriverFindProperty(
    const SoundockPropertyObject *object, AudioObjectPropertySelector selector)
{
    for (size_t i = 0; i < sizeof(gProperties) / sizeof(*gProperties); ++i)
        if ((gProperties[i].objects & object->kind) && gProperties[i].selector == selector)
            return &gProperties[i];
    return NULL;
}

static OSStatus SoundockDriverResolveProperty(AudioServerPlugInDriverRef driver,
    AudioObjectID id, const AudioObjectPropertyAddress *address,
    SoundockPropertyObject *object, const SoundockProperty **property)
{
    if (driver != gAudioServerPlugInDriverRef)
        return kAudioHardwareBadObjectError;
    if (!address)
        return kAudioHardwareIllegalOperationError;
    if (!SoundockDriverResolvePropertyObject(id, object))
        return kAudioHardwareBadObjectError;
    *property = SoundockDriverFindProperty(object, address->mSelector);
    return *property ? noErr : kAudioHardwareUnknownPropertyError;
}

static Boolean SoundockDriver_HasProperty(AudioServerPlugInDriverRef driver, AudioObjectID id,
    pid_t pid, const AudioObjectPropertyAddress *address)
{
    (void)pid;
    SoundockPropertyObject object;
    const SoundockProperty *property;
    if (SoundockDriverResolveProperty(driver, id, address, &object, &property) != noErr)
        return false;
    if (property->has_restriction == kHasInputScope)
        return address->mScope == kAudioObjectPropertyScopeInput;
    if (property->has_restriction == kHasChannelElement)
        return address->mElement <= 2u;
    return true;
}

static OSStatus SoundockDriver_IsPropertySettable(AudioServerPlugInDriverRef driver, AudioObjectID id,
    pid_t pid, const AudioObjectPropertyAddress *address, Boolean *settable)
{
    (void)pid;
    if (driver != gAudioServerPlugInDriverRef)
        return kAudioHardwareBadObjectError;
    if (!address || !settable)
        return kAudioHardwareIllegalOperationError;
    SoundockPropertyObject object;
    const SoundockProperty *property;
    OSStatus status = SoundockDriverResolveProperty(driver, id, address, &object, &property);
    if (status == noErr)
        *settable = property->setter != kSetNone;
    return status;
}

// The caller holds gPlugIn_StateMutex. The same list is used for both size and
// data, including HAL's partial-list queries and an unacquired Box.
static UInt32 SoundockDriverPropertyObjects(const SoundockPropertyObject *object,
    AudioObjectPropertySelector selector, AudioObjectPropertyScope scope, AudioObjectID *ids)
{
    if (object->kind == kPropertyPlugIn || object->kind == kPropertyBox)
    {
        if (selector == kAudioPlugInPropertyBoxList)
        {
            ids[0] = kObjectID_Box;
            return 1u;
        }
        UInt32 first = object->kind == kPropertyPlugIn && selector == kAudioObjectPropertyOwnedObjects ? 1u : 0u;
        if (first)
            ids[0] = kObjectID_Box;
        if (object->kind == kPropertyBox && selector == kAudioObjectPropertyOwnedObjects)
            return 0u;
        return first + (gBox_Acquired ? SoundockDriverCopyDeviceListLocked(ids + first, SOUNDOCK_MAX_INPUTS) : 0u);
    }
    if (object->kind != kPropertyDevice)
        return 0u;
    if (selector == kAudioDevicePropertyRelatedDevices)
    {
        ids[0] = object->identity.device;
        return 1u;
    }
    if (selector == kAudioObjectPropertyControlList)
    {
        ids[0] = object->identity.volume;
        ids[1] = object->identity.mute;
        return 2u;
    }
    if (scope == kAudioObjectPropertyScopeOutput)
        return 0u;
    ids[0] = object->identity.stream;
    ids[1] = object->identity.volume;
    ids[2] = object->identity.mute;
    return selector == kAudioDevicePropertyStreams ? 1u : 3u;
}

static OSStatus SoundockDriver_GetPropertyDataSize(AudioServerPlugInDriverRef driver, AudioObjectID id,
    pid_t pid, const AudioObjectPropertyAddress *address, UInt32 qualifierSize,
    const void *qualifier, UInt32 *size)
{
    (void)pid;
    (void)qualifierSize;
    (void)qualifier;
    if (driver != gAudioServerPlugInDriverRef)
        return kAudioHardwareBadObjectError;
    if (!address || !size)
        return kAudioHardwareIllegalOperationError;
    SoundockPropertyObject object;
    const SoundockProperty *property;
    OSStatus status = SoundockDriverResolveProperty(driver, id, address, &object, &property);
    if (status != noErr)
        return status;
    if (property->value == kValueObjects)
    {
        // Legacy device list queries leave the size untouched for unknown scopes.
        if (object.kind == kPropertyDevice &&
            (address->mSelector == kAudioObjectPropertyOwnedObjects ||
             address->mSelector == kAudioDevicePropertyStreams) &&
            address->mScope != kAudioObjectPropertyScopeGlobal &&
            address->mScope != kAudioObjectPropertyScopeInput &&
            address->mScope != kAudioObjectPropertyScopeOutput)
            return noErr;
        AudioObjectID ids[SOUNDOCK_MAX_INPUTS + 1u];
        pthread_mutex_lock(&gPlugIn_StateMutex);
        *size = SoundockDriverPropertyObjects(&object, address->mSelector, address->mScope, ids) * sizeof(AudioObjectID);
        pthread_mutex_unlock(&gPlugIn_StateMutex);
    }
    else
        *size = property->size;
    return noErr;
}

static CFStringRef SoundockDriverPropertyName(const SoundockPropertyObject *object)
{
    if (object->kind == kPropertyBox)
    {
        pthread_mutex_lock(&gPlugIn_StateMutex);
        CFStringRef name = gBox_Name;
        pthread_mutex_unlock(&gPlugIn_StateMutex);
        if (name)
            CFRetain(name);
        return name;
    }
    pthread_mutex_lock(&gPlugIn_StateMutex);
    const bool numbered = gDeviceListCount > 1u;
    pthread_mutex_unlock(&gPlugIn_StateMutex);
    if (object->device->key == 1u && !numbered)
        return CFSTR(SOUNDOCK_DEVICE_NAME_KEY);
    CFStringRef base = strcmp(SOUNDOCK_DEVICE_NAME_KEY, "DeviceNameDev") == 0
        ? CFSTR("Soundock Dev") : CFSTR("Soundock");
    return CFStringCreateWithFormat(kCFAllocatorDefault, NULL, CFSTR("%@ %llu"),
        base, (unsigned long long)object->device->key);
}

static void SoundockDriverPropertyFormat(AudioStreamBasicDescription *format, Float64 rate)
{
    // The old getters do not write mReserved. Keep that behavior, including
    // inside AudioStreamRangedDescription, for differential compatibility.
    format->mSampleRate = rate;
    format->mFormatID = kAudioFormatLinearPCM;
    format->mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagsNativeEndian | kAudioFormatFlagIsPacked;
    format->mBytesPerPacket = 8;
    format->mFramesPerPacket = 1;
    format->mBytesPerFrame = 8;
    format->mChannelsPerFrame = 2;
    format->mBitsPerChannel = 32;
}

static OSStatus SoundockDriver_GetPropertyData(AudioServerPlugInDriverRef driver, AudioObjectID id,
    pid_t pid, const AudioObjectPropertyAddress *address, UInt32 qualifierSize,
    const void *qualifier, UInt32 capacity, UInt32 *written, void *data)
{
    (void)pid;
    if (driver != gAudioServerPlugInDriverRef)
        return kAudioHardwareBadObjectError;
    if (!address || !written || !data)
        return kAudioHardwareIllegalOperationError;
    SoundockPropertyObject object;
    const SoundockProperty *property;
    OSStatus status = SoundockDriverResolveProperty(driver, id, address, &object, &property);
    if (status != noErr)
        return status;
    if (property->value == kValueObjects)
    {
        UInt32 count = capacity / sizeof(AudioObjectID);
        // Preserve the old no-write response for an unknown device scope.
        if (object.kind == kPropertyDevice &&
            (address->mSelector == kAudioObjectPropertyOwnedObjects || address->mSelector == kAudioDevicePropertyStreams) &&
            address->mScope != kAudioObjectPropertyScopeGlobal && address->mScope != kAudioObjectPropertyScopeInput &&
            address->mScope != kAudioObjectPropertyScopeOutput)
        {
            *written = count * sizeof(AudioObjectID);
            return noErr;
        }
        AudioObjectID ids[SOUNDOCK_MAX_INPUTS + 1u];
        pthread_mutex_lock(&gPlugIn_StateMutex);
        UInt32 available = SoundockDriverPropertyObjects(&object, address->mSelector, address->mScope, ids);
        if (count > available)
            count = available;
        memcpy(data, ids, count * sizeof(AudioObjectID));
        pthread_mutex_unlock(&gPlugIn_StateMutex);
        *written = count * sizeof(AudioObjectID);
        return noErr;
    }
    const bool array = property->value == kValueRates || property->value == kValueFormats;
    if (capacity < property->size)
    {
        if (array)
        {
            *written = 0u;
            return noErr;
        }
        return kAudioHardwareBadPropertySizeError;
    }
    // Do not update *written until the getter succeeds. The published Box UID
    // getter is exceptional: it returns the string without writing the size.
    switch (property->value)
    {
        case kValueWord:
            *(UInt32 *)data = property->word;
            break;
        case kValueString:
            *(CFStringRef *)data = property->string;
            break;
        case kValueBaseClass:
            *(AudioClassID *)data = object.kind == kPropertyVolume ? kAudioLevelControlClassID :
                object.kind == kPropertyMute ? kAudioBooleanControlClassID : kAudioObjectClassID;
            break;
        case kValueClass:
            *(AudioClassID *)data = object.kind == kPropertyPlugIn ? kAudioPlugInClassID :
                object.kind == kPropertyBox ? kAudioBoxClassID : object.kind == kPropertyDevice ? kAudioDeviceClassID :
                object.kind == kPropertyStream ? kAudioStreamClassID :
                object.kind == kPropertyVolume ? kAudioVolumeControlClassID : kAudioMuteControlClassID;
            break;
        case kValueOwner:
            *(AudioObjectID *)data = object.kind == kPropertyPlugIn ? kAudioObjectUnknown :
                (object.kind == kPropertyDevice || object.kind == kPropertyBox) ? kObjectID_PlugIn : object.identity.device;
            break;
        case kValueName:
            *(CFStringRef *)data = SoundockDriverPropertyName(&object);
            if (!*(CFStringRef *)data && object.kind != kPropertyBox)
                return kAudioHardwareUnspecifiedError;
            break;
        case kValueElementName:
        {
            const CFStringRef names[] = {CFSTR("MasterElementName"), CFSTR("LeftElementName"), CFSTR("RightElementName")};
            *(CFStringRef *)data = address->mElement <= 2u ? names[address->mElement] : CFSTR("unknown");
            break;
        }
        case kValueBoxUID:
            *(CFStringRef *)data = CFSTR(kBox_UID);
            return noErr;
        case kValueDeviceUID:
            *(CFStringRef *)data = SoundockDriverCopyDeviceUID(CFSTR(kDevice_UID), object.device->key);
            if (!*(CFStringRef *)data)
                return kAudioHardwareUnspecifiedError;
            break;
        case kValueTranslateBox:
        case kValueTranslateDevice:
            if (qualifierSize != sizeof(CFStringRef) || !qualifier)
                return kAudioHardwareBadPropertySizeError;
            if (property->value == kValueTranslateBox)
                *(AudioObjectID *)data = CFStringCompare(*(CFStringRef *)qualifier, CFSTR(kBox_UID), 0) == kCFCompareEqualTo
                    ? kObjectID_Box : kAudioObjectUnknown;
            else
            {
                pthread_mutex_lock(&gPlugIn_StateMutex);
                *(AudioObjectID *)data = SoundockDriverFindDeviceUIDLocked(*(CFStringRef *)qualifier);
                pthread_mutex_unlock(&gPlugIn_StateMutex);
            }
            break;
        case kValueAcquired:
        case kValueRunning:
        case kValueStreamActive:
        case kValueMuted:
            pthread_mutex_lock(&gPlugIn_StateMutex);
            *(UInt32 *)data = property->value == kValueAcquired ? gBox_Acquired :
                property->value == kValueRunning ? object.device->io_is_running > 0 :
                property->value == kValueStreamActive ? object.device->stream_active : object.device->input_muted;
            pthread_mutex_unlock(&gPlugIn_StateMutex);
            break;
        case kValueRate:
            pthread_mutex_lock(&gPlugIn_StateMutex);
            *(Float64 *)data = gDevice_SampleRate;
            pthread_mutex_unlock(&gPlugIn_StateMutex);
            break;
        case kValueRates:
            *(AudioValueRange *)data = (AudioValueRange){48000.0, 48000.0};
            break;
        case kValueStereoChannels:
            ((UInt32 *)data)[0] = 1;
            ((UInt32 *)data)[1] = 2;
            break;
        case kValueLayout:
        {
            AudioChannelLayout *layout = data;
            layout->mChannelLayoutTag = kAudioChannelLayoutTag_UseChannelDescriptions;
            layout->mChannelBitmap = 0;
            layout->mNumberChannelDescriptions = 2;
            for (unsigned i = 0; i < 2; ++i)
            {
                layout->mChannelDescriptions[i].mChannelLabel = kAudioChannelLabel_Left + i;
                layout->mChannelDescriptions[i].mChannelFlags = 0;
                for (unsigned axis = 0; axis < 3; ++axis)
                    layout->mChannelDescriptions[i].mCoordinates[axis] = 0;
            }
            break;
        }
        case kValueFormat:
            pthread_mutex_lock(&gPlugIn_StateMutex);
            SoundockDriverPropertyFormat(data, gDevice_SampleRate);
            pthread_mutex_unlock(&gPlugIn_StateMutex);
            break;
        case kValueFormats:
            SoundockDriverPropertyFormat(&((AudioStreamRangedDescription *)data)->mFormat, 48000.0);
            ((AudioStreamRangedDescription *)data)->mSampleRateRange = (AudioValueRange){48000.0, 48000.0};
            break;
        case kValueScalar:
        case kValueDecibels:
            pthread_mutex_lock(&gPlugIn_StateMutex);
            *(Float32 *)data = object.device->input_volume;
            pthread_mutex_unlock(&gPlugIn_StateMutex);
            if (property->value == kValueScalar)
                break;
            // Use the same scalar -> dB calculation as the in/out property.
            *(Float32 *)data *= *(Float32 *)data;
            *(Float32 *)data = kVolume_MinDB + (*(Float32 *)data * (kVolume_MaxDB - kVolume_MinDB));
            break;
        case kValueScalarToDecibels:
            if (*(Float32 *)data < 0.0f)
                *(Float32 *)data = 0.0f;
            if (*(Float32 *)data > 1.0f)
                *(Float32 *)data = 1.0f;
            *(Float32 *)data *= *(Float32 *)data;
            *(Float32 *)data = kVolume_MinDB + (*(Float32 *)data * (kVolume_MaxDB - kVolume_MinDB));
            break;
        case kValueDecibelsToScalar:
            if (*(Float32 *)data < kVolume_MinDB)
                *(Float32 *)data = kVolume_MinDB;
            if (*(Float32 *)data > kVolume_MaxDB)
                *(Float32 *)data = kVolume_MaxDB;
            *(Float32 *)data = (*(Float32 *)data - kVolume_MinDB) / (kVolume_MaxDB - kVolume_MinDB);
            *(Float32 *)data = sqrtf(*(Float32 *)data);
            break;
        case kValueDecibelRange:
            *(AudioValueRange *)data = (AudioValueRange){kVolume_MinDB, kVolume_MaxDB};
            break;
        default:
            return kAudioHardwareUnknownPropertyError;
    }
    *written = property->size;
    return noErr;
}

static AudioObjectPropertyAddress SoundockDriverChangedProperty(AudioObjectPropertySelector selector)
{
    return (AudioObjectPropertyAddress){selector, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
}

static OSStatus SoundockDriver_SetPropertyData(AudioServerPlugInDriverRef driver, AudioObjectID id,
    pid_t pid, const AudioObjectPropertyAddress *address, UInt32 qualifierSize,
    const void *qualifier, UInt32 size, const void *data)
{
    (void)pid;
    (void)qualifierSize;
    (void)qualifier;
    SoundockPropertyObject object;
    const SoundockProperty *property;
    OSStatus status = SoundockDriverResolveProperty(driver, id, address, &object, &property);
    if (status != noErr)
        return status;
    if (property->setter == kSetNone)
        return kAudioHardwareUnknownPropertyError;
    // Read-only properties may return arrays; every setter has a fixed-size input.
    if (property->setter == kSetIdentify)
        syslog(LOG_NOTICE, "The identify property has been set on the Box implemented by the SoundockDriver driver.");
    if (size != property->size)
        return kAudioHardwareBadPropertySizeError;
    UInt32 changedCount = 0;
    AudioObjectPropertyAddress changed[2];
    changed[0] = SoundockDriverChangedProperty(address->mSelector);
    switch (property->setter)
    {
        case kSetBoxName:
        {
            if (!data)
                return kAudioHardwareIllegalOperationError;
            CFStringRef name = *(CFStringRef *)data;
            pthread_mutex_lock(&gPlugIn_StateMutex);
            if (name)
                CFRetain(name);
            if (gBox_Name)
                CFRelease(gBox_Name);
            gBox_Name = name;
            pthread_mutex_unlock(&gPlugIn_StateMutex);
            changedCount = 1;
            break;
        }
        case kSetIdentify:
            dispatch_after(dispatch_time(0, 2ULL * NSEC_PER_SEC), dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0), ^{
                AudioObjectPropertyAddress change = SoundockDriverChangedProperty(kAudioObjectPropertyIdentify);
                gPlugIn_Host->PropertiesChanged(gPlugIn_Host, kObjectID_Box, 1, &change);
            });
            break;
        case kSetAcquired:
            pthread_mutex_lock(&gPlugIn_StateMutex);
            if (gBox_Acquired != (*(UInt32 *)data != 0))
            {
                gBox_Acquired = *(UInt32 *)data != 0;
                gPlugIn_Host->WriteToStorage(gPlugIn_Host, CFSTR("box acquired"), gBox_Acquired ? kCFBooleanTrue : kCFBooleanFalse);
                changedCount = 2;
                changed[1] = SoundockDriverChangedProperty(kAudioBoxPropertyDeviceList);
                dispatch_async(dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0), ^{
                    AudioObjectPropertyAddress change = SoundockDriverChangedProperty(kAudioPlugInPropertyDeviceList);
                    gPlugIn_Host->PropertiesChanged(gPlugIn_Host, kObjectID_PlugIn, 1, &change);
                });
            }
            pthread_mutex_unlock(&gPlugIn_StateMutex);
            break;
        case kSetStreamActive:
            pthread_mutex_lock(&gPlugIn_StateMutex);
            if (object.device->stream_active != (*(const UInt32 *)data != 0))
            {
                object.device->stream_active = *(const UInt32 *)data != 0;
                changedCount = 1;
            }
            pthread_mutex_unlock(&gPlugIn_StateMutex);
            break;
        case kSetRate:
        case kSetFormat:
        {
            Float64 rate;
            if (property->setter == kSetFormat)
            {
                const AudioStreamBasicDescription *format = data;
                if (format->mFormatID != kAudioFormatLinearPCM ||
                    format->mFormatFlags != (kAudioFormatFlagIsFloat | kAudioFormatFlagsNativeEndian | kAudioFormatFlagIsPacked) ||
                    format->mBytesPerPacket != 8 || format->mFramesPerPacket != 1 || format->mBytesPerFrame != 8 ||
                    format->mChannelsPerFrame != 2 || format->mBitsPerChannel != 32)
                    return kAudioDeviceUnsupportedFormatError;
                rate = format->mSampleRate;
            }
            else
                rate = *(const Float64 *)data;
            if (rate != 48000.0)
                return kAudioHardwareIllegalOperationError;
            pthread_mutex_lock(&gPlugIn_StateMutex);
            const Float64 oldRate = gDevice_SampleRate;
            pthread_mutex_unlock(&gPlugIn_StateMutex);
            if (rate != oldRate)
            {
                if (property->setter == kSetRate)
                    changedCount = 1;
                dispatch_async(dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0), ^{
                    gPlugIn_Host->RequestDeviceConfigurationChange(gPlugIn_Host, object.identity.device, (UInt64)rate, NULL);
                });
            }
            break;
        }
        case kSetScalar:
        case kSetDecibels:
        {
            Float32 volume = *(const Float32 *)data;
            const Float32 minimum = property->setter == kSetScalar ? 0.0f : kVolume_MinDB;
            const Float32 maximum = property->setter == kSetScalar ? 1.0f : kVolume_MaxDB;
            if (volume < minimum)
                volume = minimum;
            else if (volume > maximum)
                volume = maximum;
            if (property->setter == kSetDecibels)
                volume = sqrtf((volume - kVolume_MinDB) / (kVolume_MaxDB - kVolume_MinDB));
            pthread_mutex_lock(&gPlugIn_StateMutex);
            if (object.device->input_volume != volume)
            {
                object.device->input_volume = volume;
                changedCount = 2;
                changed[0] = SoundockDriverChangedProperty(kAudioLevelControlPropertyScalarValue);
                changed[1] = SoundockDriverChangedProperty(kAudioLevelControlPropertyDecibelValue);
            }
            pthread_mutex_unlock(&gPlugIn_StateMutex);
            break;
        }
        case kSetMuted:
            pthread_mutex_lock(&gPlugIn_StateMutex);
            if (object.device->input_muted != (*(const UInt32 *)data != 0))
            {
                object.device->input_muted = *(const UInt32 *)data != 0;
                changedCount = 1;
            }
            pthread_mutex_unlock(&gPlugIn_StateMutex);
            break;
        default:
            return kAudioHardwareUnknownPropertyError;
    }
    if (changedCount)
        gPlugIn_Host->PropertiesChanged(gPlugIn_Host, id, changedCount, changed);
    return noErr;
}

#pragma mark IO Operations

static OSStatus	SoundockDriver_StartIO(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID)
{
	//	This call tells the device that IO is starting for the given client. When this routine
	//	returns, the device's clock is running and it is ready to have data read/written. It is
	//	important to note that multiple clients can have IO running on the device at the same time.
	//	So, work only needs to be done when the first client starts. All subsequent starts simply
	//	increment the counter.
	
	
	//	declare the local variables
	OSStatus theAnswer = 0;
	bool deviceStarted = false;
	SoundockDriverDeviceIO *device = SoundockDriverFindDeviceIO(inDeviceObjectID);
	
	//	check the arguments
	FailWithAction(inDriver != gAudioServerPlugInDriverRef, theAnswer = kAudioHardwareBadObjectError, Done, "SoundockDriver_StartIO: bad driver reference");
	FailWithAction(device == NULL, theAnswer = kAudioHardwareBadObjectError, Done, "SoundockDriver_StartIO: bad device ID");

	//	we need to hold the state lock
	pthread_mutex_lock(&gPlugIn_StateMutex);
	
	//	figure out what we need to do
	if(device->key != 1u && !atomic_load_explicit(&device->published, memory_order_acquire))
	{
		theAnswer = kAudioHardwareBadObjectError;
	}
	else if(device->io_is_running == UINT64_MAX)
	{
		//	overflowing is an error
		theAnswer = kAudioHardwareIllegalOperationError;
	}
	else if(device->io_is_running == 0)
	{
		//	We need to start the hardware, which in this case is just anchoring the time line.
		device->io_is_running = 1;
		deviceStarted = true;
		pthread_mutex_lock(&device->clock_mutex);
		device->number_timestamps = 0;
		device->anchor_host_time = mach_absolute_time();
		pthread_mutex_unlock(&device->clock_mutex);
	}
	else
	{
		//	IO is already running, so just bump the counter
		++device->io_is_running;
	}
	
	if(theAnswer == 0)
	{
		if(deviceStarted)
		{
			SoundockRouteCycleCacheReset(&device->cycle_cache);
			SoundockDriverControlClientDeviceStarted(&device->control);
		}
		SoundockDriverControlClientIO(&device->control, inClientID, true);
	}

	// Complete the control transition before StopIO or device removal can run.
	pthread_mutex_unlock(&gPlugIn_StateMutex);

Done:
	return theAnswer;
}

static OSStatus	SoundockDriver_StopIO(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID)
{
	//	This call tells the device that the client has stopped IO. The driver can stop the hardware
	//	once all clients have stopped.
	
	
	//	declare the local variables
	OSStatus theAnswer = 0;
	bool deviceStopped = false;
	SoundockDriverDeviceIO *device = SoundockDriverFindDeviceIO(inDeviceObjectID);
	
	//	check the arguments
	FailWithAction(inDriver != gAudioServerPlugInDriverRef, theAnswer = kAudioHardwareBadObjectError, Done, "SoundockDriver_StopIO: bad driver reference");
	FailWithAction(device == NULL, theAnswer = kAudioHardwareBadObjectError, Done, "SoundockDriver_StopIO: bad device ID");

	//	we need to hold the state lock
	pthread_mutex_lock(&gPlugIn_StateMutex);
	
	//	figure out what we need to do
	if(device->key != 1u && !atomic_load_explicit(&device->published, memory_order_acquire))
	{
		theAnswer = kAudioHardwareBadObjectError;
	}
	else if(device->io_is_running == 0)
	{
		// Some HAL versions issue one StopIO per IOProc even when they issued
		// only one StartIO for the device. The device is already stopped, so
		// tolerate the extra callback and let the per-client registry consume
		// it as a no-op instead of leaving a stale route behind.
		theAnswer = 0;
	}
	else if(device->io_is_running == 1)
	{
		//	We need to stop the hardware, which in this case means that there's nothing to do.
		device->io_is_running = 0;
		deviceStopped = true;
	}
	else
	{
		//	IO is still running, so just bump the counter
		--device->io_is_running;
	}
	
	if(theAnswer == 0)
	{
		if(deviceStopped)
		{
			SoundockRouteCycleCacheReset(&device->cycle_cache);
			SoundockDriverControlClientDeviceStopped(&device->control, inClientID);
		}
		else
			SoundockDriverControlClientIO(&device->control, inClientID, false);
	}

	// Keep the stop transition serialized with removal until its control work
	// has completed; otherwise a retired device could be republished too early.
	pthread_mutex_unlock(&gPlugIn_StateMutex);

Done:
	return theAnswer;
}

static OSStatus	SoundockDriver_GetZeroTimeStamp(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID, Float64* outSampleTime, UInt64* outHostTime, UInt64* outSeed)
{
	//	This method returns the current zero time stamp for the device. The HAL models the timing of
	//	a device as a series of time stamps that relate the sample time to a host time. The zero
	//	time stamps are spaced such that the sample times are the value of
	//	kAudioDevicePropertyZeroTimeStampPeriod apart. This is often modeled using a ring buffer
	//	where the zero time stamp is updated when wrapping around the ring buffer.
	//
	//	For this device, the zero time stamps' sample time increments every kDevice_RingBufferSize
	//	frames and the host time increments by kDevice_RingBufferSize * host ticks per frame.
	
	#pragma unused(inClientID)
	
	//	declare the local variables
	OSStatus theAnswer = 0;
	UInt64 theCurrentHostTime;
	Float64 theHostTicksPerRingBuffer;
	Float64 theHostTickOffset;
	UInt64 theNextHostTime;
	SoundockDriverDeviceIO *device = SoundockDriverFindDeviceIO(inDeviceObjectID);
	
	//	check the arguments
	FailWithAction(inDriver != gAudioServerPlugInDriverRef, theAnswer = kAudioHardwareBadObjectError, Done, "SoundockDriver_GetZeroTimeStamp: bad driver reference");
	FailWithAction(device == NULL, theAnswer = kAudioHardwareBadObjectError, Done, "SoundockDriver_GetZeroTimeStamp: bad device ID");

	//	we need to hold the locks
	pthread_mutex_lock(&device->clock_mutex);
	
	//	get the current host time
	theCurrentHostTime = mach_absolute_time();
	
	//	calculate the next host time
	theHostTicksPerRingBuffer = device->host_ticks_per_frame * ((Float64)kDevice_RingBufferSize);
	theHostTickOffset = ((Float64)(device->number_timestamps + 1)) * theHostTicksPerRingBuffer;
	theNextHostTime = device->anchor_host_time + ((UInt64)theHostTickOffset);
	
	//	go to the next time if the next host time is less than the current time
	if(theNextHostTime <= theCurrentHostTime)
	{
		++device->number_timestamps;
	}
	
	//	set the return values
	*outSampleTime = device->number_timestamps * kDevice_RingBufferSize;
	*outHostTime = device->anchor_host_time + (((Float64)device->number_timestamps) * theHostTicksPerRingBuffer);
	*outSeed = 1;
	
	//	unlock the state lock
	pthread_mutex_unlock(&device->clock_mutex);
	
Done:
	return theAnswer;
}

static OSStatus	SoundockDriver_WillDoIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID, UInt32 inOperationID, Boolean* outWillDo, Boolean* outWillDoInPlace)
{
	//	ReadInput clears the native buffer. ProcessInput reads the client's copy
	//	of the common mix into its secondary canonical buffer.
	
	#pragma unused(inClientID)
	
	//	declare the local variables
	OSStatus theAnswer = 0;
	
	//	check the arguments
	FailWithAction(inDriver != gAudioServerPlugInDriverRef, theAnswer = kAudioHardwareBadObjectError, Done, "SoundockDriver_WillDoIOOperation: bad driver reference");
	FailWithAction(SoundockDriverFindDeviceIO(inDeviceObjectID) == NULL, theAnswer = kAudioHardwareBadObjectError, Done, "SoundockDriver_WillDoIOOperation: bad device ID");

	//	figure out if we support the operation
	bool willDo = false;
	bool willDoInPlace = true;
	switch(inOperationID)
	{
		case kAudioServerPlugInIOOperationReadInput:
			willDo = true;
			willDoInPlace = true;
			break;
		case kAudioServerPlugInIOOperationProcessInput:
			willDo = true;
			willDoInPlace = false;
			break;
			
	};
	
	//	fill out the return values
	if(outWillDo != NULL)
	{
		*outWillDo = willDo;
	}
	if(outWillDoInPlace != NULL)
	{
		*outWillDoInPlace = willDoInPlace;
	}
	if(inOperationID == kAudioServerPlugInIOOperationProcessInput)
	{
		// WillDoIOOperation is outside the realtime cycle. Keep one explicit
		// record of the contract the HAL received so a field test can verify
		// that ProcessInput is actually requested out-of-place per client.
		os_log_info(OS_LOG_DEFAULT,
		            "Soundock ProcessInput contract client %u will-do %d in-place %d",
		            inClientID, willDo, willDoInPlace);
	}

Done:
	return theAnswer;
}

static OSStatus	SoundockDriver_BeginIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID, UInt32 inOperationID, UInt32 inIOBufferFrameSize, const AudioServerPlugInIOCycleInfo* inIOCycleInfo)
{
	//	This is called at the beginning of an IO operation. This device doesn't do anything, so just
	//	check the arguments and return.
	
	#pragma unused(inClientID, inOperationID, inIOBufferFrameSize, inIOCycleInfo)
	
	//	declare the local variables
	OSStatus theAnswer = 0;
	
	//	check the arguments
	FailWithAction(inDriver != gAudioServerPlugInDriverRef, theAnswer = kAudioHardwareBadObjectError, Done, "SoundockDriver_BeginIOOperation: bad driver reference");
	FailWithAction(SoundockDriverFindDeviceIO(inDeviceObjectID) == NULL, theAnswer = kAudioHardwareBadObjectError, Done, "SoundockDriver_BeginIOOperation: bad device ID");

Done:
	return theAnswer;
}

// Device-local RT delivery. The caller owns the device state for the entire
// callback; this function only performs bounded atomic operations and copies.
static void SoundockDriverProcessDeviceInput(
	SoundockDriverDeviceIO *device, UInt32 clientID, UInt32 frameCount,
	const AudioServerPlugInIOCycleInfo *cycleInfo, void *mainBuffer, void *secondaryBuffer)
{
	SoundockDriverControlClientObserveProcessInput(&device->control, clientID);
	if(secondaryBuffer != NULL)
	{
		if(cycleInfo != NULL)
		{
			(void)SoundockRouteReadCommonCycle(
				&device->control.routes, &device->cycle_cache, clientID,
				cycleInfo->mIOCycleCounter, (float *)secondaryBuffer, frameCount);
		}
		else
		{
			// No cycle identity means safe fan-out cannot be established.
			memset(secondaryBuffer, 0, (size_t)frameCount * 2u * sizeof(Float32));
		}
	}
	else if(mainBuffer != NULL)
	{
		memset(mainBuffer, 0, (size_t)frameCount * 2u * sizeof(Float32));
	}
}

static OSStatus	SoundockDriver_DoIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, AudioObjectID inStreamObjectID, UInt32 inClientID, UInt32 inOperationID, UInt32 inIOBufferFrameSize, const AudioServerPlugInIOCycleInfo* inIOCycleInfo, void* ioMainBuffer, void* ioSecondaryBuffer)
{
	//	ReadInput establishes a silent native buffer. ProcessInput then returns
	//	the common device mix using the per-cycle cache.
	
	//	declare the local variables
	OSStatus theAnswer = 0;
	SoundockDriverDeviceIO *device = SoundockDriverFindDeviceIO(inDeviceObjectID);
	SoundockDriverDeviceIdentity identity;
	if(device == NULL)
	{
		const size_t bytes = (size_t)inIOBufferFrameSize * 2u * sizeof(Float32);
		if(inOperationID == kAudioServerPlugInIOOperationReadInput && ioMainBuffer)
			memset(ioMainBuffer, 0, bytes);
		if(inOperationID == kAudioServerPlugInIOOperationProcessInput && ioSecondaryBuffer)
			memset(ioSecondaryBuffer, 0, bytes);
	}
	
	//	check the arguments
	FailWithAction(inDriver != gAudioServerPlugInDriverRef, theAnswer = kAudioHardwareBadObjectError, Done, "SoundockDriver_DoIOOperation: bad driver reference");
	FailWithAction(device == NULL, theAnswer = kAudioHardwareBadObjectError, Done, "SoundockDriver_DoIOOperation: bad device ID");
	FailWithAction(!SoundockDriverIdentityForKey(device->key, &identity) ||
		inStreamObjectID != identity.stream, theAnswer = kAudioHardwareBadObjectError, Done, "SoundockDriver_DoIOOperation: bad stream ID");

	// HAL may share the native ReadInput buffer between clients. ProcessInput is
	// retained for active-client observation and one continuous SPSC consumption.
	if(inOperationID == kAudioServerPlugInIOOperationReadInput)
	{
		if(ioMainBuffer != NULL)
			memset(ioMainBuffer, 0, (size_t)inIOBufferFrameSize * 2u * sizeof(Float32));
	}
	else if(inOperationID == kAudioServerPlugInIOOperationProcessInput)
	{
		SoundockDriverProcessDeviceInput(device, inClientID, inIOBufferFrameSize,
			inIOCycleInfo, ioMainBuffer, ioSecondaryBuffer);
	}

Done:
	return theAnswer;
}

static OSStatus	SoundockDriver_EndIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID, UInt32 inOperationID, UInt32 inIOBufferFrameSize, const AudioServerPlugInIOCycleInfo* inIOCycleInfo)
{
	//	This is called at the end of an IO operation. This device doesn't do anything, so just check
	//	the arguments and return.
	
	#pragma unused(inClientID, inOperationID, inIOBufferFrameSize, inIOCycleInfo)
	
	//	declare the local variables
	OSStatus theAnswer = 0;
	
	//	check the arguments
	FailWithAction(inDriver != gAudioServerPlugInDriverRef, theAnswer = kAudioHardwareBadObjectError, Done, "SoundockDriver_EndIOOperation: bad driver reference");
	FailWithAction(SoundockDriverFindDeviceIO(inDeviceObjectID) == NULL, theAnswer = kAudioHardwareBadObjectError, Done, "SoundockDriver_EndIOOperation: bad device ID");

Done:
	return theAnswer;
}
