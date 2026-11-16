#include "SoundockControlProtocol.h"
#include "SoundockRingBuffer.h"
#include "SoundockRoutes.h"

#include <Security/Security.h>
#include <dispatch/dispatch.h>
#include <pwd.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/types.h>
#include <unistd.h>
#include <xpc/xpc.h>

#ifndef SOUNDOCK_CONTROL_ALLOWED_APP_IDENTIFIER
#define SOUNDOCK_CONTROL_ALLOWED_APP_IDENTIFIER "com.kskwtnk.soundock"
#endif

typedef struct SoundockControlDevice {
    SoundockConsumerSnapshot consumers;
    bool registered;
    bool roster_received;
    void *bank;
    size_t size;
    xpc_object_t memory;
} SoundockControlDevice;

// All session and device state belongs to the listener's serial queue.
static SoundockControlDevice gDevices[SOUNDOCK_MAX_INPUTS];
static uint64_t gDeviceKeys[SOUNDOCK_MAX_INPUTS];
static size_t gDeviceCount;
static uint64_t gGeneration;
static xpc_connection_t gApp;
static xpc_connection_t gDriver;
static bool gDriverRejected;

static bool SoundockRoleAllowed(xpc_connection_t peer, const char *role)
{
    const uid_t effective_uid = xpc_connection_get_euid(peer);
    if (xpc_connection_get_pid(peer) <= 0)
        return false;
    if (strcmp(role, SOUNDOCK_CONTROL_ROLE_DRIVER) == 0)
    {
        const struct passwd *core_audio_user = getpwnam("_coreaudiod");
        return effective_uid == 0u ||
               (core_audio_user != NULL && effective_uid == core_audio_user->pw_uid);
    }
    if (strcmp(role, SOUNDOCK_CONTROL_ROLE_APP) != 0)
        return false;
    const pid_t pid = xpc_connection_get_pid(peer);
    CFNumberRef pid_number = CFNumberCreate(NULL, kCFNumberIntType, &pid);
    if (!pid_number)
        return false;
    const void *keys[] = {kSecGuestAttributePid};
    const void *values[] = {pid_number};
    CFDictionaryRef attributes = CFDictionaryCreate(
        NULL, keys, values, 1u, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFRelease(pid_number);
    if (!attributes)
        return false;
    SecCodeRef code = NULL;
    const OSStatus code_status =
        SecCodeCopyGuestWithAttributes(NULL, attributes, kSecCSDefaultFlags, &code);
    CFRelease(attributes);
    if (code_status != errSecSuccess || !code)
        return false;
    CFDictionaryRef information = NULL;
    const OSStatus signing_status =
        SecCodeCopySigningInformation(code, kSecCSSigningInformation, &information);
    CFRelease(code);
    if (signing_status != errSecSuccess || !information)
        return false;
    CFStringRef identifier = CFDictionaryGetValue(information, kSecCodeInfoIdentifier);
    const bool allowed = identifier &&
        CFEqual(identifier, CFSTR(SOUNDOCK_CONTROL_ALLOWED_APP_IDENTIFIER));
    CFRelease(information);
    return allowed;
}

static void SoundockReleaseConnection(xpc_connection_t *connection)
{
    if (*connection)
    {
        xpc_release(*connection);
        *connection = NULL;
    }
}

static void SoundockSendError(xpc_connection_t peer, const char *text)
{
    xpc_object_t message = xpc_dictionary_create(NULL, NULL, 0u);
    xpc_dictionary_set_string(message, SOUNDOCK_CONTROL_KEY_ERROR, text);
    xpc_connection_send_message(peer, message);
    xpc_release(message);
}

static void SoundockDestroyBank(SoundockControlDevice *device)
{
    if (device->bank)
        atomic_store_explicit(&((SoundockRouteBank *)device->bank)->valid, 0u,
                              memory_order_release);
    if (device->memory)
        xpc_release(device->memory);
    if (device->bank)
        munmap(device->bank, device->size);
    device->bank = NULL;
    device->memory = NULL;
    device->size = 0u;
}

static void SoundockSendRevoke(xpc_connection_t peer)
{
    if (!peer)
        return;
    xpc_object_t message = xpc_dictionary_create(NULL, NULL, 0u);
    xpc_dictionary_set_string(message, SOUNDOCK_CONTROL_KEY_COMMAND,
                              SOUNDOCK_CONTROL_COMMAND_REVOKE);
    xpc_dictionary_set_uint64(message, SOUNDOCK_CONTROL_KEY_GENERATION, gGeneration);
    xpc_connection_send_message(peer, message);
    xpc_release(message);
}

static void SoundockRevokeAll(void)
{
    for (size_t i = 0u; i < SOUNDOCK_MAX_INPUTS; ++i)
        SoundockDestroyBank(&gDevices[i]);
    SoundockSendRevoke(gApp);
    SoundockSendRevoke(gDriver);
}

// Driver keys are contiguous and persisted as a count. Reject incomplete or
// malformed lists before changing the current topology.
static bool SoundockSetTopology(const void *bytes, size_t size)
{
    if (!bytes || !size || size % sizeof(uint64_t))
        return false;
    const size_t count = size / sizeof(uint64_t);
    if (count > SOUNDOCK_MAX_INPUTS)
        return false;
    for (size_t i = 0u; i < count; ++i)
    {
        uint64_t key;
        memcpy(&key, (const char *)bytes + i * sizeof(key), sizeof(key));
        if (key != i + 1u)
            return false;
    }
    for (size_t i = 0u; i < count; ++i)
        gDeviceKeys[i] = i + 1u;
    gDeviceCount = count;
    return true;
}

static void SoundockSendTopology(void)
{
    if (!gApp)
        return;
    const uint64_t primary = SOUNDOCK_CONTROL_DEFAULT_DEVICE;
    xpc_object_t message = xpc_dictionary_create(NULL, NULL, 0u);
    xpc_dictionary_set_string(message, SOUNDOCK_CONTROL_KEY_COMMAND,
                              SOUNDOCK_CONTROL_COMMAND_TOPOLOGY);
    xpc_dictionary_set_uint64(message, SOUNDOCK_CONTROL_KEY_VERSION,
                              SOUNDOCK_CONTROL_PROTOCOL_VERSION);
    xpc_dictionary_set_data(message, SOUNDOCK_CONTROL_KEY_DEVICES,
                            gDeviceCount ? gDeviceKeys : &primary,
                            gDeviceCount ? gDeviceCount * sizeof(primary) : sizeof(primary));
    xpc_connection_send_message(gApp, message);
    xpc_release(message);
}

static bool SoundockCreateBank(SoundockControlDevice *device, uint64_t generation)
{
    size_t size = SoundockRouteBankSize(device->consumers.count);
    const long page = sysconf(_SC_PAGESIZE);
    if (!size || page <= 0)
        return false;
    size = (size + (size_t)page - 1u) & ~((size_t)page - 1u);
    void *bank = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_ANON | MAP_SHARED, -1, 0);
    if (bank == MAP_FAILED)
        return false;
    SoundockConsumerSnapshot snapshot = device->consumers;
    snapshot.generation = generation;
    if (!SoundockRouteBankInitialize(bank, size, snapshot))
    {
        munmap(bank, size);
        return false;
    }
    xpc_object_t memory = xpc_shmem_create(bank, size);
    if (!memory)
    {
        munmap(bank, size);
        return false;
    }
    device->bank = bank;
    device->size = size;
    device->memory = memory;
    return true;
}

