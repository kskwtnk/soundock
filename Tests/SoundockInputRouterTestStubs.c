// Device-free endpoints for the Swift controller. Count capture attempts and
// resets only to detect retry loops; do not model client allocation lifecycles.
#include "../Sources/App/SoundockSystemTap.h"
#include <stdlib.h>
#include <stdatomic.h>

static uint32_t configure_count, reset_count;
static uint64_t generation = 1;
static size_t device_count = 1;
static uint32_t last_destinations, last_sources;
static uint64_t fail_create_key, failed_key;
static bool fail_tap;
static _Atomic(bool) fail_input_requests;

struct SoundockAppRingClient { uint64_t key; };

void SoundockTestResetRoutes(void)
{
    configure_count = 0;
    reset_count = 0;
    generation = 1;
    fail_tap = false;
    fail_input_requests = false;
    device_count = 1;
    fail_create_key = 0;
    failed_key = 0;
    last_destinations = 0;
    last_sources = 0;
}

uint32_t SoundockTestConfigureCount(void) { return configure_count; }
uint32_t SoundockTestResetCount(void) { return reset_count; }
void SoundockTestChangeGeneration(void) { ++generation; }
void SoundockTestFailInputRequests(bool fail) { fail_input_requests = fail; }
void SoundockTestFailTap(bool fail) { fail_tap = fail; }
void SoundockTestFailDeviceCreate(uint64_t key) { fail_create_key = key; }
void SoundockTestFailDevice(uint64_t key) { failed_key = key; }
uint32_t SoundockTestLastDestinations(void) { return last_destinations; }
uint32_t SoundockTestLastSources(void) { return last_sources; }

void SoundockTestSetDeviceCount(size_t count)
{
    device_count = count;
    ++generation;
}

SoundockAppRingClient *SoundockAppRingClientCreateForDevice(uint64_t key)
{
    if (!key || key == fail_create_key)
        return NULL;
    SoundockAppRingClient *client = calloc(1, sizeof(*client));
    if (client)
        client->key = key;
    return client;
}

SoundockAppRingClient *SoundockAppRingClientCreate(void)
{
    return SoundockAppRingClientCreateForDevice(1u);
}

uint64_t SoundockAppRingClientGetDeviceKey(const SoundockAppRingClient *client)
{
    return client ? client->key : 0u;
}

bool SoundockAppRingClientStart(SoundockAppRingClient *client)
{
    if (client && client->key == failed_key)
        failed_key = 0;
    return client != NULL;
}

void SoundockAppRingClientDestroy(SoundockAppRingClient *client)
{
    free(client);
}

SoundockAppRingClientState SoundockAppRingClientGetState(const SoundockAppRingClient *client)
{
    return client && client->key != failed_key
        ? kSoundockAppRingClientConnected : kSoundockAppRingClientFailed;
}

bool SoundockAppRingClientCopyConsumers(SoundockAppRingClient *client, SoundockConsumerSnapshot *out)
{
    *out = (SoundockConsumerSnapshot){.generation = generation, .revision = 1, .count = 1};
    if (client)
        out->clients[0] = (SoundockConsumer){100u, (int32_t)(client->key * 10u), 1u};
    return client != NULL;
}

bool SoundockAppRingClientCopyDeviceManifest(SoundockAppRingClient *client, uint64_t *devices,
    size_t capacity, size_t *count)
{
    if (!count)
        return false;
    *count = client ? device_count : 0;
    if (!client || !devices || capacity < device_count)
        return false;
    for (size_t i = 0; i < device_count; ++i)
        devices[i] = i + 1u;
    return true;
}

bool SoundockAppRingClientCopyTopology(SoundockAppRingClient *const *clients, size_t count,
    SoundockConsumerSnapshot *snapshots, uint64_t *out_generation)
{
    if (!clients || !snapshots || !out_generation || count != device_count)
        return false;
    for (size_t i = 0; i < count; ++i)
    {
        if (!clients[i] || clients[i]->key != i + 1u ||
            SoundockAppRingClientGetState(clients[i]) != kSoundockAppRingClientConnected)
            return false;
        SoundockAppRingClientCopyConsumers(clients[i], &snapshots[i]);
    }
    *out_generation = generation;
    return true;
}

bool SoundockAppRingClientRequestGenerationReset(SoundockAppRingClient *client)
{
    ++reset_count;
    ++generation;
    return client != NULL;
}

bool SoundockAppRingClientRequestAddDevice(SoundockAppRingClient *client)
{
    return client && client->key == 1u && !fail_input_requests;
}

bool SoundockAppRingClientRequestRemoveLastDevice(SoundockAppRingClient *client)
{
    return client && client->key == 1u && !fail_input_requests;
}

// The graph is an opaque handle here. CaptureRoutesTests exercises its writer.
static bool last_microphone;

bool SoundockTestLastMicrophone(void)
{
    return last_microphone;
}

SoundockInputCaptureGraph *SoundockInputCaptureGraphCreate(
    SoundockAppRingClient *const *clients, uint32_t destination_count, uint64_t requested_generation,
    const AudioObjectID *processes, uint32_t source_count, const bool *selection, bool microphone)
{
    if (!clients || !destination_count || requested_generation != generation ||
        (source_count && (!processes || !selection)))
        return NULL;
    last_destinations = destination_count;
    last_sources = source_count;
    last_microphone = microphone;
    return (SoundockInputCaptureGraph *)malloc(1u);
}

bool SoundockInputCaptureGraphStart(SoundockInputCaptureGraph *graph)
{
    ++configure_count;
    return graph && !fail_tap;
}

void SoundockInputCaptureGraphActivate(SoundockInputCaptureGraph *graph) { (void)graph; }
void SoundockInputCaptureGraphDestroy(SoundockInputCaptureGraph *graph) { free(graph); }

uint32_t SoundockInputCaptureGraphWriteMicrophone(void *context, const float *samples, uint32_t frames)
{
    (void)context;
    (void)samples;
    return frames;
}
