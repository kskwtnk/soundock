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
    SoundockDriverRingEndpoint *output_endpoint;
    SoundockDriverRingMapping output_mapping;
    void *mapped_address;
    size_t mapped_size;
} SoundockDriverControlClient;

// Starts the asynchronous control connection. Service absence is non-fatal:
// the endpoint stays unpublished and WriteMix continues by dropping frames.
bool SoundockDriverControlClientStart(
    SoundockDriverControlClient *client,
    SoundockDriverRingEndpoint *output_endpoint
);

void SoundockDriverControlClientStop(SoundockDriverControlClient *client);

#ifdef __cplusplus
}
#endif

#endif
