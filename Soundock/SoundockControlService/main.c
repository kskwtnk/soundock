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
    SoundockConsumerSnapshot consumers;
    xpc_connection_t app;
    xpc_connection_t driver;
    void *mixed_ring;
    size_t mapped_size;
    xpc_object_t mixed_ring_object;
    uint64_t generation;
    uint64_t driver_ready_generation;
} SoundockControlState;

static SoundockControlState gState;

static void SoundockReleaseConnection(xpc_connection_t *connection)
{
    if (*connection != NULL)
    {
        xpc_release(*connection);
        *connection = NULL;
    }
}

static void SoundockDestroyRing(void)
{
    if (gState.mixed_ring)
        atomic_store_explicit(&((SoundockRouteBank *)gState.mixed_ring)->valid, 0,
                              memory_order_release);
    if (gState.mixed_ring_object)
        xpc_release(gState.mixed_ring_object);
    if (gState.mixed_ring)
        munmap(gState.mixed_ring, gState.mapped_size);
    gState.mixed_ring = NULL;
    gState.mixed_ring_object = NULL;
    gState.mapped_size = 0;
    gState.driver_ready_generation = 0;
}
static bool SoundockCreateRing(void)
{
    SoundockDestroyRing();
    if (!gState.consumers.revision)
        return false;
    size_t size = SoundockRouteBankSize(gState.consumers.count);
    long page = sysconf(_SC_PAGESIZE);
    if (page <= 0 || !size)
        return false;
    size = (size + (size_t)page - 1) & ~((size_t)page - 1);
    void *address = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_ANON | MAP_SHARED, -1, 0);
    if (address == MAP_FAILED)
        return false;
    // Random initial session seed prevents helper restart from reusing a generation.
    if (!gState.generation)
    {
        arc4random_buf(&gState.generation, sizeof(gState.generation));
        gState.generation &= UINT64_MAX >> 1;
    }
    if (++gState.generation == 0)
        ++gState.generation;
    SoundockConsumerSnapshot snapshot = gState.consumers;
    snapshot.generation = gState.generation;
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
    gState.mixed_ring = address;
    gState.mapped_size = size;
    gState.mixed_ring_object = object;
    return true;
}

static void SoundockSendError(xpc_connection_t peer, const char *message)
{
    xpc_object_t reply = xpc_dictionary_create(NULL, NULL, 0u);
    xpc_dictionary_set_string(reply, SOUNDOCK_CONTROL_KEY_ERROR, message);
    xpc_connection_send_message(peer, reply);
    xpc_release(reply);
}

static void SoundockSendRevoke(xpc_connection_t peer)
{
    if (peer == NULL)
    {
        return;
    }
    xpc_object_t message = xpc_dictionary_create(NULL, NULL, 0u);
    xpc_dictionary_set_string(message, SOUNDOCK_CONTROL_KEY_COMMAND,
                              SOUNDOCK_CONTROL_COMMAND_REVOKE);
    xpc_dictionary_set_uint64(message, SOUNDOCK_CONTROL_KEY_GENERATION, gState.generation);
    xpc_connection_send_message(peer, message);
    xpc_release(message);
}

static void SoundockSendDriverStatus(void)
{
    if (gState.app == NULL)
    {
        return;
    }
    xpc_object_t message = xpc_dictionary_create(NULL, NULL, 0u);
    xpc_dictionary_set_string(message, SOUNDOCK_CONTROL_KEY_COMMAND,
                              SOUNDOCK_CONTROL_COMMAND_DRIVER_STATUS);
    xpc_dictionary_set_uint64(message, SOUNDOCK_CONTROL_KEY_DRIVER_READY_GENERATION,
                              gState.driver_ready_generation);
    xpc_connection_send_message(gState.app, message);
    xpc_release(message);
}

