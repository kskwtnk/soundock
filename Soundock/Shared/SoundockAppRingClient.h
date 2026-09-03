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
void SoundockAppRingClientStop(SoundockAppRingClient *client);
void SoundockAppRingClientDestroy(SoundockAppRingClient *client);

// C-compatible AUHAL source callback. The destination tail is left untouched
// on underrun; AudioOutputRouter clears its scratch buffer before calling.
uint32_t SoundockAppRingClientReadFrames(
    void *context,
    float *destination,
    uint32_t frame_count
);

// Reads the App-local fan-out ring used by the mixer. The physical-output
// callback remains the sole consumer of the Driver→App shared SPSC ring.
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
SoundockAppRingStats SoundockAppRingClientGetStats(SoundockAppRingClient *client);
SoundockAppRingStats SoundockAppRingClientGetMixedStats(SoundockAppRingClient *client);
SoundockAppRingStats SoundockAppRingClientGetSystemFanoutStats(SoundockAppRingClient *client);

#ifdef __cplusplus
}
#endif

#endif
