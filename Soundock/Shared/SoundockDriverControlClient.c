#include "SoundockDriverControlClient.h"

#include "SoundockControlProtocol.h"

#include <dispatch/dispatch.h>
#include <stdint.h>
#include <os/log.h>
#include <string.h>
#include <sys/mman.h>

static void SoundockDriverControlClientConnect(SoundockDriverControlClient *client);

static void SoundockDriverControlClientScheduleRetry(SoundockDriverControlClient *client)
{
    if(client->stopped || client->retry_timer == NULL) { return; }
    dispatch_source_set_timer(client->retry_timer,
        dispatch_time(DISPATCH_TIME_NOW, (int64_t)client->retry_delay_seconds * NSEC_PER_SEC),
        DISPATCH_TIME_FOREVER, NSEC_PER_SEC / 10);
    if(client->retry_delay_seconds < 30u)
    {
        client->retry_delay_seconds *= 2u;
        if(client->retry_delay_seconds > 30u) { client->retry_delay_seconds = 30u; }
    }
}

static void SoundockDriverControlClientSendHello(xpc_connection_t connection)
{
    xpc_object_t hello = xpc_dictionary_create(NULL, NULL, 0u);
    xpc_dictionary_set_string(hello, SOUNDOCK_CONTROL_KEY_COMMAND, SOUNDOCK_CONTROL_COMMAND_HELLO);
    xpc_dictionary_set_string(hello, SOUNDOCK_CONTROL_KEY_ROLE, SOUNDOCK_CONTROL_ROLE_DRIVER);
    xpc_dictionary_set_uint64(
        hello,
        SOUNDOCK_CONTROL_KEY_VERSION,
        SOUNDOCK_CONTROL_PROTOCOL_VERSION
    );
    xpc_connection_send_message(connection, hello);
    xpc_release(hello);
}

static void SoundockDriverControlClientRevoke(SoundockDriverControlClient *client)
{
    if(client == NULL)
    {
        return;
    }
    SoundockDriverRingEndpointUnpublish(client->output_endpoint);
    SoundockDriverRingEndpointUnpublish(client->input_endpoint);
    SoundockDriverRingEndpointWaitForQuiescence(client->output_endpoint);
    SoundockDriverRingEndpointWaitForQuiescence(client->input_endpoint);
    if(client->output_mapped_address != NULL)
    {
        (void)munmap(client->output_mapped_address, client->mapped_size);
    }
    if(client->input_mapped_address != NULL)
    {
        (void)munmap(client->input_mapped_address, client->mapped_size);
    }
    client->output_mapped_address = NULL;
    client->input_mapped_address = NULL;
    client->mapped_size = 0u;
    memset(&client->output_mapping, 0, sizeof(client->output_mapping));
    memset(&client->input_mapping, 0, sizeof(client->input_mapping));
}

static void SoundockDriverControlClientConfigure(
    SoundockDriverControlClient *client,
    xpc_object_t event
)
{
    const uint64_t version = xpc_dictionary_get_uint64(
        event,
        SOUNDOCK_CONTROL_KEY_VERSION
    );
    const uint64_t generation = xpc_dictionary_get_uint64(
        event,
        SOUNDOCK_CONTROL_KEY_GENERATION
    );
    const uint64_t announced_size = xpc_dictionary_get_uint64(
        event,
        SOUNDOCK_CONTROL_KEY_MAPPED_SIZE
    );
    xpc_object_t system_memory = xpc_dictionary_get_value(
        event,
        SOUNDOCK_CONTROL_KEY_SYSTEM_RING
    );
    xpc_object_t mixed_memory = xpc_dictionary_get_value(
        event,
        SOUNDOCK_CONTROL_KEY_MIXED_RING
    );
    if(version != SOUNDOCK_CONTROL_PROTOCOL_VERSION || generation == 0u ||
       announced_size == 0u || system_memory == NULL || mixed_memory == NULL ||
       xpc_get_type(system_memory) != XPC_TYPE_SHMEM ||
       xpc_get_type(mixed_memory) != XPC_TYPE_SHMEM)
    {
        SoundockDriverControlClientRevoke(client);
        return;
    }

    void *output_address = NULL;
    void *input_address = NULL;
    const size_t output_size = xpc_shmem_map(system_memory, &output_address);
    const size_t input_size = xpc_shmem_map(mixed_memory, &input_address);
    if(output_address == NULL || input_address == NULL || output_size == 0u ||
       output_size != announced_size || input_size != announced_size)
    {
        SoundockDriverControlClientRevoke(client);
        if(output_address != NULL)
        {
            (void)munmap(output_address, output_size);
        }
        if(input_address != NULL)
        {
            (void)munmap(input_address, input_size);
        }
        return;
    }
    if(SoundockRingValidate(output_address, output_size, generation) != kSoundockRingStatusOK ||
       SoundockRingValidate(input_address, input_size, generation) != kSoundockRingStatusOK)
    {
        SoundockDriverControlClientRevoke(client);
        (void)munmap(output_address, output_size);
        (void)munmap(input_address, input_size);
        return;
    }

    SoundockDriverControlClientRevoke(client);
    client->output_mapped_address = output_address;
    client->input_mapped_address = input_address;
    client->mapped_size = output_size;
    client->output_mapping.address = output_address;
    client->output_mapping.mapped_size = output_size;
    client->output_mapping.generation = generation;
    client->input_mapping.address = input_address;
    client->input_mapping.mapped_size = input_size;
    client->input_mapping.generation = generation;
    if(SoundockDriverRingEndpointPublish(
        client->output_endpoint,
        &client->output_mapping
    ) != kSoundockRingStatusOK || SoundockDriverRingEndpointPublish(
        client->input_endpoint,
        &client->input_mapping
    ) != kSoundockRingStatusOK)
    {
        SoundockDriverControlClientRevoke(client);
        return;
    }
    client->retry_delay_seconds = 1u;
    xpc_object_t ready = xpc_dictionary_create(NULL, NULL, 0u);
    xpc_dictionary_set_string(ready, SOUNDOCK_CONTROL_KEY_COMMAND,
        SOUNDOCK_CONTROL_COMMAND_DRIVER_READY);
    xpc_dictionary_set_uint64(ready, SOUNDOCK_CONTROL_KEY_GENERATION, generation);
    xpc_connection_send_message(client->connection, ready);
    xpc_release(ready);
}

