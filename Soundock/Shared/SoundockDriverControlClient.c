#include "SoundockDriverControlClient.h"

#include "SoundockControlProtocol.h"

#include <dispatch/dispatch.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>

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
    if(client == NULL || client->output_endpoint == NULL)
    {
        return;
    }
    SoundockDriverRingEndpointUnpublish(client->output_endpoint);
    SoundockDriverRingEndpointWaitForQuiescence(client->output_endpoint);
    if(client->mapped_address != NULL)
    {
        (void)munmap(client->mapped_address, client->mapped_size);
    }
    client->mapped_address = NULL;
    client->mapped_size = 0u;
    memset(&client->output_mapping, 0, sizeof(client->output_mapping));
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
    xpc_object_t shared_memory = xpc_dictionary_get_value(
        event,
        SOUNDOCK_CONTROL_KEY_SYSTEM_RING
    );
    if(version != SOUNDOCK_CONTROL_PROTOCOL_VERSION || generation == 0u ||
       announced_size == 0u || shared_memory == NULL ||
       xpc_get_type(shared_memory) != XPC_TYPE_SHMEM)
    {
        return;
    }

    void *address = NULL;
    const size_t mapped_size = xpc_shmem_map(shared_memory, &address);
    if(address == NULL || mapped_size == 0u || mapped_size != announced_size)
    {
        if(address != NULL)
        {
            (void)munmap(address, mapped_size);
        }
        return;
    }

    SoundockDriverControlClientRevoke(client);
    client->mapped_address = address;
    client->mapped_size = mapped_size;
    client->output_mapping.address = address;
    client->output_mapping.mapped_size = mapped_size;
    client->output_mapping.generation = generation;
    if(SoundockDriverRingEndpointPublish(
        client->output_endpoint,
        &client->output_mapping
    ) != kSoundockRingStatusOK)
    {
        SoundockDriverControlClientRevoke(client);
    }
}

static void SoundockDriverControlClientHandleEvent(
    SoundockDriverControlClient *client,
    xpc_object_t event
)
{
    if(event == XPC_ERROR_CONNECTION_INVALID || event == XPC_ERROR_TERMINATION_IMMINENT)
    {
        SoundockDriverControlClientRevoke(client);
        return;
    }
    if(event == XPC_ERROR_CONNECTION_INTERRUPTED)
    {
        SoundockDriverControlClientRevoke(client);
        SoundockDriverControlClientSendHello(client->connection);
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

bool SoundockDriverControlClientStart(
    SoundockDriverControlClient *client,
    SoundockDriverRingEndpoint *output_endpoint
)
{
    if(client == NULL || output_endpoint == NULL)
    {
        return false;
    }
    memset(client, 0, sizeof(*client));
    client->output_endpoint = output_endpoint;

    dispatch_queue_t queue = dispatch_queue_create(
        "com.kskwtnk.soundock.driver-control-client",
        DISPATCH_QUEUE_SERIAL
    );
    xpc_connection_t connection = xpc_connection_create_mach_service(
        SOUNDOCK_CONTROL_SERVICE_NAME,
        queue,
        0u
    );
    if(connection == NULL)
    {
        return false;
    }
    client->connection = connection;
    xpc_connection_set_event_handler(connection, ^(xpc_object_t event) {
        SoundockDriverControlClientHandleEvent(client, event);
    });
    xpc_connection_activate(connection);

    SoundockDriverControlClientSendHello(connection);
    return true;
}

void SoundockDriverControlClientStop(SoundockDriverControlClient *client)
{
    if(client == NULL)
    {
        return;
    }
    if(client->connection != NULL)
    {
        xpc_connection_cancel(client->connection);
        xpc_release(client->connection);
        client->connection = NULL;
    }
    SoundockDriverControlClientRevoke(client);
}
