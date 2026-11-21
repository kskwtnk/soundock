#ifndef SOUNDOCK_SYSTEM_TAP_H
#define SOUNDOCK_SYSTEM_TAP_H

#include "../AudioCore/SoundockTapRing.h"
#include "SoundockAppRingClient.h"
#include "../AudioCore/SoundockMixer.h"

#include <CoreAudio/CoreAudio.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SOUNDOCK_CAPTURE_ROUTES_FAILURE_PROCESS (1u << 0)
#define SOUNDOCK_CAPTURE_ROUTES_FAILURE_TAP (1u << 1)
#define SOUNDOCK_CAPTURE_ROUTES_FAILURE_ALLOCATION (1u << 2)

// One inclusive tap per active input. Selection is row-major by input and
// process; microphone writes are fanned out by the single conversion worker.
typedef struct SoundockInputCaptureGraph SoundockInputCaptureGraph;
SoundockInputCaptureGraph *SoundockInputCaptureGraphCreate(
    SoundockAppRingClient *const *, uint32_t, uint64_t,
    const AudioObjectID *, uint32_t, const bool *, bool);
bool SoundockInputCaptureGraphStart(SoundockInputCaptureGraph *);
void SoundockInputCaptureGraphActivate(SoundockInputCaptureGraph *);
uint32_t SoundockInputCaptureGraphWriteMicrophone(void *, const float *, uint32_t);
void SoundockInputCaptureGraphDestroy(SoundockInputCaptureGraph *);

#ifdef __cplusplus
}
#endif

#endif
