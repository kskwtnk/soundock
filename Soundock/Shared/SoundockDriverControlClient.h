#ifndef SOUNDOCK_DRIVER_CONTROL_CLIENT_H
#define SOUNDOCK_DRIVER_CONTROL_CLIENT_H

#include "SoundockRoutes.h"

#include <stdbool.h>
#include <stddef.h>
#include <xpc/xpc.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct SoundockDriverControlClient {
    uint64_t last_generation;
    SoundockClientRegistry registry;
    SoundockRouteView routes;
    xpc_connection_t connection;
    dispatch_queue_t control_queue;
    dispatch_source_t retry_timer;
    unsigned retry_delay_seconds;
    bool stopped;
} SoundockDriverControlClient;

// Starts the asynchronous control connection. Service absence is non-fatal:
// the endpoint stays unpublished and ReadInput returns silence until a retry succeeds.
// Start/Stop are non-realtime operations. The driver owns this client for its
// process lifetime, including delivery of cancelled XPC/timer events.
bool SoundockDriverControlClientStart(SoundockDriverControlClient *client);

// Non-RT registry updates synchronously close old delivery before returning.
void SoundockDriverControlClientAdd(SoundockDriverControlClient *, uint32_t, int32_t, const char *);
void SoundockDriverControlClientRemove(SoundockDriverControlClient *, uint32_t);
void SoundockDriverControlClientIO(SoundockDriverControlClient *, uint32_t, bool);
void SoundockDriverControlClientStop(SoundockDriverControlClient *client);

#ifdef __cplusplus
}
#endif

#endif
