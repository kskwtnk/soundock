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
#define SOUNDOCK_CAPTURE_ROUTES_FAILURE_PROCESS_LIMIT (1u << 4)
#define SOUNDOCK_CAPTURE_ROUTE_PROCESS_LIMIT 2u

SoundockSystemTap *SoundockSystemTapCreate(
    SoundockTapRing *ring,
    uint32_t max_callback_frames
);
void SoundockSystemTapDestroy(SoundockSystemTap *tap);

// Non-RT. Captures only the specified Core Audio process AudioObjectID.
// The argument is never a PID.
bool SoundockSystemTapStartIncludingProcess(SoundockSystemTap *, AudioObjectID)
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
// Single AUHAL callback passes normalized stereo mic here. Fixed routes only.
uint32_t SoundockCaptureRoutesWriteMicrophone(void *, const float *, uint32_t);

#ifdef __cplusplus
}
#endif

#endif
