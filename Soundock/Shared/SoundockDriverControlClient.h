#ifndef SOUNDOCK_DRIVER_CONTROL_CLIENT_H
#define SOUNDOCK_DRIVER_CONTROL_CLIENT_H

#include "SoundockRoutes.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <xpc/xpc.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SOUNDOCK_IO_DIAGNOSTIC_SLOTS (SOUNDOCK_MAX_CLIENTS * 4u)

typedef struct SoundockIODiagnosticSlot {
    // key = operation ID in the high 32 bits and client ID in the low 32 bits.
    // A zero key is unused. DoIOOperation IDs used by Core Audio are nonzero.
    _Atomic(uint64_t) key;
    _Atomic(uintptr_t) main_buffer;
    _Atomic(uintptr_t) secondary_buffer;
    _Atomic(uint32_t) frame_count;
    _Atomic(uint64_t) call_count;
    // Read and written only by the serialized non-RT control queue.
    uint64_t logged_call_count;
} SoundockIODiagnosticSlot;

typedef struct SoundockDriverControlClient {
    uint64_t last_generation;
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
    // Fixed storage for realtime DoIOOperation observations. The callback
    // performs bounded open addressing and lock-free atomic updates only; the
    // existing one-second control timer emits the diagnostic logs.
    _Alignas(64) SoundockIODiagnosticSlot io_diagnostics[SOUNDOCK_IO_DIAGNOSTIC_SLOTS];
    _Atomic(uint64_t) dropped_io_diagnostics;
    bool stopped;
} SoundockDriverControlClient;
_Static_assert(ATOMIC_INT_LOCK_FREE == 2, "observed client IDs must be lock-free");
_Static_assert(ATOMIC_LLONG_LOCK_FREE == 2, "IO diagnostic counters must be lock-free");
_Static_assert(ATOMIC_POINTER_LOCK_FREE == 2, "IO diagnostic addresses must be lock-free");

// Starts the asynchronous control connection. Service absence is non-fatal:
// the endpoint stays unpublished and input operations return silence until a retry succeeds.
// Start/Stop are non-realtime operations. The driver owns this client for its
// process lifetime, including delivery of cancelled XPC/timer events.
bool SoundockDriverControlClientStart(SoundockDriverControlClient *client);

// Called when the driver's device-level IO counter transitions 0 -> 1.
// The state is supplied by the HAL lifecycle, never inferred from the roster.
void SoundockDriverControlClientDeviceStarted(SoundockDriverControlClient *);

// Non-RT registry updates synchronously close old delivery before returning.
void SoundockDriverControlClientAdd(SoundockDriverControlClient *, uint32_t, int32_t, const char *);
void SoundockDriverControlClientRemove(SoundockDriverControlClient *, uint32_t);
void SoundockDriverControlClientIO(SoundockDriverControlClient *, uint32_t, bool);
// Realtime-safe observation used when HAL omits StartIO for an IOProc. The
// actual activation and route publication happen on the serialized queue.
void SoundockDriverControlClientObserveProcessInput(SoundockDriverControlClient *, uint32_t);
// Realtime-safe DoIOOperation observation. All fields are copied into fixed
// lock-free atomic slots and logged later from the non-realtime control queue.
void SoundockDriverControlClientRecordIO(
    SoundockDriverControlClient *, uint32_t operation_id, uint32_t client_id,
    const void *main_buffer, const void *secondary_buffer, uint32_t frame_count);
// Called when the driver's device-level IO counter reaches zero. This is a
// lifecycle boundary, not merely one client's StopIO: HAL may omit StartIO
// for additional IOProcs but still issue their StopIO callbacks.
void SoundockDriverControlClientDeviceStopped(SoundockDriverControlClient *, uint32_t);
void SoundockDriverControlClientStop(SoundockDriverControlClient *client);

#ifdef __cplusplus
}
#endif

#endif
