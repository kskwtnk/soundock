#ifndef SOUNDOCK_SYSTEM_TAP_H
#define SOUNDOCK_SYSTEM_TAP_H

#include "../Shared/SoundockTapRing.h"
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

SoundockSystemTap *SoundockSystemTapCreate(
    SoundockTapRing *ring,
    uint32_t max_callback_frames
);
void SoundockSystemTapDestroy(SoundockSystemTap *tap);

// Creates a private stereo global tap. Before creating the tap, Soundock
// queries Core Audio process objects and excludes only processes that are
// actively reading from the Soundock virtual input. This prevents a meeting
// app from receiving audio that it has already received through the virtual
// input, without relying on bundle-ID or helper-process exceptions.
// macOS 14.2 or later is required.
bool SoundockSystemTapStartGlobalExcludingVirtualInputConsumers(
    SoundockSystemTap *tap,
    const char *virtual_device_uid
) API_AVAILABLE(macos(14.2));

// Returns a stable snapshot signature for the Core Audio processes currently
// using virtual_device_uid as an input. Call only from a non-realtime thread;
// a changed value requires the caller to stop and rebuild the tap.
uint64_t SoundockSystemTapVirtualInputConsumerSignature(
    const char *virtual_device_uid
);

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
bool SoundockSystemTapGetRealtimeSnapshot(
    const SoundockSystemTap *tap,
    SoundockRealtimeSnapshot *snapshot
);

#ifdef __cplusplus
}
#endif

#endif
