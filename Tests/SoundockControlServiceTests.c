// Exercise session-wide generations, malformed rosters and stale disconnects.
#include <assert.h>
#include <dispatch/dispatch.h>
#include <sys/mman.h>
#include <xpc/xpc.h>
#define main SoundockControlServiceMain
#include "../Sources/ControlService/main.c"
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
    const uint64_t keys[] = {1u, 2u};
    const uint64_t invalid[] = {2u, 1u};
    assert(SoundockSetTopology(keys, sizeof(keys)));
    assert(!SoundockSetTopology(invalid, sizeof(invalid)) && gDeviceCount == 2u);
    gApp = TestPeer();
    gDriver = TestPeer();
    for (unsigned i = 0u; i < 2u; ++i)
    {
        gDevices[i].registered = true;
        gDevices[i].roster_received = true;
        gDevices[i].consumers = (SoundockConsumerSnapshot){
            .revision = 1u, .count = 1u, .clients = {{100u + i, 500 + (int)i, 1u}}};
    }
    SoundockRebuildAll();
    assert(gDevices[0].bank && gDevices[1].bank);
    const uint64_t initial = gGeneration;
    void *old[2] = {NULL, NULL};
    size_t sizes[2];
    for (unsigned i = 0u; i < 2u; ++i)
        assert((sizes[i] = xpc_shmem_map(gDevices[i].memory, &old[i])) > 0u);

    SoundockConsumerSnapshot roster = {
        .revision = 2u, .count = 1u, .clients = {{200u, -1, 1u}}};
    xpc_object_t message = xpc_dictionary_create(NULL, NULL, 0u);
    xpc_dictionary_set_string(message, SOUNDOCK_CONTROL_KEY_COMMAND,
                              SOUNDOCK_CONTROL_COMMAND_CONSUMERS);
    xpc_dictionary_set_uint64(message, SOUNDOCK_CONTROL_KEY_VERSION,
                              SOUNDOCK_CONTROL_PROTOCOL_VERSION);
    xpc_dictionary_set_uint64(message, SOUNDOCK_CONTROL_KEY_DEVICE, 2u);
    xpc_dictionary_set_data(message, SOUNDOCK_CONTROL_KEY_CONSUMERS, &roster, sizeof(roster));
    SoundockHandleMessage(gDriver, message);
    assert(gGeneration == initial && atomic_load(&((SoundockRouteBank *)old[0])->valid));
    roster.clients[0].pid = 600;
    xpc_dictionary_set_data(message, SOUNDOCK_CONTROL_KEY_CONSUMERS, &roster, sizeof(roster));
    SoundockHandleMessage(gDriver, message);
    assert(gGeneration > initial);
    for (unsigned i = 0u; i < 2u; ++i)
    {
        assert(!atomic_load(&((SoundockRouteBank *)old[i])->valid));
        assert(munmap(old[i], sizes[i]) == 0);
    }
    xpc_release(message);

    xpc_connection_t stale = TestPeer();
    const uint64_t current = gGeneration;
    SoundockHandleMessage(stale, (xpc_object_t)XPC_ERROR_CONNECTION_INVALID);
    assert(gGeneration == current && gDevices[0].bank);
    xpc_connection_cancel(stale);
    xpc_release(stale);

    xpc_connection_t rejected = xpc_retain(gDriver);
    message = xpc_dictionary_create(NULL, NULL, 0u);
    xpc_dictionary_set_string(message, SOUNDOCK_CONTROL_KEY_COMMAND,
                              SOUNDOCK_CONTROL_COMMAND_TOPOLOGY);
    xpc_dictionary_set_uint64(message, SOUNDOCK_CONTROL_KEY_VERSION,
                              SOUNDOCK_CONTROL_PROTOCOL_VERSION);
    xpc_dictionary_set_uint64(message, SOUNDOCK_CONTROL_KEY_DEVICE, 1u);
    xpc_dictionary_set_data(message, SOUNDOCK_CONTROL_KEY_DEVICES, invalid, sizeof(invalid));
    SoundockHandleMessage(rejected, message);
    assert(gDriverRejected && !gDevices[0].bank && !gDevices[1].bank);
    SoundockRebuildAll();
    assert(!gDevices[0].bank && !gDevices[1].bank);
    xpc_release(message);
    SoundockHandleMessage(rejected, (xpc_object_t)XPC_ERROR_CONNECTION_INVALID);
    assert(!gDriver && !gDriverRejected);
    xpc_release(rejected);
    SoundockRevokeAll();
    xpc_connection_cancel(gApp);
    SoundockReleaseConnection(&gApp);
    puts("Session topology, roster validation and revocation passed");
    return 0;
}
