#ifndef SOUNDOCK_SYSTEM_TAP_H
#define SOUNDOCK_SYSTEM_TAP_H

#include "../Shared/SoundockTapRing.h"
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

SoundockSystemTap *SoundockSystemTapCreate(
    SoundockTapRing *ring,
    uint32_t max_callback_frames
);
void SoundockSystemTapDestroy(SoundockSystemTap *tap);

// Creates a private stereo global tap that captures every process except the
// selected bundle family and Soundock itself. macOS 14.2 or later is required.
bool SoundockSystemTapStartExcludingBundleID(
    SoundockSystemTap *tap,
    const char *excluded_bundle_id
) API_AVAILABLE(macos(14.2));
void SoundockSystemTapStop(SoundockSystemTap *tap);
SoundockSystemTapState SoundockSystemTapGetState(const SoundockSystemTap *tap);
OSStatus SoundockSystemTapGetLastError(const SoundockSystemTap *tap);
bool SoundockSystemTapGetRealtimeSnapshot(
    const SoundockSystemTap *tap,
    SoundockRealtimeSnapshot *snapshot
);

#ifdef __cplusplus
}
#endif

#endif
