#ifndef SOUNDOCK_TAP_RING_H
#define SOUNDOCK_TAP_RING_H

#include "SoundockAppRingClient.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct SoundockTapRing SoundockTapRing;

// Lifecycle methods are non-realtime and require the producer and consumer to
// be stopped. ReadFrames and WriteFrames are the only realtime entry points.
SoundockTapRing *SoundockTapRingCreate(uint32_t capacity_frames);
void SoundockTapRingDestroy(SoundockTapRing *ring);
bool SoundockTapRingReset(SoundockTapRing *ring);

uint32_t SoundockTapRingWriteFrames(void *context, const float *source, uint32_t frame_count);
uint32_t SoundockTapRingReadFrames(void *context, float *destination, uint32_t frame_count);
SoundockAppRingStats SoundockTapRingGetStats(const SoundockTapRing *ring);

#ifdef __cplusplus
}
#endif

#endif