static void SoundockSendConfigurations(xpc_connection_t peer, size_t count)
{
    if (!peer)
        return;
    xpc_object_t banks = xpc_array_create(NULL, 0u);
    const uint64_t primary = SOUNDOCK_CONTROL_DEFAULT_DEVICE;
    for (size_t i = 0u; i < count; ++i)
    {
        SoundockControlDevice *device = &gDevices[i];
        xpc_object_t entry = xpc_dictionary_create(NULL, NULL, 0u);
        xpc_dictionary_set_string(entry, SOUNDOCK_CONTROL_KEY_COMMAND,
                                  SOUNDOCK_CONTROL_COMMAND_CONFIGURE);
        xpc_dictionary_set_uint64(entry, SOUNDOCK_CONTROL_KEY_VERSION,
                                  SOUNDOCK_CONTROL_PROTOCOL_VERSION);
        xpc_dictionary_set_uint64(entry, SOUNDOCK_CONTROL_KEY_DEVICE, i + 1u);
        xpc_dictionary_set_data(entry, SOUNDOCK_CONTROL_KEY_DEVICES,
                                gDeviceCount ? gDeviceKeys : &primary,
                                gDeviceCount ? gDeviceCount * sizeof(primary) : sizeof(primary));
        xpc_dictionary_set_uint64(entry, SOUNDOCK_CONTROL_KEY_GENERATION, gGeneration);
        xpc_dictionary_set_uint64(entry, SOUNDOCK_CONTROL_KEY_MAPPED_SIZE, device->size);
        xpc_dictionary_set_uint64(entry, SOUNDOCK_CONTROL_KEY_REVISION, device->consumers.revision);
        xpc_dictionary_set_value(entry, SOUNDOCK_CONTROL_KEY_ROUTES, device->memory);
        xpc_array_append_value(banks, entry);
        xpc_release(entry);
    }
    xpc_object_t message = xpc_dictionary_create(NULL, NULL, 0u);
    xpc_dictionary_set_string(message, SOUNDOCK_CONTROL_KEY_COMMAND,
                              SOUNDOCK_CONTROL_COMMAND_CONFIGURE);
    xpc_dictionary_set_value(message, SOUNDOCK_CONTROL_KEY_BANKS, banks);
    xpc_connection_send_message(peer, message);
    xpc_release(message);
    xpc_release(banks);
}

