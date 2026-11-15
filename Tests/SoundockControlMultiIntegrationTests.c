// Authenticated app connections to two helper device keys. This tests the real
// XPC service and shared mappings without loading any HAL driver.
#include "SoundockControlProtocol.h"
#include "SoundockRoutes.h"

#include <assert.h>
#include <dispatch/dispatch.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <xpc/xpc.h>

typedef struct TestPeer {
    uint64_t device;
    uint64_t generation;
    unsigned configurations;
    unsigned revoked_mappings;
    void *mapping;
    size_t size;
    xpc_connection_t connection;
    dispatch_queue_t queue;
    dispatch_semaphore_t changed;
    dispatch_group_t cancelled;
} TestPeer;

static void TestStart(TestPeer *peer, uint64_t device)
{
    peer->device = device;
    peer->queue = dispatch_queue_create("soundock.integration.multi", DISPATCH_QUEUE_SERIAL);
    peer->changed = dispatch_semaphore_create(0);
    peer->cancelled = dispatch_group_create();
    dispatch_group_enter(peer->cancelled);
    peer->connection = xpc_connection_create_mach_service(
        SOUNDOCK_CONTROL_SERVICE_NAME, peer->queue, 0);
    assert(peer->connection);
    xpc_connection_set_event_handler(peer->connection, ^(xpc_object_t event) {
        if (event == XPC_ERROR_CONNECTION_INVALID)
        {
            dispatch_group_leave(peer->cancelled);
            return;
        }
        if (xpc_get_type(event) != XPC_TYPE_DICTIONARY)
            return;
        assert(xpc_dictionary_get_string(event, SOUNDOCK_CONTROL_KEY_ERROR) == NULL);
        const char *command = xpc_dictionary_get_string(event, SOUNDOCK_CONTROL_KEY_COMMAND);
        if (!command || strcmp(command, SOUNDOCK_CONTROL_COMMAND_CONFIGURE))
            return;
        const uint64_t generation =
            xpc_dictionary_get_uint64(event, SOUNDOCK_CONTROL_KEY_GENERATION);
        assert(xpc_dictionary_get_uint64(event, SOUNDOCK_CONTROL_KEY_VERSION) ==
               SOUNDOCK_CONTROL_PROTOCOL_VERSION);
        assert(xpc_dictionary_get_uint64(event, SOUNDOCK_CONTROL_KEY_DEVICE) == peer->device);
        xpc_object_t object = xpc_dictionary_get_value(event, SOUNDOCK_CONTROL_KEY_ROUTES);
        assert(object && xpc_get_type(object) == XPC_TYPE_SHMEM);
        void *mapping = NULL;
        const size_t size = xpc_shmem_map(object, &mapping);
        assert(size == xpc_dictionary_get_uint64(event, SOUNDOCK_CONTROL_KEY_MAPPED_SIZE));
        assert(SoundockRouteBankValidate(mapping, size, generation));
        if (peer->mapping)
        {
            assert(!atomic_load(&((SoundockRouteBank *)peer->mapping)->valid));
            ++peer->revoked_mappings;
            assert(munmap(peer->mapping, peer->size) == 0);
        }
        peer->mapping = mapping;
        peer->size = size;
        peer->generation = generation;
        ++peer->configurations;
        dispatch_semaphore_signal(peer->changed);
    });
    xpc_connection_activate(peer->connection);
    xpc_object_t hello = xpc_dictionary_create(NULL, NULL, 0);
    xpc_dictionary_set_string(hello, SOUNDOCK_CONTROL_KEY_COMMAND, SOUNDOCK_CONTROL_COMMAND_HELLO);
    xpc_dictionary_set_string(hello, SOUNDOCK_CONTROL_KEY_ROLE, SOUNDOCK_CONTROL_ROLE_APP);
    xpc_dictionary_set_uint64(hello, SOUNDOCK_CONTROL_KEY_VERSION, SOUNDOCK_CONTROL_PROTOCOL_VERSION);
    xpc_dictionary_set_uint64(hello, SOUNDOCK_CONTROL_KEY_DEVICE, device);
    xpc_connection_send_message(peer->connection, hello);
    xpc_release(hello);
}

static void TestWait(TestPeer *peer, unsigned expected)
{
    for (;;)
    {
        __block unsigned count;
        dispatch_sync(peer->queue, ^{ count = peer->configurations; });
        if (count >= expected)
            return;
        if (dispatch_semaphore_wait(peer->changed, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC)))
        {
            fprintf(stderr, "device %llu: expected %u configurations, got %u\n",
                    (unsigned long long)peer->device, expected, count);
            exit(EXIT_FAILURE);
        }
    }
}

static void TestStop(TestPeer *peer)
{
    xpc_connection_cancel(peer->connection);
    assert(dispatch_group_wait(peer->cancelled,
                               dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC)) == 0);
    dispatch_sync(peer->queue, ^{
        if (peer->mapping)
            assert(munmap(peer->mapping, peer->size) == 0);
        peer->mapping = NULL;
    });
    xpc_release(peer->connection);
    dispatch_release(peer->changed);
    dispatch_release(peer->cancelled);
    dispatch_release(peer->queue);
}

int main(void)
{
    TestPeer first = {0}, second = {0};
    TestStart(&first, 1u);
    TestWait(&first, 1u);
    TestStart(&second, 2u);
    TestWait(&first, 2u);
    TestWait(&second, 1u);
    assert(first.generation == second.generation && first.revoked_mappings == 1u);

    xpc_object_t reset = xpc_dictionary_create(NULL, NULL, 0);
    xpc_dictionary_set_string(reset, SOUNDOCK_CONTROL_KEY_COMMAND,
                              SOUNDOCK_CONTROL_COMMAND_RESET_GENERATION);
    xpc_connection_send_message(second.connection, reset);
    xpc_release(reset);
    TestWait(&first, 3u);
    TestWait(&second, 2u);
    assert(first.generation == second.generation);
    assert(first.revoked_mappings == 2u && second.revoked_mappings == 1u);
    TestStop(&second);
    TestStop(&first);
    puts("Authenticated multi-device mappings, global generation and revocation passed");
    return 0;
}
