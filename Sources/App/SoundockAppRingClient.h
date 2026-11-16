#ifndef SOUNDOCK_APP_RING_CLIENT_H
#define SOUNDOCK_APP_RING_CLIENT_H

#include <stdbool.h>
#include <stddef.h>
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
// Non-RT. Copies one roster per distinct control-plane device only if all
// banks are live and belong to the same global topology generation. Outputs
// are cleared on failure. Bank validity and generation are still checked by
// realtime writes after this snapshot is returned.
bool SoundockAppRingClientCopyTopology(
    SoundockAppRingClient *const *, size_t, SoundockConsumerSnapshot *, uint64_t *);
// RT-safe, one-shot validation only. A later write still checks the bank.
bool SoundockAppRingClientHasGeneration(SoundockAppRingClient *, uint64_t);
uint32_t SoundockAppRingClientWriteCommon(SoundockAppRingClient *, uint64_t, const float *, uint32_t);

SoundockAppRingClient *SoundockAppRingClientCreate(void);
// Control-plane device key, not a HAL object ID or a persistent device UID.
// Each input has its own client, mapping, and producer.
SoundockAppRingClient *SoundockAppRingClientCreateForDevice(uint64_t device);
uint64_t SoundockAppRingClientGetDeviceKey(const SoundockAppRingClient *client);
bool SoundockAppRingClientStart(SoundockAppRingClient *client);
// Non-realtime request to revoke the route bank and publish fresh rings. This
// is used before a source/tap reconfiguration so stale mixed audio cannot be
// read by the virtual-input driver after the route changes.
bool SoundockAppRingClientRequestGenerationReset(SoundockAppRingClient *client);
// Non-RT. Returns whether the request was sent, not whether creation succeeded.
bool SoundockAppRingClientRequestAddDevice(SoundockAppRingClient *client);
bool SoundockAppRingClientRequestRemoveLastDevice(SoundockAppRingClient *client);
void SoundockAppRingClientStop(SoundockAppRingClient *client);
void SoundockAppRingClientDestroy(SoundockAppRingClient *client);

SoundockAppRingClientState SoundockAppRingClientGetState(
    const SoundockAppRingClient *client
);
// Non-RT. The authoritative list is announced before the per-device banks
// are ready. Sets *count to the required capacity and copies only when it fits.
bool SoundockAppRingClientCopyDeviceManifest(
    SoundockAppRingClient *, uint64_t *devices, size_t capacity, size_t *count);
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
