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
    uint64_t device;
    SoundockClientRegistry registry;
    SoundockRouteView routes;
    xpc_connection_t connection;
    dispatch_queue_t control_queue;
    dispatch_source_t retry_timer;
    dispatch_source_t prune_timer;
    unsigned retry_delay_seconds;
    // True while the device-level HAL IO lifecycle is running. A client is
    // active only after its StartIO or ProcessInput has been observed.
    bool device_io_running;
    // Realtime DoIOOperation publishes client IDs here. The control queue
    // drains them and performs the corresponding registry/XPC update; no
    // allocation, logging, or dispatch is performed by the audio callback.
    _Alignas(64) _Atomic(uint32_t) observed_process_input[SOUNDOCK_MAX_CLIENTS];
    void (*add_device_handler)(void *);
    void *add_device_context;
    void (*remove_last_device_handler)(void *);
    void *remove_last_device_context;
    bool stopped;
} SoundockDriverControlClient;
_Static_assert(ATOMIC_INT_LOCK_FREE == 2, "observed client IDs must be lock-free");

// Starts the asynchronous control connection. Service absence is non-fatal:
// the endpoint stays unpublished and input operations return silence until a retry succeeds.
// Start/Stop are non-realtime operations and must not run on the control queue.
// Stop drains queued events before returning so the owner may free the
// client only after all other callbacks using it have also stopped.
bool SoundockDriverControlClientStart(SoundockDriverControlClient *client);
bool SoundockDriverControlClientStartForDevice(SoundockDriverControlClient *client, uint64_t device);
// Logical device clients share one connection. The primary client announces
// the sorted, complete device list before shared banks are published.
bool SoundockDriverControlClientStartWithManifest(
    SoundockDriverControlClient *client, uint64_t device, const uint64_t *devices, size_t count);
// Non-RT, called by the serialized device owner, never by this client's queue.
// The primary client publishes one new device list for the whole connection.
bool SoundockDriverControlClientUpdateManifest(
    SoundockDriverControlClient *client, const uint64_t *devices, size_t count);
// The handler runs on the control queue and must hand off to the device owner.
void SoundockDriverControlClientSetAddDeviceHandler(
    SoundockDriverControlClient *, void (*handler)(void *), void *context);
void SoundockDriverControlClientSetRemoveLastDeviceHandler(
    SoundockDriverControlClient *, void (*handler)(void *), void *context);
// Non-RT. Includes inactive registrations; callers must serialize new registrations.
// Suspend keeps the client and queue alive for callbacks holding its address.
void SoundockDriverControlClientSuspend(SoundockDriverControlClient *);
void SoundockDriverControlClientResume(SoundockDriverControlClient *);

// Called when the driver's device-level IO counter transitions 0 -> 1.
// The state is supplied by the HAL lifecycle, never inferred from the roster.
void SoundockDriverControlClientDeviceStarted(SoundockDriverControlClient *);

// Non-RT registry updates synchronously close old delivery before returning.
void SoundockDriverControlClientAdd(SoundockDriverControlClient *, uint32_t, int32_t);
void SoundockDriverControlClientRemove(SoundockDriverControlClient *, uint32_t);
void SoundockDriverControlClientIO(SoundockDriverControlClient *, uint32_t, bool);
// Realtime-safe observation used when HAL omits StartIO for an IOProc. The
// actual activation and route publication happen on the serialized queue.
void SoundockDriverControlClientObserveProcessInput(SoundockDriverControlClient *, uint32_t);
// Called when the driver's device-level IO counter reaches zero. This is a
// lifecycle boundary, not merely one client's StopIO: HAL may omit StartIO
// for additional IOProcs but still issue their StopIO callbacks.
void SoundockDriverControlClientDeviceStopped(SoundockDriverControlClient *, uint32_t);
void SoundockDriverControlClientStop(SoundockDriverControlClient *client);

#ifdef __cplusplus
}
#endif

#endif
