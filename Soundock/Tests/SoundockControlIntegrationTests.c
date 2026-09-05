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
    __block int phase = 0;
    __block uint64_t initial_generation = 0u;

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
        if(command != NULL && strcmp(command, SOUNDOCK_CONTROL_COMMAND_REVOKE) == 0 &&
           phase == 1)
        {
            phase = 2;
            return;
        }
        if(command == NULL || strcmp(command, SOUNDOCK_CONTROL_COMMAND_CONFIGURE) != 0 ||
           (phase != 0 && phase != 2))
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
        xpc_object_t system_object = xpc_dictionary_get_value(
            event,
            SOUNDOCK_CONTROL_KEY_SYSTEM_RING
        );
        xpc_object_t mixed_object = xpc_dictionary_get_value(
            event,
            SOUNDOCK_CONTROL_KEY_MIXED_RING
        );
        void *system_address = NULL;
        void *mixed_address = NULL;
        const size_t system_size = system_object == NULL
            ? 0u : xpc_shmem_map(system_object, &system_address);
        const size_t mixed_size = mixed_object == NULL
            ? 0u : xpc_shmem_map(mixed_object, &mixed_address);
        if(system_address != NULL && mixed_address != NULL &&
           system_address != mixed_address && system_size == announced_size &&
           mixed_size == announced_size &&
           SoundockRingValidate(
               system_address, system_size, generation) == kSoundockRingStatusOK &&
           SoundockRingValidate(
               mixed_address, mixed_size, generation) == kSoundockRingStatusOK)
        {
            const SoundockRingHeader *system_header = system_address;
            const SoundockRingHeader *mixed_header = mixed_address;
            float frames[4] = { 0.25f, -0.25f, 0.5f, -0.5f };
            if(phase == 0 &&
               system_header->metadata.capacity_frames == SOUNDOCK_CONTROL_RING_CAPACITY_FRAMES &&
               mixed_header->metadata.capacity_frames == SOUNDOCK_CONTROL_RING_CAPACITY_FRAMES &&
               SoundockRingWrite(
                   mixed_address, mixed_size, generation, frames, 2u).frames == 2u &&
               SoundockRingFillFrames(system_header) == 0u &&
               SoundockRingFillFrames(mixed_header) == 2u)
            {
                initial_generation = generation;
                phase = 1;
                xpc_object_t reset = xpc_dictionary_create(NULL, NULL, 0u);
                xpc_dictionary_set_string(
                    reset, SOUNDOCK_CONTROL_KEY_COMMAND,
                    SOUNDOCK_CONTROL_COMMAND_RESET_GENERATION);
                xpc_connection_send_message(connection, reset);
                xpc_release(reset);
            }
            else if(phase == 2 && generation > initial_generation &&
                    SoundockRingFillFrames(system_header) == 0u &&
                    SoundockRingFillFrames(mixed_header) == 0u)
            {
                result = EXIT_SUCCESS;
            }
        }
        if(system_address != NULL)
        {
            (void)munmap(system_address, system_size);
        }
        if(mixed_address != NULL)
        {
            (void)munmap(mixed_address, mixed_size);
        }
        if(result == EXIT_SUCCESS || phase == 0)
        {
            dispatch_semaphore_signal(completed);
        }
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
