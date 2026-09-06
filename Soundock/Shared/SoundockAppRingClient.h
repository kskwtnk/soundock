#ifndef SOUNDOCK_APP_RING_CLIENT_H
#define SOUNDOCK_APP_RING_CLIENT_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct SoundockAppRingClient SoundockAppRingClient;

typedef enum SoundockAppRingClientState {
    kSoundockAppRingClientStopped = 0,
    kSoundockAppRingClientConnecting,
    kSoundockAppRingClientConnected,
    kSoundockAppRingClientFailed
} SoundockAppRingClientState;

typedef struct SoundockAppRingStats {
    uint64_t generation;
    uint64_t fill_frames;
    uint64_t underrun_frames;
    uint64_t overrun_frames;
    uint64_t write_frame_index;
    uint64_t read_frame_index;
    uint64_t discarded_frames;
} SoundockAppRingStats;

SoundockAppRingClient *SoundockAppRingClientCreate(void);
bool SoundockAppRingClientStart(SoundockAppRingClient *client);
// Non-realtime request to revoke both endpoints and publish fresh rings. This
// is used before a source/tap reconfiguration so stale mixed audio cannot be
// read by the virtual-input driver after the route changes.
bool SoundockAppRingClientRequestGenerationReset(SoundockAppRingClient *client);
void SoundockAppRingClientStop(SoundockAppRingClient *client);
void SoundockAppRingClientDestroy(SoundockAppRingClient *client);

// Retained for the Phase 3 Driver→App ring ABI. The current input-only app
// does not install a physical-output callback that calls this function.
uint32_t SoundockAppRingClientReadFrames(
    void *context,
    float *destination,
    uint32_t frame_count
);

// Retained for the Phase 3 fan-out ABI. The current input-only app supplies
// the mixer from the selected-process tap ring instead.
uint32_t SoundockAppRingClientReadSystemForMix(
    void *context,
    float *destination,
    uint32_t frame_count
);

// Realtime-safe producer for the App→Driver mixed-audio ring. The complete
// request is written or dropped; no blocking or partial write is performed.
uint32_t SoundockAppRingClientWriteFrames(
    void *context,
    const float *source,
    uint32_t frame_count
);

SoundockAppRingClientState SoundockAppRingClientGetState(
    const SoundockAppRingClient *client
);
// UINT64_MAX: helper does not report driver status (or app disconnected).
// 0: no driver mapping acknowledged. Otherwise: validated driver generation.
uint64_t SoundockAppRingClientGetDriverReadyGeneration(const SoundockAppRingClient *client);
SoundockAppRingStats SoundockAppRingClientGetStats(SoundockAppRingClient *client);
SoundockAppRingStats SoundockAppRingClientGetMixedStats(SoundockAppRingClient *client);
SoundockAppRingStats SoundockAppRingClientGetSystemFanoutStats(SoundockAppRingClient *client);

#ifdef __cplusplus
}
#endif

#endif
