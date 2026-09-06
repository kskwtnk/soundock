// Unit-test helper acknowledgement handling with real ring and XPC dictionary
// objects. Intercept only outgoing messages, so no launchd service is installed.
#include <assert.h>
#include <string.h>
#include <stdint.h>
#include <xpc/xpc.h>
#include "SoundockControlProtocol.h"
static uint64_t reported_generation = UINT64_MAX;
static unsigned status_messages;
static void TestSendMessage(xpc_connection_t peer, xpc_object_t message)
{
    (void)peer;
    const char *command = xpc_dictionary_get_string(message, SOUNDOCK_CONTROL_KEY_COMMAND);
    if(command && strcmp(command, SOUNDOCK_CONTROL_COMMAND_DRIVER_STATUS) == 0)
    {
        reported_generation = xpc_dictionary_get_uint64(message, SOUNDOCK_CONTROL_KEY_DRIVER_READY_GENERATION);
        ++status_messages;
    }
}
// Authentication is covered separately by the launchd integration test. These
// in-process peers have no remote UID; model an already authorized driver.
static uid_t TestDriverUID(xpc_connection_t peer) { (void)peer; return 0; }
#define xpc_connection_get_euid TestDriverUID
#define xpc_connection_send_message TestSendMessage
#define main SoundockControlServiceMain
#include "../SoundockControlService/main.c"
#undef xpc_connection_get_euid
#undef main
#undef xpc_connection_send_message
#include "../Shared/SoundockAppRingClient.c"

static xpc_connection_t TestPeer(void)
{
    xpc_connection_t peer = xpc_connection_create(NULL, dispatch_get_main_queue());
    xpc_connection_set_event_handler(peer, ^(xpc_object_t event) { (void)event; });
    xpc_connection_activate(peer);
    return peer;
}

static void TestAppStatus(void)
{
    SoundockAppRingClient *app = SoundockAppRingClientCreate();
    assert(app != NULL);
    assert(SoundockAppRingClientGetDriverReadyGeneration(app) == UINT64_MAX);
    xpc_object_t config = xpc_dictionary_create(NULL, NULL, 0);
    xpc_dictionary_set_string(config, SOUNDOCK_CONTROL_KEY_COMMAND, SOUNDOCK_CONTROL_COMMAND_CONFIGURE);
    xpc_dictionary_set_uint64(config, SOUNDOCK_CONTROL_KEY_VERSION, SOUNDOCK_CONTROL_PROTOCOL_VERSION);
    xpc_dictionary_set_uint64(config, SOUNDOCK_CONTROL_KEY_GENERATION, gState.generation);
    xpc_dictionary_set_uint64(config, SOUNDOCK_CONTROL_KEY_MAPPED_SIZE, gState.mapped_size);
    xpc_dictionary_set_value(config, SOUNDOCK_CONTROL_KEY_SYSTEM_RING, gState.system_ring_object);
    xpc_dictionary_set_value(config, SOUNDOCK_CONTROL_KEY_MIXED_RING, gState.mixed_ring_object);
    SoundockAppRingClientHandleEvent(app, config); // old helper: no status field
    assert(SoundockAppRingClientGetState(app) == kSoundockAppRingClientConnected);
    assert(SoundockAppRingClientGetDriverReadyGeneration(app) == UINT64_MAX);
    xpc_dictionary_set_uint64(config, SOUNDOCK_CONTROL_KEY_DRIVER_READY_GENERATION, 0);
    SoundockAppRingClientHandleEvent(app, config);
    assert(SoundockAppRingClientGetDriverReadyGeneration(app) == 0);
    xpc_object_t status = xpc_dictionary_create(NULL, NULL, 0);
    xpc_dictionary_set_string(status, SOUNDOCK_CONTROL_KEY_COMMAND, SOUNDOCK_CONTROL_COMMAND_DRIVER_STATUS);
    xpc_dictionary_set_uint64(status, SOUNDOCK_CONTROL_KEY_DRIVER_READY_GENERATION, gState.generation);
    SoundockAppRingClientHandleEvent(app, status);
    assert(SoundockAppRingClientGetDriverReadyGeneration(app) == gState.generation);
    xpc_dictionary_set_string(status, SOUNDOCK_CONTROL_KEY_COMMAND, SOUNDOCK_CONTROL_COMMAND_REVOKE);
    SoundockAppRingClientHandleEvent(app, status);
    assert(SoundockAppRingClientGetDriverReadyGeneration(app) == UINT64_MAX);
    xpc_release(config);
    xpc_release(status);
    SoundockAppRingClientDestroy(app);
}

