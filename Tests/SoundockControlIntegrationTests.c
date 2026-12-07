// Unprivileged launchd integration: authenticated app, zero consumers,
// mapping and fresh session reset. Active-client routing uses anonymous XPC tests.
#include "SoundockControlProtocol.h"
#include "SoundockRoutes.h"
#include <dispatch/dispatch.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <xpc/xpc.h>
int main(int argc, char **argv)
{
    const bool expect_rejection = argc == 2 && !strcmp(argv[1], "--expect-rejection");
    dispatch_queue_t queue = dispatch_queue_create("soundock.integration", DISPATCH_QUEUE_SERIAL);
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    __block int result = EXIT_FAILURE;
    __block uint64_t initial = 0;
    xpc_connection_t connection =
        xpc_connection_create_mach_service(SOUNDOCK_CONTROL_SERVICE_NAME, queue, 0);
    if (!connection)
        return result;
    xpc_connection_set_event_handler(connection, ^(xpc_object_t event) {
        if (xpc_get_type(event) != XPC_TYPE_DICTIONARY)
            return;
        if (expect_rejection)
        {
            const char *error = xpc_dictionary_get_string(event, SOUNDOCK_CONTROL_KEY_ERROR);
            result = error && !strcmp(error, "invalid control handshake") ? EXIT_SUCCESS : EXIT_FAILURE;
            dispatch_semaphore_signal(done);
            return;
        }
        const char *command = xpc_dictionary_get_string(event, SOUNDOCK_CONTROL_KEY_COMMAND);
        if (!command || strcmp(command, SOUNDOCK_CONTROL_COMMAND_CONFIGURE))
            return;
        xpc_object_t banks = xpc_dictionary_get_value(event, SOUNDOCK_CONTROL_KEY_BANKS);
        if (!banks || xpc_get_type(banks) != XPC_TYPE_ARRAY || xpc_array_get_count(banks) != 1u)
        {
            dispatch_semaphore_signal(done);
            return;
        }
        event = xpc_array_get_value(banks, 0u);
        uint64_t gen = xpc_dictionary_get_uint64(event, SOUNDOCK_CONTROL_KEY_GENERATION);
        xpc_object_t object = xpc_dictionary_get_value(event, SOUNDOCK_CONTROL_KEY_ROUTES);
        if (!object || xpc_get_type(object) != XPC_TYPE_SHMEM)
        {
            dispatch_semaphore_signal(done);
            return;
        }
        void *address = NULL;
        size_t size = xpc_shmem_map(object, &address);
        size_t manifest_size = 0u;
        const void *manifest = xpc_dictionary_get_data(
            event, SOUNDOCK_CONTROL_KEY_DEVICES, &manifest_size);
        uint64_t manifest_device = 0u;
        if (manifest && manifest_size == sizeof(manifest_device))
            memcpy(&manifest_device, manifest, sizeof(manifest_device));
        bool valid = xpc_dictionary_get_uint64(event, SOUNDOCK_CONTROL_KEY_VERSION) ==
                         SOUNDOCK_CONTROL_PROTOCOL_VERSION &&
                     xpc_dictionary_get_uint64(event, SOUNDOCK_CONTROL_KEY_DEVICE) ==
                         SOUNDOCK_CONTROL_DEFAULT_DEVICE &&
                     manifest_device == SOUNDOCK_CONTROL_DEFAULT_DEVICE &&
                     size == xpc_dictionary_get_uint64(event, SOUNDOCK_CONTROL_KEY_MAPPED_SIZE) &&
                     SoundockRouteBankValidate(address, size, gen) &&
                     ((SoundockRouteBank *)address)->snapshot.count == 0;
        if (address)
            munmap(address, size);
        if (!valid)
        {
            dispatch_semaphore_signal(done);
            return;
        }
        if (initial)
        {
            result = gen != initial ? EXIT_SUCCESS : EXIT_FAILURE;
            dispatch_semaphore_signal(done);
            return;
        }
        initial = gen;
        xpc_object_t reset = xpc_dictionary_create(NULL, NULL, 0);
        xpc_dictionary_set_string(reset, SOUNDOCK_CONTROL_KEY_COMMAND,
                                  SOUNDOCK_CONTROL_COMMAND_RESET_GENERATION);
        xpc_dictionary_set_uint64(reset, SOUNDOCK_CONTROL_KEY_DEVICE,
                                  SOUNDOCK_CONTROL_DEFAULT_DEVICE);
        xpc_connection_send_message(connection, reset);
        xpc_release(reset);
    });
    xpc_connection_activate(connection);
    xpc_object_t hello = xpc_dictionary_create(NULL, NULL, 0);
    xpc_dictionary_set_string(hello, SOUNDOCK_CONTROL_KEY_COMMAND, SOUNDOCK_CONTROL_COMMAND_HELLO);
    xpc_dictionary_set_string(hello, SOUNDOCK_CONTROL_KEY_ROLE, SOUNDOCK_CONTROL_ROLE_APP);
    xpc_dictionary_set_uint64(hello, SOUNDOCK_CONTROL_KEY_VERSION,
                              SOUNDOCK_CONTROL_PROTOCOL_VERSION);
    xpc_dictionary_set_uint64(hello, SOUNDOCK_CONTROL_KEY_DEVICE, SOUNDOCK_CONTROL_DEFAULT_DEVICE);
    xpc_connection_send_message(connection, hello);
    xpc_release(hello);
    if (dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC)))
        fprintf(stderr, "Control integration timed out\n");
    xpc_connection_cancel(connection);
    xpc_release(connection);
    if (result == EXIT_SUCCESS)
        puts(expect_rejection ? "Release helper explicitly rejected the ad-hoc client" :
                                "Authenticated zero-consumer mapping and session reset passed");
    return result;
}