static void SoundockRebuildAll(void)
{
    if (!gApp || gDriverRejected)
        return;
    for (size_t i = 0u; i < SOUNDOCK_MAX_INPUTS; ++i)
        if (gDevices[i].bank)
            return;
    const size_t count = gDriver ? gDeviceCount : 1u;
    if (!count)
        return;
    if (gDriver)
    {
        for (size_t i = 0u; i < SOUNDOCK_MAX_INPUTS; ++i)
            if ((i < count && (!gDevices[i].registered || !gDevices[i].roster_received)) ||
                (i >= count && gDevices[i].registered))
                return;
    }
    else if (!gDevices[0].consumers.revision)
        gDevices[0].consumers.revision = 1u;
    if (!gGeneration)
    {
        arc4random_buf(&gGeneration, sizeof(gGeneration));
        gGeneration &= UINT64_MAX >> 1u;
    }
    if (gGeneration == UINT64_MAX)
        return;
    ++gGeneration;
    for (size_t i = 0u; i < count; ++i)
        if (!SoundockCreateBank(&gDevices[i], gGeneration))
        {
            SoundockRevokeAll();
            SoundockSendError(gApp, "unable to create shared rings");
            return;
        }
    SoundockSendConfigurations(gDriver, count);
    SoundockSendConfigurations(gApp, count);
}

static void SoundockClearDriver(void)
{
    SoundockReleaseConnection(&gDriver);
    gDeviceCount = 0u;
    gDriverRejected = false;
    for (size_t i = 0u; i < SOUNDOCK_MAX_INPUTS; ++i)
    {
        memset(&gDevices[i].consumers, 0, sizeof(gDevices[i].consumers));
        gDevices[i].registered = false;
        gDevices[i].roster_received = false;
    }
}

static bool SoundockValidRoster(const SoundockConsumerSnapshot *snapshot)
{
    if (!snapshot->revision || snapshot->count > SOUNDOCK_MAX_CLIENTS)
        return false;
    for (unsigned i = 0u; i < snapshot->count; ++i)
    {
        if (!snapshot->clients[i].client_id || snapshot->clients[i].pid <= 0 ||
            !snapshot->clients[i].incarnation)
            return false;
        for (unsigned j = 0u; j < i; ++j)
            if (snapshot->clients[i].client_id == snapshot->clients[j].client_id)
                return false;
    }
    return true;
}

