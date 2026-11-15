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

typedef enum SoundockSystemTapSelection {
    SoundockSystemTapIncludeProcesses,
    SoundockSystemTapExcludeProcesses
} SoundockSystemTapSelection;

// Non-RT. Process IDs are Core Audio AudioObjectIDs, never PIDs.
// An empty exclusion list captures the global mix. An inclusive list must not
// be empty. A global tap must not be created with an incomplete exclusion list.
bool SoundockSystemTapStart(
    SoundockSystemTap *, const AudioObjectID *, uint32_t, SoundockSystemTapSelection)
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

typedef struct SoundockCaptureMixDestination {
    SoundockAppRingClient *client;
    const bool *selected_sources;
    SoundockRealtimeObserver *mix_observer;
} SoundockCaptureMixDestination;

// One prevalidated producer renders an already time-aligned source block to
// each distinct destination. The destination array, masks, buffers, and client
// lifetimes must remain valid through the call; no allocation or locking is
// performed here. Every destination must have a complete mask when sources are
// present. Scratch must not overlap any input. This function does not align
// independent clocks or resolve source ownership.
//
// Checks every destination's generation before writing, then returns the
// smallest number of frames written, or zero on invalid input or an unavailable
// destination. Earlier destinations can already have written
// when a later write fails; each bank's generation/valid gate prevents stale
// PCM from being delivered following a topology change.
uint32_t SoundockCaptureMixDestinations(
    const SoundockCaptureMixDestination *destinations, uint32_t destination_count,
    uint64_t generation, const SoundockMixerConfiguration *configuration,
    const SoundockMixerSource *sources, uint32_t source_count,
    const float *microphone, uint32_t microphone_frames,
    float *scratch, uint32_t frame_count);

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
void SoundockInputCaptureGraphDestroy(SoundockInputCaptureGraph *);

#ifdef __cplusplus
}
#endif

#endif
