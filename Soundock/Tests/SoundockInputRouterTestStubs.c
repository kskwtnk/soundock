// Device-free control/tap endpoints for the production Swift controller test.
#include "../SoundockApp/SoundockSystemTap.h"
#include <stdlib.h>
#include <string.h>

static uint32_t configure_count, reset_count;
static uint64_t generation = 1, route_generation;
static bool fail_tap;
void SoundockTestResetRoutes(void) { configure_count = reset_count = 0; generation = 1; route_generation = 0; fail_tap = false; }
uint32_t SoundockTestConfigureCount(void) { return configure_count; }
uint32_t SoundockTestResetCount(void) { return reset_count; }
void SoundockTestChangeGeneration(void) { ++generation; }
void SoundockTestFailTap(bool fail) { fail_tap = fail; }
SoundockAppRingClient *SoundockAppRingClientCreate(void) { return calloc(1, 1); }
bool SoundockAppRingClientStart(SoundockAppRingClient *client) { return client != NULL; }
void SoundockAppRingClientDestroy(SoundockAppRingClient *client) { free(client); }
SoundockAppRingClientState SoundockAppRingClientGetState(const SoundockAppRingClient *client) {
    return client ? kSoundockAppRingClientConnected : kSoundockAppRingClientFailed;
}
bool SoundockAppRingClientCopyConsumers(SoundockAppRingClient *client, SoundockConsumerSnapshot *out) {
    memset(out, 0, sizeof(*out)); out->generation = generation; out->revision = 1; out->count = 1;
    return client != NULL;
}
bool SoundockAppRingClientRequestGenerationReset(SoundockAppRingClient *client) {
    ++reset_count; ++generation; return client != NULL;
}
SoundockCaptureRoutes *SoundockCaptureRoutesCreate(SoundockAppRingClient *client) {
    (void)client; return calloc(1, 1);
}
void SoundockCaptureRoutesStop(SoundockCaptureRoutes *routes) { (void)routes; route_generation = 0; }
void SoundockCaptureRoutesDestroy(SoundockCaptureRoutes *routes) { free(routes); }
bool SoundockCaptureRoutesConfigure(SoundockCaptureRoutes *routes, bool microphone, bool capture_all) {
    (void)routes; (void)microphone; (void)capture_all;
    ++configure_count; route_generation = generation; return !fail_tap;
}
bool SoundockCaptureRoutesChanged(SoundockCaptureRoutes *routes) {
    (void)routes; return route_generation != generation || fail_tap;
}
uint32_t SoundockCaptureRoutesGetFailureFlags(const SoundockCaptureRoutes *routes) {
    (void)routes; return fail_tap ? SOUNDOCK_CAPTURE_ROUTES_FAILURE_TAP : 0;
}
OSStatus SoundockCaptureRoutesGetLastError(const SoundockCaptureRoutes *routes) {
    (void)routes; return fail_tap ? kAudioHardwareNotReadyError : noErr;
}
uint32_t SoundockCaptureRoutesWriteMicrophone(void *context, const float *samples, uint32_t frames) {
    (void)context; (void)samples; return frames;
}
