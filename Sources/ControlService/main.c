#include "SoundockControlProtocol.h"
#include "SoundockRingBuffer.h"
#include "SoundockRoutes.h"

#include <Security/Security.h>
#include <dispatch/dispatch.h>
#include <errno.h>
#include <pwd.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/types.h>
#include <unistd.h>
#include <xpc/xpc.h>

#ifndef SOUNDOCK_CONTROL_ALLOWED_APP_IDENTIFIER
#define SOUNDOCK_CONTROL_ALLOWED_APP_IDENTIFIER "com.kskwtnk.soundock"
#endif

typedef struct SoundockControlState
{
    uint64_t device;
    struct SoundockControlState *next;
    SoundockConsumerSnapshot consumers;
    bool roster_received;
    xpc_connection_t app;
    xpc_connection_t driver;
    void *mixed_ring;
    size_t mapped_size;
    xpc_object_t mixed_ring_object;
    uint64_t generation;
} SoundockControlState;

// Accessed only on the listener's serial queue. The first entry is embedded so
// the original device remains available before either peer has connected.
static SoundockControlState gState = {.device = SOUNDOCK_CONTROL_DEFAULT_DEVICE};
static uint64_t gTopologyGeneration;
static uint64_t *gDeviceManifest;
static size_t gDeviceManifestCount;
static bool gManifestConflict;

static uint64_t SoundockNextGeneration(void)
{
    if (!gTopologyGeneration)
    {
        arc4random_buf(&gTopologyGeneration, sizeof(gTopologyGeneration));
        gTopologyGeneration &= UINT64_MAX >> 1;
    }
    // Never reuse a generation in this helper session.
    if (gTopologyGeneration == UINT64_MAX)
        return 0u;
    return ++gTopologyGeneration;
}

static SoundockControlState *SoundockFindDevice(uint64_t device)
{
    for (SoundockControlState *s = &gState; s; s = s->next)
        if (s->device == device)
            return s;
    return NULL;
}

static bool SoundockManifestContains(uint64_t device)
{
    for (size_t i = 0u; i < gDeviceManifestCount; ++i)
        if (gDeviceManifest[i] == device)
            return true;
    return false;
}

// XPC data need not be naturally aligned. Validate the complete, sorted list
// before installing it, and do not infer a topology from connected peers.
static bool SoundockAcceptManifest(uint64_t device, const void *bytes, size_t size)
{
    if (!bytes || !size || size % sizeof(uint64_t))
        return false;
    const size_t count = size / sizeof(uint64_t);
    if (count > SOUNDOCK_MAX_INPUTS)
        return false;
    bool found = false;
    uint64_t previous = 0u;
    for (size_t i = 0u; i < count; ++i)
    {
        uint64_t value;
        memcpy(&value, (const char *)bytes + i * sizeof(value), sizeof(value));
        if (!value || value > SOUNDOCK_MAX_INPUTS || (i && value <= previous))
            return false;
        if (value == device)
            found = true;
        previous = value;
    }
    if (!found)
        return false;
    if (gDeviceManifest)
        return count == gDeviceManifestCount && memcmp(gDeviceManifest, bytes, size) == 0;
    gDeviceManifest = malloc(size);
    if (!gDeviceManifest)
        return false;
    memcpy(gDeviceManifest, bytes, size);
    gDeviceManifestCount = count;
    return true;
}

static void SoundockClearManifestIfNoDrivers(void)
{
    for (SoundockControlState *s = &gState; s; s = s->next)
        if (s->driver)
            return;
    free(gDeviceManifest);
    gDeviceManifest = NULL;
    gDeviceManifestCount = 0u;
    gManifestConflict = false;
}

static SoundockControlState *SoundockFindPeer(xpc_connection_t peer)
{
    for (SoundockControlState *s = &gState; s; s = s->next)
        if (s->app == peer || s->driver == peer)
            return s;
    return NULL;
}

static SoundockControlState *SoundockGetDevice(uint64_t device)
{
    SoundockControlState *s = SoundockFindDevice(device);
    if (s || !device)
        return s;
    s = calloc(1, sizeof(*s));
    if (!s)
        return NULL;
    s->device = device;
    s->next = gState.next;
    gState.next = s;
    return s;
}

