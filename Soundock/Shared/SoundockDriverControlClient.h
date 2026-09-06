#ifndef SOUNDOCK_DRIVER_CONTROL_CLIENT_H
#define SOUNDOCK_DRIVER_CONTROL_CLIENT_H

#include "SoundockDriverRingEndpoint.h"

#include <stdbool.h>
#include <stddef.h>
#include <xpc/xpc.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct SoundockDriverControlClient {
    xpc_connection_t connection;
    dispatch_queue_t control_queue;
    dispatch_source_t retry_timer;
    unsigned retry_delay_seconds;
    bool stopped;
    SoundockDriverRingEndpoint *output_endpoint;
    SoundockDriverRingEndpoint *input_endpoint;
    SoundockDriverRingMapping output_mapping;
    SoundockDriverRingMapping input_mapping;
    void *output_mapped_address;
    void *input_mapped_address;
    size_t mapped_size;
} SoundockDriverControlClient;

// Starts the asynchronous control connection. Service absence is non-fatal:
// the endpoint stays unpublished and ReadInput returns silence until a retry succeeds.
// Start/Stop are non-realtime operations. The driver owns this client for its
// process lifetime, including delivery of cancelled XPC/timer events.
bool SoundockDriverControlClientStart(
    SoundockDriverControlClient *client,
    SoundockDriverRingEndpoint *output_endpoint,
    SoundockDriverRingEndpoint *input_endpoint
);

void SoundockDriverControlClientStop(SoundockDriverControlClient *client);

#ifdef __cplusplus
}
#endif

#endif