static void SoundockDriverControlClientHandleEvent(
    SoundockDriverControlClient *client,
    xpc_object_t event
)
{
    if(event == XPC_ERROR_CONNECTION_INVALID || event == XPC_ERROR_CONNECTION_INTERRUPTED ||
       event == XPC_ERROR_TERMINATION_IMMINENT)
    {
        SoundockDriverControlClientRevoke(client);
        xpc_connection_t connection = client->connection;
        client->connection = NULL;
        xpc_connection_cancel(connection);
        xpc_release(connection);
        if(event == XPC_ERROR_TERMINATION_IMMINENT)
        {
            client->stopped = true;
            return;
        }
        os_log_error(OS_LOG_DEFAULT, "Soundock driver control unavailable; reconnect scheduled");
        SoundockDriverControlClientScheduleRetry(client);
        return;
    }
    if(xpc_get_type(event) != XPC_TYPE_DICTIONARY)
    {
        return;
    }
    const char *command = xpc_dictionary_get_string(
        event,
        SOUNDOCK_CONTROL_KEY_COMMAND
    );
    if(command == NULL)
    {
        return;
    }
    if(strcmp(command, SOUNDOCK_CONTROL_COMMAND_CONFIGURE) == 0)
    {
        SoundockDriverControlClientConfigure(client, event);
    }
    else if(strcmp(command, SOUNDOCK_CONTROL_COMMAND_REVOKE) == 0)
    {
        SoundockDriverControlClientRevoke(client);
    }
}

static void SoundockDriverControlClientConnect(SoundockDriverControlClient *client)
{
    if(client->stopped || client->connection != NULL) { return; }
    xpc_connection_t connection = xpc_connection_create_mach_service(
        SOUNDOCK_CONTROL_SERVICE_NAME, client->control_queue,
        XPC_CONNECTION_MACH_SERVICE_PRIVILEGED);
    if(connection == NULL)
    {
        SoundockDriverControlClientScheduleRetry(client);
        return;
    }
    client->connection = connection;
    xpc_connection_set_event_handler(connection, ^(xpc_object_t event) {
        // Cancellation of a replaced connection must not revoke a new mapping.
        if(!client->stopped && client->connection == connection)
        {
            SoundockDriverControlClientHandleEvent(client, event);
        }
    });
    xpc_connection_activate(connection);
    SoundockDriverControlClientSendHello(connection);
}

bool SoundockDriverControlClientStart(
    SoundockDriverControlClient *client,
    SoundockDriverRingEndpoint *output_endpoint,
    SoundockDriverRingEndpoint *input_endpoint
)
{
    if(client == NULL || output_endpoint == NULL || input_endpoint == NULL) { return false; }
    memset(client, 0, sizeof(*client));
    client->output_endpoint = output_endpoint;
    client->input_endpoint = input_endpoint;
    client->retry_delay_seconds = 1u;
    client->control_queue = dispatch_queue_create(
        "com.kskwtnk.soundock.driver-control-client", DISPATCH_QUEUE_SERIAL);
    client->retry_timer = dispatch_source_create(
        DISPATCH_SOURCE_TYPE_TIMER, 0, 0, client->control_queue);
    if(client->retry_timer == NULL)
    {
        dispatch_release(client->control_queue);
        client->control_queue = NULL;
        return false;
    }
    dispatch_source_set_event_handler(client->retry_timer, ^{
        SoundockDriverControlClientConnect(client);
    });
    dispatch_activate(client->retry_timer);
    dispatch_sync(client->control_queue, ^{
        SoundockDriverControlClientConnect(client);
    });
    return true;
}

void SoundockDriverControlClientStop(SoundockDriverControlClient *client)
{
    if(client == NULL || client->control_queue == NULL) { return; }
    dispatch_sync(client->control_queue, ^{
        client->stopped = true;
        dispatch_source_cancel(client->retry_timer);
        dispatch_release(client->retry_timer);
        client->retry_timer = NULL;
        if(client->connection != NULL)
        {
            xpc_connection_cancel(client->connection);
            xpc_release(client->connection);
            client->connection = NULL;
        }
        SoundockDriverControlClientRevoke(client);
    });
    dispatch_release(client->control_queue);
    client->control_queue = NULL;
}