static void SoundockRemoveEmptyDevice(SoundockControlState *state)
{
    if (!state || state == &gState || state->app || state->driver)
        return;
    for (SoundockControlState *s = &gState; s; s = s->next)
        if (s->next == state)
        {
            s->next = state->next;
            free(state);
            return;
        }
}

static void SoundockReleaseConnection(xpc_connection_t *connection)
{
    if (*connection != NULL)
    {
        xpc_release(*connection);
        *connection = NULL;
    }
}

static void SoundockDestroyRing(SoundockControlState *state)
{
    if (state->mixed_ring)
        atomic_store_explicit(&((SoundockRouteBank *)state->mixed_ring)->valid, 0,
                              memory_order_release);
    if (state->mixed_ring_object)
        xpc_release(state->mixed_ring_object);
    if (state->mixed_ring)
        munmap(state->mixed_ring, state->mapped_size);
    state->mixed_ring = NULL;
    state->mixed_ring_object = NULL;
    state->mapped_size = 0;
}
static bool SoundockCreateRing(SoundockControlState *state, uint64_t generation)
{
    SoundockDestroyRing(state);
    if (!state->consumers.revision || !generation || generation <= state->generation)
        return false;
    size_t size = SoundockRouteBankSize(state->consumers.count);
    long page = sysconf(_SC_PAGESIZE);
    if (page <= 0 || !size)
        return false;
    size = (size + (size_t)page - 1) & ~((size_t)page - 1);
    void *address = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_ANON | MAP_SHARED, -1, 0);
    if (address == MAP_FAILED)
        return false;
    SoundockConsumerSnapshot snapshot = state->consumers;
    snapshot.generation = generation;
    if (!SoundockRouteBankInitialize(address, size, snapshot))
    {
        munmap(address, size);
        return false;
    }
    xpc_object_t object = xpc_shmem_create(address, size);
    if (!object)
    {
        munmap(address, size);
        return false;
    }
    state->mixed_ring = address;
    state->mapped_size = size;
    state->mixed_ring_object = object;
    state->generation = generation;
    return true;
}

static void SoundockSendError(xpc_connection_t peer, const char *message)
{
    xpc_object_t reply = xpc_dictionary_create(NULL, NULL, 0u);
    xpc_dictionary_set_string(reply, SOUNDOCK_CONTROL_KEY_ERROR, message);
    xpc_connection_send_message(peer, reply);
    xpc_release(reply);
}

static void SoundockSendRevoke(SoundockControlState *state, xpc_connection_t peer)
{
    if (peer == NULL)
    {
        return;
    }
    xpc_object_t message = xpc_dictionary_create(NULL, NULL, 0u);
    xpc_dictionary_set_string(message, SOUNDOCK_CONTROL_KEY_COMMAND,
                              SOUNDOCK_CONTROL_COMMAND_REVOKE);
    xpc_dictionary_set_uint64(message, SOUNDOCK_CONTROL_KEY_DEVICE, state->device);
    xpc_dictionary_set_uint64(message, SOUNDOCK_CONTROL_KEY_GENERATION, state->generation);
    xpc_connection_send_message(peer, message);
    xpc_release(message);
}

// Announce the complete device list independently of bank readiness. The app
// must learn which device connections to open before all banks can be built.
static void SoundockSendTopology(SoundockControlState *state, xpc_connection_t peer)
{
    if (!peer)
        return;
    xpc_object_t message = xpc_dictionary_create(NULL, NULL, 0u);
    xpc_dictionary_set_string(message, SOUNDOCK_CONTROL_KEY_COMMAND,
                              SOUNDOCK_CONTROL_COMMAND_TOPOLOGY);
    xpc_dictionary_set_uint64(message, SOUNDOCK_CONTROL_KEY_VERSION,
                              SOUNDOCK_CONTROL_PROTOCOL_VERSION);
    xpc_dictionary_set_uint64(message, SOUNDOCK_CONTROL_KEY_DEVICE, state->device);
    if (gDeviceManifestCount)
        xpc_dictionary_set_data(message, SOUNDOCK_CONTROL_KEY_DEVICES, gDeviceManifest,
                                gDeviceManifestCount * sizeof(*gDeviceManifest));
    else
        xpc_dictionary_set_data(message, SOUNDOCK_CONTROL_KEY_DEVICES, &state->device,
                                sizeof(state->device));
    xpc_connection_send_message(peer, message);
    xpc_release(message);
}

