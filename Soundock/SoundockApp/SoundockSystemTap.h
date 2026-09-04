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
    kSoundockSystemTapWaitingForProcess,
    kSoundockSystemTapFailed
} SoundockSystemTapState;

SoundockSystemTap *SoundockSystemTapCreate(
    SoundockTapRing *ring,
    uint32_t max_callback_frames
);
void SoundockSystemTapDestroy(SoundockSystemTap *tap);

// Creates a private stereo inclusive process tap for the exact bundle IDs
// currently represented by Core Audio process objects. Every process object
// with one of these bundle IDs is included; all other system audio is absent.
// If bundle_id_count is zero, the tap is stopped and the call succeeds.
// If selected applications are not running, the tap enters the waiting state
// and the call succeeds without creating a tap. macOS 14.2 or later is
// required when at least one selected process is running.
bool SoundockSystemTapStartForBundleIDs(
    SoundockSystemTap *tap,
    const char * const *bundle_ids,
    uint32_t bundle_id_count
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
