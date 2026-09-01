#include "SoundockControlProtocol.h"
#include "SoundockRingBuffer.h"

#include <dispatch/dispatch.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <xpc/xpc.h>

int main(void)
{
    dispatch_queue_t queue = dispatch_queue_create(
        "com.kskwtnk.soundock.control-integration-test",
        DISPATCH_QUEUE_SERIAL
    );
    dispatch_semaphore_t completed = dispatch_semaphore_create(0);
    __block int result = EXIT_FAILURE;

    xpc_connection_t connection = xpc_connection_create_mach_service(
        SOUNDOCK_CONTROL_SERVICE_NAME,
        queue,
        0u
    );
    if(connection == NULL)
    {
        return EXIT_FAILURE;
    }
    xpc_connection_set_event_handler(connection, ^(xpc_object_t event) {
        if(xpc_get_type(event) != XPC_TYPE_DICTIONARY)
        {
            dispatch_semaphore_signal(completed);
            return;
        }
        const char *command = xpc_dictionary_get_string(
            event,
            SOUNDOCK_CONTROL_KEY_COMMAND
        );
        if(command == NULL || strcmp(command, SOUNDOCK_CONTROL_COMMAND_CONFIGURE) != 0)
        {
            dispatch_semaphore_signal(completed);
            return;
        }

        const uint64_t generation = xpc_dictionary_get_uint64(
            event,
            SOUNDOCK_CONTROL_KEY_GENERATION
        );
        const uint64_t announced_size = xpc_dictionary_get_uint64(
            event,
            SOUNDOCK_CONTROL_KEY_MAPPED_SIZE
        );
        xpc_object_t object = xpc_dictionary_get_value(
            event,
            SOUNDOCK_CONTROL_KEY_SYSTEM_RING
        );
        void *address = NULL;
        const size_t mapped_size = object == NULL ? 0u : xpc_shmem_map(object, &address);
        if(address != NULL && mapped_size == announced_size &&
           SoundockRingValidate(address, mapped_size, generation) == kSoundockRingStatusOK)
        {
            const SoundockRingHeader *header = address;
            if(header->metadata.capacity_frames == SOUNDOCK_CONTROL_RING_CAPACITY_FRAMES)
            {
                result = EXIT_SUCCESS;
            }
        }
        if(address != NULL)
        {
            (void)munmap(address, mapped_size);
        }
        dispatch_semaphore_signal(completed);
    });
    xpc_connection_activate(connection);

    xpc_object_t hello = xpc_dictionary_create(NULL, NULL, 0u);
    xpc_dictionary_set_string(hello, SOUNDOCK_CONTROL_KEY_COMMAND, SOUNDOCK_CONTROL_COMMAND_HELLO);
    xpc_dictionary_set_string(hello, SOUNDOCK_CONTROL_KEY_ROLE, SOUNDOCK_CONTROL_ROLE_APP);
    xpc_dictionary_set_uint64(
        hello,
        SOUNDOCK_CONTROL_KEY_VERSION,
        SOUNDOCK_CONTROL_PROTOCOL_VERSION
    );
    xpc_connection_send_message(connection, hello);
    xpc_release(hello);

    const dispatch_time_t deadline = dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC);
    if(dispatch_semaphore_wait(completed, deadline) != 0)
    {
        fprintf(stderr, "Timed out waiting for the control service\n");
        result = EXIT_FAILURE;
    }
    xpc_connection_cancel(connection);
    xpc_release(connection);

    if(result == EXIT_SUCCESS)
    {
        puts("Soundock control service integration test passed");
    }
    return result;
}