static void SoundockSendTopologyToApps(void)
{
    for (SoundockControlState *s = &gState; s; s = s->next)
        SoundockSendTopology(s, s->app);
}

static void SoundockSendConfiguration(SoundockControlState *state, xpc_connection_t peer)
{
    if (peer == NULL || state->mixed_ring_object == NULL)
    {
        return;
    }
    xpc_object_t message = xpc_dictionary_create(NULL, NULL, 0u);
    xpc_dictionary_set_string(message, SOUNDOCK_CONTROL_KEY_COMMAND,
                              SOUNDOCK_CONTROL_COMMAND_CONFIGURE);
    xpc_dictionary_set_uint64(message, SOUNDOCK_CONTROL_KEY_VERSION,
                              SOUNDOCK_CONTROL_PROTOCOL_VERSION);
    xpc_dictionary_set_uint64(message, SOUNDOCK_CONTROL_KEY_DEVICE, state->device);
    if (gDeviceManifestCount)
        xpc_dictionary_set_data(message, SOUNDOCK_CONTROL_KEY_DEVICES, gDeviceManifest,
                                gDeviceManifestCount * sizeof(*gDeviceManifest));
    else
        xpc_dictionary_set_data(message, SOUNDOCK_CONTROL_KEY_DEVICES, &state->device,
                                sizeof(state->device));
    xpc_dictionary_set_uint64(message, SOUNDOCK_CONTROL_KEY_GENERATION, state->generation);
    xpc_dictionary_set_uint64(message, SOUNDOCK_CONTROL_KEY_MAPPED_SIZE,
                              (uint64_t)state->mapped_size);
    xpc_dictionary_set_value(message, SOUNDOCK_CONTROL_KEY_ROUTES, state->mixed_ring_object);
    xpc_dictionary_set_uint64(message, SOUNDOCK_CONTROL_KEY_REVISION, state->consumers.revision);
    xpc_connection_send_message(peer, message);
    xpc_release(message);
}

// A consumer on any device can change the source set for every other device.
// Revoke all banks before publishing any replacement, never just the bank
// whose roster changed. The app must rebuild its source plan for the new banks.
static void SoundockRevokeAll(void)
{
    for (SoundockControlState *s = &gState; s; s = s->next)
        SoundockDestroyRing(s);
    for (SoundockControlState *s = &gState; s; s = s->next)
    {
        SoundockSendRevoke(s, s->app);
        SoundockSendRevoke(s, s->driver);
    }
}

static void SoundockRebuildAll(void)
{
    bool has_driver = false;
    for (SoundockControlState *s = &gState; s; s = s->next)
        if (s->driver)
            has_driver = true;

    // A connected driver without a roster, or without a corresponding app
    // endpoint, leaves the global source plan incomplete. Keep every device
    // silent rather than publish a potentially unsafe partial topology.
    if (has_driver)
    {
        if (gManifestConflict || !gDeviceManifestCount)
            return;
        for (size_t i = 0u; i < gDeviceManifestCount; ++i)
        {
            SoundockControlState *s = SoundockFindDevice(gDeviceManifest[i]);
            if (!s || !s->app || !s->driver || !s->roster_received)
                return;
        }
        for (SoundockControlState *s = &gState; s; s = s->next)
            if ((s->app || s->driver) &&
                !SoundockManifestContains(s->device))
                return;
    }

    // One generation identifies the entire roster, not just one device.
    // Peers can reject snapshots collected across different rebuilds.
    const uint64_t generation = SoundockNextGeneration();
    for (SoundockControlState *s = &gState; s; s = s->next)
    {
        if (!s->app || !s->consumers.revision)
            continue;
        if (!SoundockCreateRing(s, generation))
        {
            SoundockRevokeAll();
            for (SoundockControlState *failed = &gState; failed; failed = failed->next)
                if (failed->app)
                    SoundockSendError(failed->app, "unable to create shared rings");
            return;
        }
    }
    // Allocate all banks before publishing any. No peer may observe a partial
    // allocation when another device has failed.
    for (SoundockControlState *s = &gState; s; s = s->next)
    {
        SoundockSendConfiguration(s, s->driver);
        SoundockSendConfiguration(s, s->app);
    }
}