int main(void)
{
    gState.app = TestPeer();
    gState.driver = TestPeer();
    assert(SoundockCreateRing());
    assert(gState.driver_ready_generation == 0);
    TestAppStatus();
    xpc_object_t ready = xpc_dictionary_create(NULL, NULL, 0);
    xpc_dictionary_set_string(ready, SOUNDOCK_CONTROL_KEY_COMMAND, SOUNDOCK_CONTROL_COMMAND_DRIVER_READY);
    xpc_dictionary_set_uint64(ready, SOUNDOCK_CONTROL_KEY_GENERATION, gState.generation);
    // An app cannot claim that the driver received the mapping.
    SoundockHandleMessage(gState.app, ready);
    assert(gState.driver_ready_generation == 0 && status_messages == 0);
    SoundockHandleMessage(gState.driver, ready);
    assert(gState.driver_ready_generation == gState.generation);
    assert(reported_generation == gState.generation && status_messages == 1);

    xpc_object_t reset = xpc_dictionary_create(NULL, NULL, 0);
    xpc_dictionary_set_string(reset, SOUNDOCK_CONTROL_KEY_COMMAND, SOUNDOCK_CONTROL_COMMAND_RESET_GENERATION);
    const uint64_t old_generation = gState.generation;
    SoundockHandleMessage(gState.app, reset);
    assert(gState.generation > old_generation && gState.driver_ready_generation == 0);
    SoundockHandleMessage(gState.driver, ready); // delayed acknowledgement of old ring
    assert(gState.driver_ready_generation == 0 && status_messages == 1);
    xpc_dictionary_set_uint64(ready, SOUNDOCK_CONTROL_KEY_GENERATION, gState.generation);
    SoundockHandleMessage(gState.driver, ready);
    assert(reported_generation == gState.generation && status_messages == 2);

    float stale[2] = {0.5f, -0.5f};
    assert(SoundockRingWrite(gState.mixed_ring, gState.mapped_size, gState.generation, stale, 1).frames == 1);
    const uint64_t before_replacement = gState.generation;
    xpc_connection_t replaced_driver = gState.driver;
    xpc_retain(replaced_driver);
    xpc_connection_t replacement = TestPeer();
    SoundockRegisterPeer(replacement, SOUNDOCK_CONTROL_ROLE_DRIVER);
    xpc_release(replacement);
    assert(gState.generation > before_replacement && gState.driver_ready_generation == 0);
    assert(SoundockRingFillFrames(gState.mixed_ring) == 0);
    SoundockHandleMessage(replaced_driver, (xpc_object_t)XPC_ERROR_CONNECTION_INVALID);
    assert(gState.driver != NULL && gState.mixed_ring != NULL);
    SoundockHandleMessage(replaced_driver, ready);
    assert(gState.driver_ready_generation == 0);
    xpc_release(replaced_driver);
    status_messages = 0;
    xpc_dictionary_set_uint64(ready, SOUNDOCK_CONTROL_KEY_GENERATION, gState.generation);
    SoundockHandleMessage(gState.driver, ready);
    assert(reported_generation == gState.generation && status_messages == 1);

    xpc_connection_t departed_driver = gState.driver;
    xpc_retain(departed_driver);
    SoundockHandleMessage(departed_driver, (xpc_object_t)XPC_ERROR_CONNECTION_INVALID);
    assert(gState.driver == NULL && gState.driver_ready_generation == 0);
    assert(reported_generation == 0 && status_messages == 2);
    SoundockHandleMessage(departed_driver, ready); // stale peer cannot mark a new driver ready
    assert(gState.driver_ready_generation == 0 && status_messages == 2);
    assert(gState.mixed_ring == NULL);
    SoundockDestroyRing();
    xpc_connection_cancel(departed_driver);
    xpc_release(departed_driver);
    xpc_connection_cancel(gState.app);
    SoundockReleaseConnection(&gState.app);
    xpc_release(ready);
    xpc_release(reset);
    puts("Helper driver acknowledgement, stale generation and disconnect tests passed");
    return 0;
}
