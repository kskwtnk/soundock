#ifndef SOUNDOCK_APP_RING_CLIENT_H
#define SOUNDOCK_APP_RING_CLIENT_H

#include <stdbool.h>
#include <stdint.h>
#include "SoundockRoutes.h"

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

typedef struct SoundockAppClientRingStats {
    uint32_t client_id;
    int32_t pid;
    uint64_t incarnation;
    SoundockAppRingStats ring;
} SoundockAppClientRingStats;

// Non-RT coherent metadata copy; false while disconnected or revoked.
bool SoundockAppRingClientCopyConsumers(SoundockAppRingClient *, SoundockConsumerSnapshot *);
uint32_t SoundockAppRingClientWriteAll(SoundockAppRingClient *, uint64_t, const float *, uint32_t);

SoundockAppRingClient *SoundockAppRingClientCreate(void);
bool SoundockAppRingClientStart(SoundockAppRingClient *client);
// Non-realtime request to revoke the route bank and publish fresh rings. This
// is used before a source/tap reconfiguration so stale mixed audio cannot be
// read by the virtual-input driver after the route changes.
bool SoundockAppRingClientRequestGenerationReset(SoundockAppRingClient *client);
void SoundockAppRingClientStop(SoundockAppRingClient *client);
void SoundockAppRingClientDestroy(SoundockAppRingClient *client);

SoundockAppRingClientState SoundockAppRingClientGetState(
    const SoundockAppRingClient *client
);
// UINT64_MAX: helper does not report driver status (or app disconnected).
// 0: no driver mapping acknowledged. Otherwise: validated driver generation.
uint64_t SoundockAppRingClientGetDriverReadyGeneration(const SoundockAppRingClient *client);
SoundockAppRingStats SoundockAppRingClientGetMixedStats(SoundockAppRingClient *client);
// Non-RT snapshot of each independent client ring. Returns the number copied.
uint32_t SoundockAppRingClientCopyClientStats(
    SoundockAppRingClient *client,
    SoundockAppClientRingStats *stats,
    uint32_t capacity
);

#ifdef __cplusplus
}
#endif

#endif