static bool SoundockRoleAllowed(xpc_connection_t peer, const char *role)
{
    const uid_t effective_uid = xpc_connection_get_euid(peer);
    if (strcmp(role, SOUNDOCK_CONTROL_ROLE_DRIVER) == 0)
    {
        const struct passwd *core_audio_user = getpwnam("_coreaudiod");
        return effective_uid == 0u ||
               (core_audio_user != NULL && effective_uid == core_audio_user->pw_uid);
    }
    if (strcmp(role, SOUNDOCK_CONTROL_ROLE_APP) == 0)
    {
        const pid_t pid = xpc_connection_get_pid(peer);
        CFNumberRef pid_number = CFNumberCreate(NULL, kCFNumberIntType, &pid);
        if (pid_number == NULL)
        {
            return false;
        }
        const void *keys[] = {kSecGuestAttributePid};
        const void *values[] = {pid_number};
        CFDictionaryRef attributes =
            CFDictionaryCreate(NULL, keys, values, 1u, &kCFTypeDictionaryKeyCallBacks,
                               &kCFTypeDictionaryValueCallBacks);
        CFRelease(pid_number);
        if (attributes == NULL)
        {
            return false;
        }

        SecCodeRef code = NULL;
        const OSStatus code_status =
            SecCodeCopyGuestWithAttributes(NULL, attributes, kSecCSDefaultFlags, &code);
        CFRelease(attributes);
        if (code_status != errSecSuccess || code == NULL)
        {
            return false;
        }

        CFDictionaryRef signing_information = NULL;
        const OSStatus signing_status =
            SecCodeCopySigningInformation(code, kSecCSSigningInformation, &signing_information);
        CFRelease(code);
        if (signing_status != errSecSuccess || signing_information == NULL)
        {
            return false;
        }
        CFStringRef identifier = CFDictionaryGetValue(signing_information, kSecCodeInfoIdentifier);
        const bool allowed = identifier != NULL &&
            CFEqual(identifier, CFSTR(SOUNDOCK_CONTROL_ALLOWED_APP_IDENTIFIER));
        CFRelease(signing_information);
        return allowed;
    }
    return false;
}

// One app process and one driver host own the whole topology. Otherwise two
// separately launched app instances could each acquire different devices and
// independently publish incomplete source plans.
static bool SoundockPeerGroupAllowed(xpc_connection_t peer, const char *role, uint64_t device)
{
    const pid_t pid = xpc_connection_get_pid(peer);
    if (pid <= 0)
        return false;
    const bool app = strcmp(role, SOUNDOCK_CONTROL_ROLE_APP) == 0;
    for (SoundockControlState *s = &gState; s; s = s->next)
    {
        xpc_connection_t existing = app ? s->app : s->driver;
        // A replacement for this same device is handled by registration; all
        // other live devices must belong to the same process.
        if (existing && existing != peer && s->device != device &&
            xpc_connection_get_pid(existing) != pid)
            return false;
    }
    return true;
}

static void SoundockRegisterPeer(xpc_connection_t peer, const char *role, uint64_t device,
                                 const void *manifest, size_t manifest_size)
{
    if (!device || device > SOUNDOCK_MAX_INPUTS || !SoundockRoleAllowed(peer, role) ||
        !SoundockPeerGroupAllowed(peer, role, device))
    {
        SoundockSendError(peer, "role is not allowed for this client");
        xpc_connection_cancel(peer);
        return;
    }
    if (strcmp(role, SOUNDOCK_CONTROL_ROLE_DRIVER) == 0 &&
        !SoundockAcceptManifest(device, manifest, manifest_size))
    {
        // A conflicting or malformed driver manifest could describe a device
        // that is not yet represented. Fail closed until all drivers reconnect.
        gManifestConflict = true;
        SoundockRevokeAll();
        for (SoundockControlState *s = &gState; s; s = s->next)
            if (s->app)
                SoundockSendError(s->app, "invalid or conflicting device manifest");
        SoundockSendError(peer, "invalid or conflicting device manifest");
        xpc_connection_cancel(peer);
        SoundockClearManifestIfNoDrivers();
        return;
    }
    SoundockControlState *old = SoundockFindPeer(peer);
    if (old && ((old->app == peer && strcmp(role, SOUNDOCK_CONTROL_ROLE_APP) != 0) ||
                (old->driver == peer && strcmp(role, SOUNDOCK_CONTROL_ROLE_DRIVER) != 0)))
    {
        SoundockSendError(peer, "connection already registered for another role");
        return;
    }
    SoundockControlState *state = SoundockGetDevice(device);
    if (!state)
    {
        SoundockSendError(peer, "unable to allocate device state");
        SoundockClearManifestIfNoDrivers();
        return;
    }

    if (strcmp(role, SOUNDOCK_CONTROL_ROLE_DRIVER) == 0)
    {
        if (state->driver == peer)
        {
            SoundockSendConfiguration(state, peer);
            return;
        }
        SoundockRevokeAll();
        if (state->driver != NULL)
        {
            xpc_connection_cancel(state->driver);
        }
        SoundockReleaseConnection(&state->driver);
        state->driver = xpc_retain(peer);
        memset(&state->consumers, 0, sizeof(state->consumers));
        state->roster_received = false;
        SoundockSendTopologyToApps();
        SoundockRebuildAll();
        return;
    }

    if (strcmp(role, SOUNDOCK_CONTROL_ROLE_APP) == 0)
    {
        if (state->app != NULL && state->app != peer)
        {
            SoundockSendError(peer, "an app client is already connected");
            xpc_connection_cancel(peer);
            return;
        }
        if (state->app == NULL)
        {
            SoundockRevokeAll();
            state->app = xpc_retain(peer);
            if (!state->consumers.revision)
                state->consumers.revision = 1;
            SoundockSendTopology(state, state->app);
            SoundockRebuildAll();
            return;
        }
        SoundockSendTopology(state, state->app);
        SoundockSendConfiguration(state, state->app);
        SoundockSendConfiguration(state, state->driver);
    }
}