static void SoundockHandleMessage(xpc_connection_t peer, xpc_object_t event)
{
    if (xpc_get_type(event) != XPC_TYPE_DICTIONARY)
    {
        if ((event == XPC_ERROR_CONNECTION_INVALID || event == XPC_ERROR_TERMINATION_IMMINENT) &&
            (peer == gApp || peer == gDriver))
        {
            SoundockRevokeAll();
            if (peer == gApp)
                SoundockReleaseConnection(&gApp);
            if (peer == gDriver)
                SoundockClearDriver();
            SoundockSendTopology();
            SoundockRebuildAll();
        }
        return;
    }
    const char *command = xpc_dictionary_get_string(event, SOUNDOCK_CONTROL_KEY_COMMAND);
    const uint64_t key = xpc_dictionary_get_uint64(event, SOUNDOCK_CONTROL_KEY_DEVICE);
    if (!command || !key || key > SOUNDOCK_MAX_INPUTS)
        return;
    SoundockControlDevice *device = &gDevices[key - 1u];
    if (strcmp(command, SOUNDOCK_CONTROL_COMMAND_HELLO) == 0)
    {
        const char *role = xpc_dictionary_get_string(event, SOUNDOCK_CONTROL_KEY_ROLE);
        if (!role || xpc_dictionary_get_uint64(event, SOUNDOCK_CONTROL_KEY_VERSION) !=
                         SOUNDOCK_CONTROL_PROTOCOL_VERSION ||
            !SoundockRoleAllowed(peer, role))
        {
            SoundockSendError(peer, "invalid control handshake");
            xpc_connection_cancel(peer);
            return;
        }
        if (!strcmp(role, SOUNDOCK_CONTROL_ROLE_APP))
        {
            if (key != SOUNDOCK_CONTROL_DEFAULT_DEVICE || (gApp && gApp != peer) || peer == gDriver)
            {
                SoundockSendError(peer, "app session already connected");
                xpc_connection_cancel(peer);
                return;
            }
            if (!gApp)
            {
                SoundockRevokeAll();
                gApp = xpc_retain(peer);
            }
            SoundockSendTopology();
            if (gDevices[0].memory)
                SoundockSendConfigurations(gApp, gDriver ? gDeviceCount : 1u);
            else
                SoundockRebuildAll();
            return;
        }
        if (strcmp(role, SOUNDOCK_CONTROL_ROLE_DRIVER) || (gDriver && gDriver != peer) ||
            peer == gApp)
        {
            SoundockSendError(peer, "driver session already connected");
            xpc_connection_cancel(peer);
            return;
        }
        if (key == SOUNDOCK_CONTROL_DEFAULT_DEVICE)
        {
            size_t size = 0u;
            const void *data = xpc_dictionary_get_data(event, SOUNDOCK_CONTROL_KEY_DEVICES, &size);
            const size_t previous = gDeviceCount;
            if (!SoundockSetTopology(data, size))
            {
                SoundockRevokeAll();
                if (!gDriver)
                    gDriver = xpc_retain(peer);
                gDriverRejected = true;
                SoundockSendError(peer, "invalid driver topology");
                xpc_connection_cancel(peer);
                return;
            }
            if (previous != gDeviceCount)
                SoundockRevokeAll();
        }
        if (!gDriver)
            gDriver = xpc_retain(peer);
        if (!device->registered)
        {
            SoundockRevokeAll();
            memset(&device->consumers, 0, sizeof(device->consumers));
            device->registered = true;
            device->roster_received = false;
        }
        SoundockSendTopology();
        if (gDevices[0].memory)
            SoundockSendConfigurations(gDriver, gDeviceCount);
        else
            SoundockRebuildAll();
        return;
    }
    if (!strcmp(command, SOUNDOCK_CONTROL_COMMAND_TOPOLOGY) && peer == gDriver &&
        key == SOUNDOCK_CONTROL_DEFAULT_DEVICE)
    {
        size_t size = 0u;
        const void *data = xpc_dictionary_get_data(event, SOUNDOCK_CONTROL_KEY_DEVICES, &size);
        SoundockRevokeAll();
        if (xpc_dictionary_get_uint64(event, SOUNDOCK_CONTROL_KEY_VERSION) !=
                SOUNDOCK_CONTROL_PROTOCOL_VERSION || !SoundockSetTopology(data, size))
        {
            gDriverRejected = true;
            SoundockSendError(peer, "invalid driver topology");
            xpc_connection_cancel(peer);
            return;
        }
        SoundockSendTopology();
        SoundockRebuildAll();
        return;
    }
    if (!strcmp(command, SOUNDOCK_CONTROL_COMMAND_GOODBYE))
    {
        if (peer == gApp && key == SOUNDOCK_CONTROL_DEFAULT_DEVICE)
        {
            SoundockRevokeAll();
            SoundockReleaseConnection(&gApp);
        }
        else if (peer == gDriver && device->registered)
        {
            SoundockRevokeAll();
            memset(&device->consumers, 0, sizeof(device->consumers));
            device->registered = false;
            device->roster_received = false;
            SoundockRebuildAll();
        }
        return;
    }
    if (!strcmp(command, SOUNDOCK_CONTROL_COMMAND_CONSUMERS) && peer == gDriver &&
        device->registered)
    {
        size_t size = 0u;
        const void *data = xpc_dictionary_get_data(event, SOUNDOCK_CONTROL_KEY_CONSUMERS, &size);
        if (!data || size != sizeof(SoundockConsumerSnapshot) ||
            xpc_dictionary_get_uint64(event, SOUNDOCK_CONTROL_KEY_VERSION) !=
                SOUNDOCK_CONTROL_PROTOCOL_VERSION)
            return;
        SoundockConsumerSnapshot snapshot;
        memcpy(&snapshot, data, sizeof(snapshot));
        if (!SoundockValidRoster(&snapshot) ||
            (device->roster_received && snapshot.revision <= device->consumers.revision))
            return;
        SoundockRevokeAll();
        device->consumers = snapshot;
        device->roster_received = true;
        SoundockRebuildAll();
        return;
    }
    if (!strcmp(command, SOUNDOCK_CONTROL_COMMAND_RESET_GENERATION) &&
        peer == gApp && key == SOUNDOCK_CONTROL_DEFAULT_DEVICE)
    {
        SoundockRevokeAll();
        SoundockRebuildAll();
        return;
    }
    if ((!strcmp(command, SOUNDOCK_CONTROL_COMMAND_ADD_DEVICE) ||
         !strcmp(command, SOUNDOCK_CONTROL_COMMAND_REMOVE_LAST_DEVICE)) &&
        peer == gApp && gDriver && key == SOUNDOCK_CONTROL_DEFAULT_DEVICE &&
        xpc_dictionary_get_uint64(event, SOUNDOCK_CONTROL_KEY_VERSION) ==
            SOUNDOCK_CONTROL_PROTOCOL_VERSION)
    {
        xpc_object_t request = xpc_dictionary_create(NULL, NULL, 0u);
        xpc_dictionary_set_string(request, SOUNDOCK_CONTROL_KEY_COMMAND, command);
        xpc_dictionary_set_uint64(request, SOUNDOCK_CONTROL_KEY_VERSION,
                                  SOUNDOCK_CONTROL_PROTOCOL_VERSION);
        xpc_dictionary_set_uint64(request, SOUNDOCK_CONTROL_KEY_DEVICE, key);
        xpc_connection_send_message(gDriver, request);
        xpc_release(request);
    }
}

static void SoundockAcceptConnection(xpc_connection_t peer)
{
    xpc_connection_set_target_queue(peer, dispatch_get_main_queue());
    xpc_connection_set_event_handler(peer, ^(xpc_object_t event) {
        dispatch_assert_queue(dispatch_get_main_queue());
        SoundockHandleMessage(peer, event);
    });
    xpc_connection_activate(peer);
}

int main(void)
{
    xpc_connection_t listener =
        xpc_connection_create_mach_service(SOUNDOCK_CONTROL_SERVICE_NAME, dispatch_get_main_queue(),
                                           XPC_CONNECTION_MACH_SERVICE_LISTENER);
    if (!listener)
        return EXIT_FAILURE;
    xpc_connection_set_event_handler(listener, ^(xpc_object_t event) {
        if (xpc_get_type(event) == XPC_TYPE_CONNECTION)
            SoundockAcceptConnection((xpc_connection_t)event);
    });
    xpc_connection_activate(listener);
    dispatch_main();
}
