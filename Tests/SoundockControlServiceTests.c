// Unit-test helper generation and peer lifecycle with real ring and XPC objects.
#include <assert.h>
#include <string.h>
#include <stdint.h>
#include <xpc/xpc.h>
#include "SoundockControlProtocol.h"
// Authentication is covered separately by the launchd integration test. These
// in-process peers have no remote UID; model an already authorized driver.
static uid_t TestDriverUID(xpc_connection_t peer) { (void)peer; return 0; }
static xpc_connection_t different_process_peer;
static pid_t TestPeerPID(xpc_connection_t peer)
{
    return getpid() + (peer == different_process_peer ? 1 : 0);
}
#define xpc_connection_get_euid TestDriverUID
#define xpc_connection_get_pid TestPeerPID
#define main SoundockControlServiceMain
#include "../Sources/ControlService/main.c"
#undef xpc_connection_get_euid
#undef xpc_connection_get_pid
#undef main

static xpc_connection_t TestPeer(void)
{
    xpc_connection_t peer = xpc_connection_create(NULL, dispatch_get_main_queue());
    xpc_connection_set_event_handler(peer, ^(xpc_object_t event) { (void)event; });
    xpc_connection_activate(peer);
    return peer;
}

static void TestSetManifest(const uint64_t *devices, size_t count)
{
    free(gDeviceManifest);
    gDeviceManifest = malloc(count * sizeof(*devices));
    assert(gDeviceManifest != NULL);
    memcpy(gDeviceManifest, devices, count * sizeof(*devices));
    gDeviceManifestCount = count;
    gManifestConflict = false;
}

static void TestMultipleDevices(void)
{
    TestSetManifest((uint64_t[]){1u, 2u}, 2u);
    SoundockControlState *other = SoundockGetDevice(2u);
    assert(other != NULL && other != &gState);
    other->app = TestPeer();
    other->driver = TestPeer();
    other->consumers = (SoundockConsumerSnapshot){
        .revision = 1u, .count = 1u, .clients = {{200u, 700, 1u}}};
    SoundockRevokeAll();
    SoundockRebuildAll();
    assert(!gState.mixed_ring && !other->mixed_ring);
    other->roster_received = true;
    SoundockRebuildAll();
    assert(gState.mixed_ring && other->mixed_ring);
    assert(gState.generation == other->generation);
    assert(gState.mixed_ring != other->mixed_ring);
    assert(SoundockFindPeer(other->app) == other);
    assert(SoundockFindPeer(other->driver) == other);
    different_process_peer = TestPeer();
    assert(!SoundockPeerGroupAllowed(different_process_peer, SOUNDOCK_CONTROL_ROLE_APP, 3u));
    assert(!SoundockPeerGroupAllowed(different_process_peer, SOUNDOCK_CONTROL_ROLE_DRIVER, 3u));
    xpc_connection_cancel(different_process_peer);
    xpc_release(different_process_peer);
    different_process_peer = NULL;
    xpc_connection_t conflicting = TestPeer();
    const uint64_t wrong_manifest[] = {1u, 3u};
    SoundockRegisterPeer(conflicting, SOUNDOCK_CONTROL_ROLE_DRIVER, 3u,
                         wrong_manifest, sizeof(wrong_manifest));
    assert(gManifestConflict && !gState.mixed_ring && !other->mixed_ring);
    SoundockClearManifestIfNoDrivers();
    assert(gManifestConflict); // live drivers must all disconnect before recovery
    xpc_release(conflicting);
    gManifestConflict = false; // restore the fixture for the remaining checks
    SoundockRebuildAll();
    assert(gState.mixed_ring && other->mixed_ring);

    // Keep separate mappings to verify revocation after the service unmaps its
    // own view. A change on device 2 must invalidate device 1 as well.
    void *old_first = NULL, *old_other = NULL;
    const size_t first_size = xpc_shmem_map(gState.mixed_ring_object, &old_first);
    const size_t other_size = xpc_shmem_map(other->mixed_ring_object, &old_other);
    assert(first_size && other_size && old_first && old_other);
    const uint64_t first_generation = gState.generation;
    const uint64_t other_generation = other->generation;
    SoundockConsumerSnapshot next = {
        .revision = 2u, .count = 1u, .clients = {{201u, 701, 2u}}};
    xpc_object_t roster = xpc_dictionary_create(NULL, NULL, 0);
    xpc_dictionary_set_string(roster, SOUNDOCK_CONTROL_KEY_COMMAND,
                              SOUNDOCK_CONTROL_COMMAND_CONSUMERS);
    xpc_dictionary_set_uint64(roster, SOUNDOCK_CONTROL_KEY_VERSION,
                              SOUNDOCK_CONTROL_PROTOCOL_VERSION);
    xpc_dictionary_set_uint64(roster, SOUNDOCK_CONTROL_KEY_DEVICE, 2u);
    xpc_dictionary_set_data(roster, SOUNDOCK_CONTROL_KEY_CONSUMERS, &next, sizeof(next));
    SoundockHandleMessage(other->driver, roster);
    xpc_release(roster);
    assert(!atomic_load(&((SoundockRouteBank *)old_first)->valid));
    assert(!atomic_load(&((SoundockRouteBank *)old_other)->valid));
    assert(gState.generation > first_generation && other->generation > other_generation);
    assert(gState.generation == other->generation);
    assert(gState.consumers.clients[0].client_id == 200u);
    assert(other->consumers.clients[0].client_id == 201u);
    assert(munmap(old_first, first_size) == 0);
    assert(munmap(old_other, other_size) == 0);

    const float sample[2] = {0.25f, -0.25f};
    assert(SoundockRingWrite(SoundockRouteRing(gState.mixed_ring, 0u),
                             SoundockRouteStride(), gState.generation, sample, 1u).frames == 1u);
    assert(SoundockRingFillFrames(SoundockRouteRing(other->mixed_ring, 0u)) == 0u);

    xpc_connection_t app = xpc_retain(other->app);
    xpc_connection_t driver = xpc_retain(other->driver);
    SoundockHandleMessage(app, (xpc_object_t)XPC_ERROR_CONNECTION_INVALID);
    assert(!other->app && !other->mixed_ring);
    assert(!gState.mixed_ring);
    SoundockHandleMessage(driver, (xpc_object_t)XPC_ERROR_CONNECTION_INVALID);
    assert(SoundockFindDevice(2u) == NULL);
    assert(!gState.mixed_ring); // device 2 remains in the active manifest
    // Simulate the driver host restarting with a reduced manifest.
    TestSetManifest((uint64_t[]){1u}, 1u);
    SoundockRebuildAll();
    assert(gState.mixed_ring);
    xpc_connection_cancel(app);
    xpc_connection_cancel(driver);
    xpc_release(app);
    xpc_release(driver);
}

