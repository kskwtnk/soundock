// Unit-test helper generation and peer lifecycle with real ring and XPC objects.
#include <assert.h>
#include <string.h>
#include <stdint.h>
#include <xpc/xpc.h>
#include "SoundockControlProtocol.h"
// Authentication is covered separately by the launchd integration test. These
// in-process peers have no remote UID; model an already authorized driver.
static uid_t TestDriverUID(xpc_connection_t peer) { (void)peer; return 0; }
#define xpc_connection_get_euid TestDriverUID
#define main SoundockControlServiceMain
#include "../SoundockControlService/main.c"
#undef xpc_connection_get_euid
#undef main

static xpc_connection_t TestPeer(void)
{
    xpc_connection_t peer = xpc_connection_create(NULL, dispatch_get_main_queue());
    xpc_connection_set_event_handler(peer, ^(xpc_object_t event) { (void)event; });
    xpc_connection_activate(peer);
    return peer;
}

int main(void)
{
    gState.app = TestPeer();
    gState.driver = TestPeer();
    gState.consumers=(SoundockConsumerSnapshot){.revision=1,.count=2,.clients={{100,500,1},{101,500,2}}};
    assert(SoundockCreateRing());
    xpc_object_t reset = xpc_dictionary_create(NULL, NULL, 0);
    xpc_dictionary_set_string(reset, SOUNDOCK_CONTROL_KEY_COMMAND, SOUNDOCK_CONTROL_COMMAND_RESET_GENERATION);
    const uint64_t old_generation = gState.generation;
    SoundockHandleMessage(gState.app, reset);
    assert(gState.generation > old_generation);

    float stale[2] = {0.5f, -0.5f};
    assert(SoundockRingWrite(SoundockRouteRing(gState.mixed_ring,0), SoundockRouteStride(), gState.generation, stale, 1).frames == 1);
    const uint64_t before_replacement = gState.generation;
    xpc_connection_t replaced_driver = gState.driver;
    xpc_retain(replaced_driver);
    xpc_connection_t replacement = TestPeer();
    SoundockRegisterPeer(replacement, SOUNDOCK_CONTROL_ROLE_DRIVER);
    xpc_release(replacement);
    assert(gState.mixed_ring==NULL);
    xpc_object_t roster=xpc_dictionary_create(NULL,NULL,0);
    SoundockConsumerSnapshot snapshot={.revision=2,.count=2,.clients={{100,500,3},{101,500,4}}};
    xpc_dictionary_set_string(roster,SOUNDOCK_CONTROL_KEY_COMMAND,SOUNDOCK_CONTROL_COMMAND_CONSUMERS);
    xpc_dictionary_set_uint64(roster,SOUNDOCK_CONTROL_KEY_VERSION,SOUNDOCK_CONTROL_PROTOCOL_VERSION);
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
    assert(SoundockCreateRing());
    uint64_t before_app=gState.generation;
    xpc_connection_t old_app=xpc_retain(gState.app);
    SoundockHandleMessage(old_app,(xpc_object_t)XPC_ERROR_CONNECTION_INVALID);
    assert(!gState.app&&!gState.mixed_ring);
    gState.app=TestPeer();assert(SoundockCreateRing());
    assert(gState.generation!=before_app);
    assert(SoundockRingFillFrames(SoundockRouteRing(gState.mixed_ring,0))==0);
    xpc_connection_cancel(old_app);xpc_release(old_app);
    assert(!SoundockRoleAllowed(gState.app,"invalid-role"));
    xpc_object_t bad=xpc_dictionary_create(NULL,NULL,0);
    xpc_dictionary_set_string(bad,SOUNDOCK_CONTROL_KEY_COMMAND,SOUNDOCK_CONTROL_COMMAND_CONSUMERS);
    xpc_dictionary_set_uint64(bad,SOUNDOCK_CONTROL_KEY_VERSION,3);
    SoundockConsumerSnapshot incoming={.revision=10,.count=1,.clients={{201,601,9}}};
    xpc_dictionary_set_data(bad,SOUNDOCK_CONTROL_KEY_CONSUMERS,&incoming,sizeof(incoming));
    SoundockHandleMessage(gState.app,bad);assert(gState.consumers.revision==9);
    xpc_dictionary_set_uint64(bad,SOUNDOCK_CONTROL_KEY_VERSION,2);
    SoundockHandleMessage(gState.driver,bad);assert(gState.consumers.revision==9);
    xpc_dictionary_set_uint64(bad,SOUNDOCK_CONTROL_KEY_VERSION,3);
    incoming.revision=8;xpc_dictionary_set_data(bad,SOUNDOCK_CONTROL_KEY_CONSUMERS,&incoming,sizeof(incoming));
    SoundockHandleMessage(gState.driver,bad);assert(gState.consumers.revision==9);
    xpc_release(bad);
    SoundockDestroyRing();
    gState.generation=0;assert(SoundockCreateRing()); // fresh helper session seed
    assert(gState.generation!=before_app);
    SoundockDestroyRing();
    SoundockReleaseConnection(&gState.driver);
    xpc_connection_cancel(departed_driver);
    xpc_release(departed_driver);
    xpc_connection_cancel(gState.app);
    SoundockReleaseConnection(&gState.app);
    xpc_release(reset);
    puts("Helper generation, stale peer and disconnect tests passed");
    return 0;
}
