#ifndef SOUNDOCK_SYSTEM_TAP_H
#define SOUNDOCK_SYSTEM_TAP_H

#include "../Shared/SoundockTapRing.h"
#include "../Shared/SoundockAppRingClient.h"
#include "../Shared/SoundockMixer.h"
#include "../Shared/SoundockRealtimeDiagnostics.h"

#include <CoreAudio/CoreAudio.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct SoundockSystemTap SoundockSystemTap;

typedef enum SoundockSystemTapState {
    kSoundockSystemTapStopped = 0,
    kSoundockSystemTapRunning,
    kSoundockSystemTapUnavailable,
    kSoundockSystemTapFailed
} SoundockSystemTapState;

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

// Non-RT. Captures a stereo mix of only the specified Core Audio process
// AudioObjectIDs. The arguments are never PIDs.
bool SoundockSystemTapStartIncludingProcesses(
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
SoundockSystemTapState SoundockSystemTapGetState(const SoundockSystemTap *tap);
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

// Main/non-RT owner. Stop the single AUHAL writer before Stop/Configure/Destroy.
typedef struct SoundockCaptureRoutes SoundockCaptureRoutes;
SoundockCaptureRoutes *SoundockCaptureRoutesCreate(SoundockAppRingClient *);
void SoundockCaptureRoutesStop(SoundockCaptureRoutes *);
void SoundockCaptureRoutesDestroy(SoundockCaptureRoutes *);
bool SoundockCaptureRoutesConfigure(SoundockCaptureRoutes *, bool microphone);
bool SoundockCaptureRoutesChanged(SoundockCaptureRoutes *);
uint32_t SoundockCaptureRoutesProcessCount(SoundockCaptureRoutes *);
uint32_t SoundockCaptureRoutesGetFailureFlags(const SoundockCaptureRoutes *);
OSStatus SoundockCaptureRoutesGetLastError(const SoundockCaptureRoutes *);
// Non-RT aggregate snapshot. It contains metrics and identities only; PCM is
// never retained. Returns false when routes are unavailable.
bool SoundockCaptureRoutesGetDiagnostics(
    SoundockCaptureRoutes *, SoundockCaptureDiagnosticsSnapshot *);
// Single AUHAL callback passes normalized stereo mic here.
uint32_t SoundockCaptureRoutesWriteMicrophone(void *, const float *, uint32_t);

#ifdef __cplusplus
}
#endif

#endif