int main(void)
{
    TestSetManifest((uint64_t[]){1u}, 1u);
    gState.app = TestPeer();
    gState.driver = TestPeer();
    gState.consumers=(SoundockConsumerSnapshot){.revision=1,.count=2,.clients={{100,500,1},{101,500,2}}};
    gState.roster_received=true;
    assert(SoundockCreateRing(&gState, SoundockNextGeneration()));
    xpc_object_t reset = xpc_dictionary_create(NULL, NULL, 0);
    xpc_dictionary_set_string(reset, SOUNDOCK_CONTROL_KEY_COMMAND, SOUNDOCK_CONTROL_COMMAND_RESET_GENERATION);
    xpc_dictionary_set_uint64(reset, SOUNDOCK_CONTROL_KEY_DEVICE, 1u);
    const uint64_t old_generation = gState.generation;
    SoundockHandleMessage(gState.app, reset);
    assert(gState.generation > old_generation);

    float stale[2] = {0.5f, -0.5f};
    assert(SoundockRingWrite(SoundockRouteRing(gState.mixed_ring,0), SoundockRouteStride(), gState.generation, stale, 1).frames == 1);
    const uint64_t before_replacement = gState.generation;
    xpc_connection_t replaced_driver = gState.driver;
    xpc_retain(replaced_driver);
    xpc_connection_t replacement = TestPeer();
    const uint64_t manifest[] = {SOUNDOCK_CONTROL_DEFAULT_DEVICE};
    SoundockRegisterPeer(replacement, SOUNDOCK_CONTROL_ROLE_DRIVER,
                         SOUNDOCK_CONTROL_DEFAULT_DEVICE, manifest, sizeof(manifest));
    xpc_release(replacement);
    assert(gState.mixed_ring==NULL);
    xpc_object_t roster=xpc_dictionary_create(NULL,NULL,0);
    SoundockConsumerSnapshot snapshot={.revision=2,.count=2,.clients={{100,500,3},{101,500,4}}};
    xpc_dictionary_set_string(roster,SOUNDOCK_CONTROL_KEY_COMMAND,SOUNDOCK_CONTROL_COMMAND_CONSUMERS);
    xpc_dictionary_set_uint64(roster,SOUNDOCK_CONTROL_KEY_VERSION,SOUNDOCK_CONTROL_PROTOCOL_VERSION);
    xpc_dictionary_set_uint64(roster,SOUNDOCK_CONTROL_KEY_DEVICE,1u);
    xpc_dictionary_set_data(roster,SOUNDOCK_CONTROL_KEY_CONSUMERS,&snapshot,sizeof(snapshot));
    SoundockHandleMessage(gState.driver,roster);
    xpc_release(roster);
    assert(gState.generation > before_replacement);
    assert(SoundockRingFillFrames(SoundockRouteRing(gState.mixed_ring,0)) == 0);
    SoundockHandleMessage(replaced_driver, (xpc_object_t)XPC_ERROR_CONNECTION_INVALID);
    assert(gState.driver != NULL && gState.mixed_ring != NULL);
    xpc_release(replaced_driver);

    xpc_connection_t departed_driver = gState.driver;
    xpc_retain(departed_driver);
    SoundockHandleMessage(departed_driver, (xpc_object_t)XPC_ERROR_CONNECTION_INVALID);
    assert(gState.driver == NULL);
    assert(gState.mixed_ring == NULL);
    // App reconnect retains the driver's current identity roster but never PCM.
    gState.driver=xpc_retain(departed_driver);
    gState.consumers=(SoundockConsumerSnapshot){.revision=9,.count=1,.clients={{200,600,8}}};
    gState.roster_received=true;
    TestSetManifest((uint64_t[]){1u}, 1u);
    assert(SoundockCreateRing(&gState, SoundockNextGeneration()));
    uint64_t before_app=gState.generation;
    xpc_connection_t old_app=xpc_retain(gState.app);
    SoundockHandleMessage(old_app,(xpc_object_t)XPC_ERROR_CONNECTION_INVALID);
    assert(!gState.app&&!gState.mixed_ring);
    gState.app=TestPeer();assert(SoundockCreateRing(&gState, SoundockNextGeneration()));
    assert(gState.generation!=before_app);
    assert(SoundockRingFillFrames(SoundockRouteRing(gState.mixed_ring,0))==0);
    xpc_connection_cancel(old_app);xpc_release(old_app);
    assert(!SoundockRoleAllowed(gState.app,"invalid-role"));
    xpc_object_t bad=xpc_dictionary_create(NULL,NULL,0);
    xpc_dictionary_set_string(bad,SOUNDOCK_CONTROL_KEY_COMMAND,SOUNDOCK_CONTROL_COMMAND_CONSUMERS);
    xpc_dictionary_set_uint64(bad,SOUNDOCK_CONTROL_KEY_VERSION,SOUNDOCK_CONTROL_PROTOCOL_VERSION);
    xpc_dictionary_set_uint64(bad,SOUNDOCK_CONTROL_KEY_DEVICE,1u);
    SoundockConsumerSnapshot incoming={.revision=10,.count=1,.clients={{201,601,9}}};
    xpc_dictionary_set_data(bad,SOUNDOCK_CONTROL_KEY_CONSUMERS,&incoming,sizeof(incoming));
    SoundockHandleMessage(gState.app,bad);assert(gState.consumers.revision==9);
    xpc_dictionary_set_uint64(bad,SOUNDOCK_CONTROL_KEY_VERSION,2);
    SoundockHandleMessage(gState.driver,bad);assert(gState.consumers.revision==9);
    xpc_dictionary_set_uint64(bad,SOUNDOCK_CONTROL_KEY_VERSION,SOUNDOCK_CONTROL_PROTOCOL_VERSION);
    incoming.revision=8;xpc_dictionary_set_data(bad,SOUNDOCK_CONTROL_KEY_CONSUMERS,&incoming,sizeof(incoming));
    SoundockHandleMessage(gState.driver,bad);assert(gState.consumers.revision==9);
    xpc_release(bad);
    TestMultipleDevices();
    SoundockDestroyRing(&gState);
    gState.generation=0;gTopologyGeneration=0;
    assert(SoundockCreateRing(&gState, SoundockNextGeneration())); // fresh helper session seed
    assert(gState.generation!=before_app);
    SoundockDestroyRing(&gState);
    SoundockReleaseConnection(&gState.driver);
    SoundockClearManifestIfNoDrivers();
    xpc_connection_cancel(departed_driver);
    xpc_release(departed_driver);
    xpc_connection_cancel(gState.app);
    SoundockReleaseConnection(&gState.app);
    xpc_release(reset);
    puts("Helper generation, stale peer and disconnect tests passed");
    return 0;
}
