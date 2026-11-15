#ifndef SOUNDOCK_CONTROL_HUB_H
#define SOUNDOCK_CONTROL_HUB_H

#include "SoundockControlProtocol.h"
#include <dispatch/dispatch.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <xpc/xpc.h>

// Each role owns one hub. Client state remains on its own serial queue; the
// hub queue owns the XPC connection and dispatches device-tagged messages.
typedef void (*SoundockControlHubHandler)(void *, xpc_connection_t, xpc_object_t);
typedef struct SoundockControlHubSlot {
    void *owner;
    uint64_t device;
    dispatch_queue_t queue;
    SoundockControlHubHandler handler;
} SoundockControlHubSlot;
typedef struct SoundockControlHub {
    dispatch_once_t once;
    dispatch_queue_t queue;
    xpc_connection_t connection;
    SoundockControlHubSlot slots[SOUNDOCK_MAX_INPUTS];
} SoundockControlHub;

static inline void SoundockControlHubInit(SoundockControlHub *hub)
{
    dispatch_once(&hub->once, ^{
        hub->queue = dispatch_queue_create("com.kskwtnk.soundock.control-hub",
                                           DISPATCH_QUEUE_SERIAL);
    });
}

static inline void SoundockControlHubDeliver(
    SoundockControlHub *hub, xpc_connection_t connection, xpc_object_t event, bool all)
{
    const uint64_t device = all ? 0u :
        xpc_dictionary_get_uint64(event, SOUNDOCK_CONTROL_KEY_DEVICE);
    for (size_t i = 0u; i < SOUNDOCK_MAX_INPUTS; ++i)
    {
        SoundockControlHubSlot slot = hub->slots[i];
        if (!slot.owner || (!all && device && slot.device != device))
            continue;
        xpc_object_t retained = xpc_retain(event);
        xpc_connection_t source = xpc_retain(connection);
        dispatch_async(slot.queue, ^{
            slot.handler(slot.owner, source, retained);
            xpc_release(retained);
            xpc_release(source);
        });
    }
}

static inline void SoundockControlHubResetLocked(SoundockControlHub *hub)
{
    xpc_connection_t connection = hub->connection;
    if (!connection)
        return;
    hub->connection = NULL;
    SoundockControlHubDeliver(hub, connection, (xpc_object_t)XPC_ERROR_CONNECTION_INTERRUPTED, true);
    xpc_connection_cancel(connection);
    xpc_release(connection);
}

static inline xpc_connection_t SoundockControlHubAttach(
    SoundockControlHub *hub, void *owner, uint64_t device, dispatch_queue_t queue,
    SoundockControlHubHandler handler)
{
    if (!hub || !owner || !device || device > SOUNDOCK_MAX_INPUTS || !queue || !handler)
        return NULL;
    SoundockControlHubInit(hub);
    if (!hub->queue)
        return NULL;
    __block xpc_connection_t result = NULL;
    dispatch_sync(hub->queue, ^{
        SoundockControlHubSlot *slot = &hub->slots[device - 1u];
        if (slot->owner && slot->owner != owner)
            return;
        *slot = (SoundockControlHubSlot){owner, device, queue, handler};
        if (!hub->connection)
        {
            xpc_connection_t connection = xpc_connection_create_mach_service(
                SOUNDOCK_CONTROL_SERVICE_NAME, hub->queue, XPC_CONNECTION_MACH_SERVICE_PRIVILEGED);
            if (!connection)
                return;
            hub->connection = connection;
            xpc_connection_set_event_handler(connection, ^(xpc_object_t event) {
                if (hub->connection != connection)
                    return;
                if (xpc_get_type(event) == XPC_TYPE_ERROR)
                {
                    hub->connection = NULL;
                    SoundockControlHubDeliver(hub, connection, event, true);
                    xpc_connection_cancel(connection);
                    xpc_release(connection);
                }
                else if (xpc_get_type(event) == XPC_TYPE_DICTIONARY)
                    SoundockControlHubDeliver(hub, connection, event, false);
            });
            xpc_connection_activate(connection);
        }
        result = xpc_retain(hub->connection);
    });
    return result;
}

static inline void SoundockControlHubDetach(SoundockControlHub *hub, void *owner, uint64_t device)
{
    if (!hub || !hub->queue || !owner || !device || device > SOUNDOCK_MAX_INPUTS)
        return;
    dispatch_sync(hub->queue, ^{
        SoundockControlHubSlot *slot = &hub->slots[device - 1u];
        if (slot->owner == owner)
            memset(slot, 0, sizeof(*slot));
        for (size_t i = 0u; i < SOUNDOCK_MAX_INPUTS; ++i)
            if (hub->slots[i].owner)
                return;
        if (hub->connection)
        {
            xpc_connection_t connection = hub->connection;
            hub->connection = NULL;
            xpc_connection_cancel(connection);
            xpc_release(connection);
        }
    });
}

static inline void SoundockControlHubReset(SoundockControlHub *hub)
{
    if (hub && hub->queue)
        dispatch_sync(hub->queue, ^{ SoundockControlHubResetLocked(hub); });
}

#endif
