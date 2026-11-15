// Device-free control/tap endpoints for the production Swift controller test.
#include "../Sources/App/SoundockSystemTap.h"
#include <stdlib.h>
#include <string.h>

static uint32_t configure_count, reset_count;
static uint64_t generation = 1, route_generation;
static size_t device_count = 1;
static uint32_t extra_created, extra_destroyed, extra_started;
static uint32_t last_destinations, last_sources;
static bool last_selection[256];
static uint64_t fail_create_key, failed_key;
static bool fail_tap;
struct SoundockAppRingClient { uint64_t key; };
void SoundockTestResetRoutes(void) { configure_count = reset_count = 0; generation = 1; route_generation = 0; fail_tap = false; device_count = 1; extra_created = extra_destroyed = extra_started = 0; fail_create_key = failed_key = 0; last_destinations = last_sources = 0; memset(last_selection, 0, sizeof(last_selection)); }
uint32_t SoundockTestConfigureCount(void) { return configure_count; }
uint32_t SoundockTestResetCount(void) { return reset_count; }
void SoundockTestChangeGeneration(void) { ++generation; }
void SoundockTestFailTap(bool fail) { fail_tap = fail; }
void SoundockTestSetDeviceCount(size_t count) { device_count = count; ++generation; }
uint32_t SoundockTestExtraCreated(void) { return extra_created; }
uint32_t SoundockTestExtraDestroyed(void) { return extra_destroyed; }
uint32_t SoundockTestExtraStarted(void) { return extra_started; }
void SoundockTestFailDeviceCreate(uint64_t key) { fail_create_key = key; }
void SoundockTestFailDevice(uint64_t key) { failed_key = key; }
uint32_t SoundockTestLastDestinations(void) { return last_destinations; }
uint32_t SoundockTestLastSources(void) { return last_sources; }
bool SoundockTestLastSelection(uint32_t index) {
    return index < sizeof(last_selection) / sizeof(last_selection[0]) && last_selection[index];
}
SoundockAppRingClient *SoundockAppRingClientCreateForDevice(uint64_t key) {
    if (!key || key == fail_create_key) return NULL;
    SoundockAppRingClient *client = calloc(1, sizeof(*client));
    if (client) { client->key = key; if (key != 1u) ++extra_created; }
    return client;
}
SoundockAppRingClient *SoundockAppRingClientCreate(void) { return SoundockAppRingClientCreateForDevice(1u); }
uint64_t SoundockAppRingClientGetDeviceKey(const SoundockAppRingClient *client) { return client ? client->key : 0u; }
bool SoundockAppRingClientStart(SoundockAppRingClient *client) {
    if (client && client->key != 1u) ++extra_started;
    if (client && client->key == failed_key) failed_key = 0;
    return client != NULL;
}
void SoundockAppRingClientDestroy(SoundockAppRingClient *client) {
    if (client && client->key != 1u) ++extra_destroyed;
    free(client);
}
SoundockAppRingClientState SoundockAppRingClientGetState(const SoundockAppRingClient *client) {
    return client && client->key != failed_key
        ? kSoundockAppRingClientConnected : kSoundockAppRingClientFailed;
}
bool SoundockAppRingClientCopyConsumers(SoundockAppRingClient *client, SoundockConsumerSnapshot *out) {
    memset(out, 0, sizeof(*out)); out->generation = generation; out->revision = 1; out->count = 1;
    if (client) out->clients[0] = (SoundockConsumer){100u, (int32_t)(client->key * 10u), 1u};
    return client != NULL;
}
bool SoundockAppRingClientCopyDeviceManifest(SoundockAppRingClient *client, uint64_t *devices,
                                             size_t capacity, size_t *count) {
    if (!count) return false;
    *count = client ? device_count : 0;
    if (!client || !devices || capacity < device_count) return false;
    for (size_t i = 0; i < device_count; ++i) devices[i] = i + 1u;
    return true;
}
bool SoundockAppRingClientCopyTopology(SoundockAppRingClient *const *clients, size_t count,
                                       SoundockConsumerSnapshot *snapshots, uint64_t *out_generation) {
    if (!clients || !snapshots || !out_generation || count != device_count) return false;
    for (size_t i = 0; i < count; ++i) {
        if (!clients[i] || clients[i]->key != i + 1u) return false;
        SoundockAppRingClientCopyConsumers(clients[i], &snapshots[i]);
    }
    *out_generation = generation;
    return true;
}
bool SoundockAppRingClientRequestGenerationReset(SoundockAppRingClient *client) {
    ++reset_count; ++generation; return client != NULL;
}
bool SoundockAppRingClientRequestAddDevice(SoundockAppRingClient *client) {
    return client && client->key == 1u;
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
struct SoundockTimedCaptureGraph { uint32_t frames; };
SoundockTimedCaptureGraph *SoundockTimedCaptureGraphCreate(
    SoundockAppRingClient *const *clients, uint32_t destination_count, uint64_t requested_generation,
    const AudioObjectID *processes, uint32_t source_count, const bool *selection,
    bool microphone, uint32_t block_frames, double ticks_per_frame) {
    (void)processes; (void)source_count; (void)selection; (void)microphone; (void)ticks_per_frame;
    if (!clients || !destination_count || requested_generation != generation) return NULL;
    if ((size_t)destination_count * source_count > sizeof(last_selection) / sizeof(last_selection[0]))
        return NULL;
    last_destinations = destination_count; last_sources = source_count;
    memset(last_selection, 0, sizeof(last_selection));
    if (source_count) memcpy(last_selection, selection, (size_t)destination_count * source_count * sizeof(bool));
    SoundockTimedCaptureGraph *graph = calloc(1, sizeof(*graph));
    if (graph) graph->frames = block_frames;
    return graph;
}
bool SoundockTimedCaptureGraphStartTaps(SoundockTimedCaptureGraph *graph) {
    ++configure_count; route_generation = generation; return graph && !fail_tap;
}
uint32_t SoundockTimedCaptureGraphRender(SoundockTimedCaptureGraph *graph, uint64_t host_time) {
    (void)host_time; return graph ? graph->frames : 0u;
}
uint32_t SoundockTimedCaptureGraphGetWarnings(const SoundockTimedCaptureGraph *graph) {
    (void)graph; return 0u;
}
void SoundockTimedCaptureGraphDestroy(SoundockTimedCaptureGraph *graph) { free(graph); }
uint32_t SoundockTimedCaptureGraphWriteMicrophone(void *context, const float *samples, uint32_t frames) {
    (void)context; (void)samples; return frames;
}