static void SoundockHandleMessage(xpc_connection_t peer, xpc_object_t event)
{
    if (xpc_get_type(event) != XPC_TYPE_DICTIONARY)
    {
        if (event == XPC_ERROR_CONNECTION_INVALID || event == XPC_ERROR_TERMINATION_IMMINENT)
        {
            if (!SoundockFindPeer(peer))
                return;
            SoundockRevokeAll();
            SoundockControlState *state = &gState;
            while (state)
            {
                SoundockControlState *next = state->next;
                if (peer == state->app)
                    SoundockReleaseConnection(&state->app);
                if (peer == state->driver)
                {
                    SoundockReleaseConnection(&state->driver);
                    memset(&state->consumers, 0, sizeof(state->consumers));
                    state->roster_received = false;
                }
                SoundockRemoveEmptyDevice(state);
                state = next;
            }
            SoundockClearManifestIfNoDrivers();
            SoundockSendTopologyToApps();
            SoundockRebuildAll();
        }
        return;
    }

    const char *command = xpc_dictionary_get_string(event, SOUNDOCK_CONTROL_KEY_COMMAND);
    const uint64_t device = xpc_dictionary_get_uint64(event, SOUNDOCK_CONTROL_KEY_DEVICE);
    SoundockControlState *state = device ? SoundockFindDevice(device) : NULL;
    if (state && peer != state->app && peer != state->driver)
        state = NULL;
    if (command && strcmp(command, SOUNDOCK_CONTROL_COMMAND_GOODBYE) == 0)
    {
        if (!state)
            return;
        SoundockRevokeAll();
        if (peer == state->app)
            SoundockReleaseConnection(&state->app);
        if (peer == state->driver)
        {
            SoundockReleaseConnection(&state->driver);
            memset(&state->consumers, 0, sizeof(state->consumers));
            state->roster_received = false;
        }
        SoundockRemoveEmptyDevice(state);
        SoundockClearManifestIfNoDrivers();
        SoundockSendTopologyToApps();
        SoundockRebuildAll();
        return;
    }
    if (command && strcmp(command, SOUNDOCK_CONTROL_COMMAND_ADD_DEVICE) == 0)
    {
        if (!state || peer != state->app ||
            state->device != SOUNDOCK_CONTROL_DEFAULT_DEVICE || !state->driver ||
            xpc_dictionary_get_uint64(event, SOUNDOCK_CONTROL_KEY_VERSION) !=
                SOUNDOCK_CONTROL_PROTOCOL_VERSION)
        {
            SoundockSendError(peer, "only the primary app may request a device");
            return;
        }
        xpc_object_t request = xpc_dictionary_create(NULL, NULL, 0u);
        xpc_dictionary_set_string(request, SOUNDOCK_CONTROL_KEY_COMMAND,
                                  SOUNDOCK_CONTROL_COMMAND_ADD_DEVICE);
        xpc_dictionary_set_uint64(request, SOUNDOCK_CONTROL_KEY_VERSION,
                                  SOUNDOCK_CONTROL_PROTOCOL_VERSION);
        xpc_dictionary_set_uint64(request, SOUNDOCK_CONTROL_KEY_DEVICE, state->device);
        xpc_connection_send_message(state->driver, request);
        xpc_release(request);
        return;
    }
    if (command && strcmp(command, SOUNDOCK_CONTROL_COMMAND_CONSUMERS) == 0)
    {
        size_t size = 0;
        const void *data = xpc_dictionary_get_data(event, SOUNDOCK_CONTROL_KEY_CONSUMERS, &size);
        if (!state || peer != state->driver ||
            xpc_dictionary_get_uint64(event, SOUNDOCK_CONTROL_KEY_VERSION) !=
                SOUNDOCK_CONTROL_PROTOCOL_VERSION ||
            !data || size != sizeof(SoundockConsumerSnapshot))
        {
            SoundockSendError(peer, "invalid consumer roster");
            return;
        }
        SoundockConsumerSnapshot snapshot;
        memcpy(&snapshot, data, sizeof(snapshot));
        if (!snapshot.revision ||
            (state->roster_received && snapshot.revision <= state->consumers.revision) ||
            snapshot.count > SOUNDOCK_MAX_CLIENTS)
            return;
        for (unsigned i = 0; i < snapshot.count; i++)
        {
            if (!snapshot.clients[i].client_id || snapshot.clients[i].pid <= 0 ||
                !snapshot.clients[i].incarnation)
                return;
            for (unsigned j = 0; j < i; j++)
                if (snapshot.clients[i].client_id == snapshot.clients[j].client_id)
                    return;
        }
        SoundockRevokeAll();
        state->consumers = snapshot;
        state->roster_received = true;
        SoundockRebuildAll();
        return;
    }
    if (command != NULL && strcmp(command, SOUNDOCK_CONTROL_COMMAND_RESET_GENERATION) == 0)
    {
        if (!state || peer != state->app)
        {
            SoundockSendError(peer, "only the app may reset the audio generation");
            return;
        }
        SoundockRevokeAll();
        SoundockRebuildAll();
        return;
    }
    const char *role = xpc_dictionary_get_string(event, SOUNDOCK_CONTROL_KEY_ROLE);
    const uint64_t version = xpc_dictionary_get_uint64(event, SOUNDOCK_CONTROL_KEY_VERSION);
    if (command == NULL || strcmp(command, SOUNDOCK_CONTROL_COMMAND_HELLO) != 0 || role == NULL ||
        version != SOUNDOCK_CONTROL_PROTOCOL_VERSION)
    {
        SoundockSendError(peer, "invalid control handshake");
        return;
    }
    size_t manifest_size = 0u;
    const void *manifest = xpc_dictionary_get_data(event, SOUNDOCK_CONTROL_KEY_DEVICES,
                                                    &manifest_size);
    SoundockRegisterPeer(peer, role, xpc_dictionary_get_uint64(event, SOUNDOCK_CONTROL_KEY_DEVICE),
                         manifest, manifest_size);
}

static void SoundockAcceptConnection(xpc_connection_t peer)
{
    // Accepted peers do not inherit the listener queue. Serialize all access to
    // gState, including app resets racing driver registration/disconnection.
    xpc_connection_set_target_queue(peer, dispatch_get_main_queue());
    xpc_connection_set_event_handler(peer, ^(xpc_object_t event) {
        dispatch_assert_queue(dispatch_get_main_queue());
        SoundockHandleMessage(peer, event);
    });
    xpc_connection_activate(peer);
}

int main(void)
{
    gTopologyGeneration = 0u;
    xpc_connection_t listener =
        xpc_connection_create_mach_service(SOUNDOCK_CONTROL_SERVICE_NAME, dispatch_get_main_queue(),
                                           XPC_CONNECTION_MACH_SERVICE_LISTENER);
    if (listener == NULL)
    {
        return EXIT_FAILURE;
    }

    xpc_connection_set_event_handler(listener, ^(xpc_object_t event) {
        if (xpc_get_type(event) == XPC_TYPE_CONNECTION)
        {
            SoundockAcceptConnection((xpc_connection_t)event);
        }
    });
    xpc_connection_activate(listener);
    dispatch_main();
}