static void SoundockSendConfiguration(xpc_connection_t peer)
{
    if (peer == NULL || gState.mixed_ring_object == NULL)
    {
        return;
    }
    xpc_object_t message = xpc_dictionary_create(NULL, NULL, 0u);
    xpc_dictionary_set_string(message, SOUNDOCK_CONTROL_KEY_COMMAND,
                              SOUNDOCK_CONTROL_COMMAND_CONFIGURE);
    xpc_dictionary_set_uint64(message, SOUNDOCK_CONTROL_KEY_VERSION,
                              SOUNDOCK_CONTROL_PROTOCOL_VERSION);
    xpc_dictionary_set_uint64(message, SOUNDOCK_CONTROL_KEY_GENERATION, gState.generation);
    xpc_dictionary_set_uint64(message, SOUNDOCK_CONTROL_KEY_MAPPED_SIZE,
                              (uint64_t)gState.mapped_size);
    xpc_dictionary_set_value(message, SOUNDOCK_CONTROL_KEY_ROUTES, gState.mixed_ring_object);
    xpc_dictionary_set_uint64(message, SOUNDOCK_CONTROL_KEY_REVISION, gState.consumers.revision);
    xpc_dictionary_set_uint64(message, SOUNDOCK_CONTROL_KEY_DRIVER_READY_GENERATION,
                              gState.driver_ready_generation);
    xpc_connection_send_message(peer, message);
    xpc_release(message);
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

static void SoundockRegisterPeer(xpc_connection_t peer, const char *role)
{
    if (!SoundockRoleAllowed(peer, role))
    {
        SoundockSendError(peer, "role is not allowed for this client");
        xpc_connection_cancel(peer);
        return;
    }

    if (strcmp(role, SOUNDOCK_CONTROL_ROLE_DRIVER) == 0)
    {
        if (gState.driver == peer)
        {
            SoundockSendConfiguration(peer);
            return;
        }
        if (gState.driver != NULL && gState.driver != peer)
        {
            xpc_connection_cancel(gState.driver);
        }
        SoundockReleaseConnection(&gState.driver);
        gState.driver_ready_generation = 0u;
        SoundockSendDriverStatus();
        gState.driver = xpc_retain(peer);
        SoundockSendRevoke(gState.app);
        SoundockDestroyRing();
        memset(&gState.consumers, 0, sizeof(gState.consumers));
        return;
    }

    if (strcmp(role, SOUNDOCK_CONTROL_ROLE_APP) == 0)
    {
        if (gState.app != NULL && gState.app != peer)
        {
            SoundockSendError(peer, "an app client is already connected");
            xpc_connection_cancel(peer);
            return;
        }
        if (gState.app == NULL)
        {
            gState.app = xpc_retain(peer);
            if (!gState.consumers.revision)
                gState.consumers.revision = 1;
            if (gState.consumers.revision && !SoundockCreateRing())
            {
                SoundockSendError(peer, "unable to create shared ring");
                SoundockReleaseConnection(&gState.app);
                return;
            }
        }
        SoundockSendConfiguration(gState.app);
        SoundockSendConfiguration(gState.driver);
    }
}

static void SoundockHandleMessage(xpc_connection_t peer, xpc_object_t event)
{
    if (xpc_get_type(event) != XPC_TYPE_DICTIONARY)
    {
        if (event == XPC_ERROR_CONNECTION_INVALID || event == XPC_ERROR_TERMINATION_IMMINENT)
        {
            if (peer == gState.app)
            {
                SoundockSendRevoke(gState.driver);
                SoundockReleaseConnection(&gState.app);
                SoundockDestroyRing();
            }
            if (peer == gState.driver)
            {
                SoundockReleaseConnection(&gState.driver);
                memset(&gState.consumers, 0, sizeof(gState.consumers));
                gState.driver_ready_generation = 0u;
                SoundockSendDriverStatus();
                SoundockSendRevoke(gState.app);
                SoundockDestroyRing();
            }
        }
        return;
    }

    const char *command = xpc_dictionary_get_string(event, SOUNDOCK_CONTROL_KEY_COMMAND);
    if (command && strcmp(command, SOUNDOCK_CONTROL_COMMAND_CONSUMERS) == 0)
    {
        size_t size = 0;
        const void *data = xpc_dictionary_get_data(event, SOUNDOCK_CONTROL_KEY_CONSUMERS, &size);
        if (peer != gState.driver ||
            xpc_dictionary_get_uint64(event, SOUNDOCK_CONTROL_KEY_VERSION) !=
                SOUNDOCK_CONTROL_PROTOCOL_VERSION ||
            !data || size != sizeof(SoundockConsumerSnapshot))
        {
            SoundockSendError(peer, "invalid consumer roster");
            return;
        }
        SoundockConsumerSnapshot snapshot;
        memcpy(&snapshot, data, sizeof(snapshot));
        if (!snapshot.revision || snapshot.revision <= gState.consumers.revision ||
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
        SoundockDestroyRing();
        SoundockSendRevoke(gState.app);
        SoundockSendRevoke(gState.driver);
        gState.consumers = snapshot;
        if (gState.app && SoundockCreateRing())
        {
            SoundockSendConfiguration(gState.driver);
            SoundockSendConfiguration(gState.app);
        }
        return;
    }
    if (command != NULL && strcmp(command, SOUNDOCK_CONTROL_COMMAND_DRIVER_READY) == 0)
    {
        const uint64_t generation =
            xpc_dictionary_get_uint64(event, SOUNDOCK_CONTROL_KEY_GENERATION);
        if (peer == gState.driver && gState.mixed_ring != NULL && generation == gState.generation)
        {
            gState.driver_ready_generation = generation;
            SoundockSendDriverStatus();
        }
        return;
    }
    if (command != NULL && strcmp(command, SOUNDOCK_CONTROL_COMMAND_RESET_GENERATION) == 0)
    {
        if (peer != gState.app)
        {
            SoundockSendError(peer, "only the app may reset the audio generation");
            return;
        }
        SoundockSendRevoke(gState.app);
        SoundockSendRevoke(gState.driver);
        if (!SoundockCreateRing())
        {
            SoundockSendError(peer, "unable to reset shared ring");
            return;
        }
        SoundockSendConfiguration(gState.app);
        SoundockSendConfiguration(gState.driver);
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
    SoundockRegisterPeer(peer, role);
}

static void SoundockAcceptConnection(xpc_connection_t peer)
{
    // Accepted peers do not inherit the listener queue. Serialize all access to
    // gState, including app resets racing driver registration/disconnection.
    xpc_connection_set_target_queue(peer, dispatch_get_main_queue());
    xpc_connection_set_event_handler(peer, ^(xpc_object_t event) {
        SoundockHandleMessage(peer, event);
    });
    xpc_connection_activate(peer);
}

int main(void)
{
    gState.generation = 0u;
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
