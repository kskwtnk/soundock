#ifndef SOUNDOCK_SYSTEM_TAP_H
#define SOUNDOCK_SYSTEM_TAP_H

#include "../AudioCore/SoundockTapRing.h"
#include "SoundockAppRingClient.h"
#include "../AudioCore/SoundockMixer.h"
#include "../AudioCore/SoundockRealtimeDiagnostics.h"

#include <CoreAudio/CoreAudio.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct SoundockSystemTap SoundockSystemTap;

typedef uint32_t (*SoundockSystemTapFrameWriter)(
    void *context,
    const float *source,
    uint32_t frame_count
);

#define SOUNDOCK_CAPTURE_ROUTES_FAILURE_PROCESS (1u << 0)
#define SOUNDOCK_CAPTURE_ROUTES_FAILURE_TAP (1u << 1)
#define SOUNDOCK_CAPTURE_ROUTES_FAILURE_ALLOCATION (1u << 2)
#define SOUNDOCK_CAPTURE_ROUTES_FAILURE_MAPPING (1u << 3)

SoundockSystemTap *SoundockSystemTapCreate(
    SoundockTapRing *ring,
    uint32_t max_callback_frames
);
void SoundockSystemTapDestroy(SoundockSystemTap *tap);

// Non-RT. Process IDs are Core Audio AudioObjectIDs, never PIDs.
// An inclusive list must not be empty.
bool SoundockSystemTapStart(
    SoundockSystemTap *, const AudioObjectID *, uint32_t)
    API_AVAILABLE(macos(14.2));

// When no physical microphone is selected, the tap is the sole producer for
// the App→Driver ring. The writer and mixer control are installed only while
// the tap is stopped, so the callback remains allocation- and lock-free.
void SoundockSystemTapSetSystemOnlyWriter(
    SoundockSystemTap *tap,
    SoundockSystemTapFrameWriter writer,
    void *writer_context,
    SoundockMixerControl *mixer_control
);
void SoundockSystemTapStop(SoundockSystemTap *tap);
OSStatus SoundockSystemTapGetLastError(const SoundockSystemTap *tap);

typedef struct SoundockCaptureDiagnosticsSnapshot {
    SoundockRealtimeSnapshot process_tap;
    SoundockRealtimeSnapshot common_mix;
    SoundockAppRingStats tap_to_microphone_ring;
    SoundockAppRingStats app_to_driver_rings;
    uint32_t app_to_driver_client_ring_count;
    SoundockAppClientRingStats app_to_driver_client_rings[SOUNDOCK_MAX_CLIENTS];
    SoundockConsumerSnapshot consumers;
    uint32_t process_count;
    int32_t process_pids[SOUNDOCK_MAX_CLIENTS];
    uint32_t process_object_ids[SOUNDOCK_MAX_CLIENTS];
} SoundockCaptureDiagnosticsSnapshot;

// Serial non-RT owner. Stop AUHAL and drain its conversion writer before lifecycle changes.
typedef struct SoundockCaptureRoutes SoundockCaptureRoutes;
SoundockCaptureRoutes *SoundockCaptureRoutesCreate(SoundockAppRingClient *);
void SoundockCaptureRoutesStop(SoundockCaptureRoutes *);
void SoundockCaptureRoutesDestroy(SoundockCaptureRoutes *);
// Non-RT aggregate snapshot. It contains metrics and identities only; PCM is
// never retained. Returns false when routes are unavailable.
bool SoundockCaptureRoutesGetDiagnostics(
    SoundockCaptureRoutes *, SoundockCaptureDiagnosticsSnapshot *);

// Single conversion worker passes 48 kHz normalized stereo microphone PCM here.
uint32_t SoundockCaptureRoutesWriteMicrophone(void *, const float *, uint32_t);

// One inclusive tap per active input. Selection is row-major by input and
// process; microphone writes are fanned out by the single conversion worker.
typedef struct SoundockInputCaptureGraph SoundockInputCaptureGraph;
SoundockInputCaptureGraph *SoundockInputCaptureGraphCreate(
    SoundockAppRingClient *const *, uint32_t, uint64_t,
    const AudioObjectID *, uint32_t, const bool *, bool);
bool SoundockInputCaptureGraphStart(SoundockInputCaptureGraph *);
void SoundockInputCaptureGraphActivate(SoundockInputCaptureGraph *);
uint32_t SoundockInputCaptureGraphWriteMicrophone(void *, const float *, uint32_t);
bool SoundockInputCaptureGraphGetDiagnostics(
    SoundockInputCaptureGraph *, SoundockCaptureDiagnosticsSnapshot *);
uint32_t SoundockInputCaptureGraphGetDestinationCount(const SoundockInputCaptureGraph *);
bool SoundockInputCaptureGraphGetDestinationDiagnostics(
    SoundockInputCaptureGraph *, uint32_t, uint64_t *, SoundockCaptureDiagnosticsSnapshot *);
void SoundockInputCaptureGraphDestroy(SoundockInputCaptureGraph *);

#ifdef __cplusplus
}
#endif

#endif
