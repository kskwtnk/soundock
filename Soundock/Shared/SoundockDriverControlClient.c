#include "SoundockDriverControlClient.h"

#include "SoundockControlProtocol.h"

#include <dispatch/dispatch.h>
#include <os/log.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>

static void SoundockDriverControlClientConnect(SoundockDriverControlClient *client);

static void SoundockDriverControlClientScheduleRetry(SoundockDriverControlClient *client)
{
    if (client->stopped || client->retry_timer == NULL)
    {
        return;
    }
    dispatch_source_set_timer(
        client->retry_timer,
        dispatch_time(DISPATCH_TIME_NOW, (int64_t)client->retry_delay_seconds * NSEC_PER_SEC),
        DISPATCH_TIME_FOREVER, NSEC_PER_SEC / 10);
    if (client->retry_delay_seconds < 30u)
    {
        client->retry_delay_seconds *= 2u;
        if (client->retry_delay_seconds > 30u)
        {
            client->retry_delay_seconds = 30u;
        }
    }
}

static void SoundockDriverControlClientSendHello(xpc_connection_t connection)
{
    xpc_object_t hello = xpc_dictionary_create(NULL, NULL, 0u);
    xpc_dictionary_set_string(hello, SOUNDOCK_CONTROL_KEY_COMMAND, SOUNDOCK_CONTROL_COMMAND_HELLO);
    xpc_dictionary_set_string(hello, SOUNDOCK_CONTROL_KEY_ROLE, SOUNDOCK_CONTROL_ROLE_DRIVER);
    xpc_dictionary_set_uint64(hello, SOUNDOCK_CONTROL_KEY_VERSION,
                              SOUNDOCK_CONTROL_PROTOCOL_VERSION);
    xpc_connection_send_message(connection, hello);
    xpc_release(hello);
}

static void SoundockDriverControlClientRevoke(SoundockDriverControlClient *client)
{
    if (client == NULL)
    {
        return;
    }
    SoundockRouteClose(&client->routes);
    if (client->routes.bank)
        munmap(client->routes.bank, client->routes.size);
    client->routes.bank = NULL;
    client->routes.size = 0;
}

static void SoundockDriverControlClientSendConsumers(SoundockDriverControlClient *client)
{
    if (!client->connection)
        return;
    SoundockConsumerSnapshot snapshot = SoundockRegistrySnapshot(&client->registry);
    xpc_object_t message = xpc_dictionary_create(NULL, NULL, 0);
    xpc_dictionary_set_string(message, SOUNDOCK_CONTROL_KEY_COMMAND,
                              SOUNDOCK_CONTROL_COMMAND_CONSUMERS);
    xpc_dictionary_set_uint64(message, SOUNDOCK_CONTROL_KEY_VERSION,
                              SOUNDOCK_CONTROL_PROTOCOL_VERSION);
    xpc_dictionary_set_data(message, SOUNDOCK_CONTROL_KEY_CONSUMERS, &snapshot, sizeof(snapshot));
    xpc_connection_send_message(client->connection, message);
    xpc_release(message);
}

static void SoundockDriverControlClientConfigure(SoundockDriverControlClient *client,
                                                 xpc_object_t event)
{
    uint64_t gen = xpc_dictionary_get_uint64(event, SOUNDOCK_CONTROL_KEY_GENERATION);
    uint64_t rev = xpc_dictionary_get_uint64(event, SOUNDOCK_CONTROL_KEY_REVISION);
    if (xpc_dictionary_get_uint64(event, SOUNDOCK_CONTROL_KEY_VERSION) !=
        SOUNDOCK_CONTROL_PROTOCOL_VERSION)
    {
        SoundockDriverControlClientRevoke(client);
        return;
    }
    // Ignore an in-flight configuration for a roster already replaced locally.
    if (rev != client->registry.revision || (gen && gen <= client->last_generation))
        return;
    SoundockDriverControlClientRevoke(client);
    xpc_object_t memory = xpc_dictionary_get_value(event, SOUNDOCK_CONTROL_KEY_ROUTES);
    if (xpc_dictionary_get_uint64(event, SOUNDOCK_CONTROL_KEY_VERSION) !=
            SOUNDOCK_CONTROL_PROTOCOL_VERSION ||
        !memory || xpc_get_type(memory) != XPC_TYPE_SHMEM)
        return;
    void *address = NULL;
    size_t size = xpc_shmem_map(memory, &address);
    SoundockConsumerSnapshot expected = SoundockRegistrySnapshot(&client->registry);
    SoundockRouteBank *bank = address;
    if (!SoundockRouteBankValidate(bank, size, gen) ||
        size != xpc_dictionary_get_uint64(event, SOUNDOCK_CONTROL_KEY_MAPPED_SIZE) ||
        bank->snapshot.revision != rev || bank->snapshot.count != expected.count ||
        memcmp(bank->snapshot.clients, expected.clients, sizeof(expected.clients)))
    {
        if (address)
            munmap(address, size);
        return;
    }
    client->last_generation = gen;
    client->routes.bank = bank;
    client->routes.size = size;
    atomic_store_explicit(&client->routes.gate, 0, memory_order_release);
    client->retry_delay_seconds = 1;
    xpc_object_t ready = xpc_dictionary_create(NULL, NULL, 0);
    xpc_dictionary_set_string(ready, SOUNDOCK_CONTROL_KEY_COMMAND,
                              SOUNDOCK_CONTROL_COMMAND_DRIVER_READY);
    xpc_dictionary_set_uint64(ready, SOUNDOCK_CONTROL_KEY_GENERATION, gen);
    xpc_connection_send_message(client->connection, ready);
    xpc_release(ready);
}

static void SoundockDriverControlClientHandleEvent(SoundockDriverControlClient *client,
                                                   xpc_object_t event)
{
    if (event == XPC_ERROR_CONNECTION_INVALID || event == XPC_ERROR_CONNECTION_INTERRUPTED ||
        event == XPC_ERROR_TERMINATION_IMMINENT)
    {
        SoundockDriverControlClientRevoke(client);
        xpc_connection_t connection = client->connection;
        client->connection = NULL;
        xpc_connection_cancel(connection);
        xpc_release(connection);
        if (event == XPC_ERROR_TERMINATION_IMMINENT)
        {
            client->stopped = true;
            return;
        }
        os_log_error(OS_LOG_DEFAULT, "Soundock driver control unavailable; reconnect scheduled");
        SoundockDriverControlClientScheduleRetry(client);
        return;
    }
    if (xpc_get_type(event) != XPC_TYPE_DICTIONARY)
    {
        return;
    }
    const char *command = xpc_dictionary_get_string(event, SOUNDOCK_CONTROL_KEY_COMMAND);
    if (command == NULL)
    {
        return;
    }
    if (strcmp(command, SOUNDOCK_CONTROL_COMMAND_CONFIGURE) == 0)
    {
        SoundockDriverControlClientConfigure(client, event);
    }
    else if (strcmp(command, SOUNDOCK_CONTROL_COMMAND_REVOKE) == 0)
    {
        SoundockDriverControlClientRevoke(client);
    }
}

static void SoundockDriverControlClientConnect(SoundockDriverControlClient *client)
{
    if (client->stopped || client->connection != NULL)
    {
        return;
    }
    xpc_connection_t connection =
        xpc_connection_create_mach_service(SOUNDOCK_CONTROL_SERVICE_NAME, client->control_queue,
                                           XPC_CONNECTION_MACH_SERVICE_PRIVILEGED);
    if (connection == NULL)
    {
        SoundockDriverControlClientScheduleRetry(client);
        return;
    }
    client->connection = connection;
    client->last_generation = 0;
    xpc_connection_set_event_handler(connection, ^(xpc_object_t event) {
        // Cancellation of a replaced connection must not revoke a new mapping.
        if (!client->stopped && client->connection == connection)
        {
            SoundockDriverControlClientHandleEvent(client, event);
        }
    });
    xpc_connection_activate(connection);
    SoundockDriverControlClientSendHello(connection);
    SoundockDriverControlClientSendConsumers(client);
}

bool SoundockDriverControlClientStart(SoundockDriverControlClient *client)
{
    if(client == NULL)return false;
    memset(client, 0, sizeof(*client));
    SoundockRouteViewInit(&client->routes);
    client->registry.revision = 1;
    client->retry_delay_seconds = 1u;
    client->control_queue =
        dispatch_queue_create("com.kskwtnk.soundock.driver-control-client", DISPATCH_QUEUE_SERIAL);
    client->retry_timer =
        dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, client->control_queue);
    if (client->retry_timer == NULL)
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
    if (client == NULL || client->control_queue == NULL)
    {
        return;
    }
    dispatch_sync(client->control_queue, ^{
        client->stopped = true;
        dispatch_source_cancel(client->retry_timer);
        dispatch_release(client->retry_timer);
        client->retry_timer = NULL;
        if (client->connection != NULL)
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

void SoundockDriverControlClientAdd(SoundockDriverControlClient *client, uint32_t id, int32_t pid,
                                    const char *bundle)
{
    if (!client->control_queue)
        return;
    dispatch_sync(client->control_queue, ^{
        if (SoundockRegistryAdd(&client->registry, id, pid))
        {
            int slot = SoundockRegistryFind(&client->registry, id);
            if (bundle)
                strlcpy(client->registry.bundle_ids[slot], bundle,
                        sizeof(client->registry.bundle_ids[slot]));
            os_log_info(OS_LOG_DEFAULT, "Soundock registered client %u process %d", id, pid);
            SoundockDriverControlClientRevoke(client);
            SoundockDriverControlClientSendConsumers(client);
        }
        else
            os_log_error(OS_LOG_DEFAULT, "Soundock client registry capacity/identity rejected: %u",
                         id);
    });
}
void SoundockDriverControlClientRemove(SoundockDriverControlClient *client, uint32_t id)
{
    if (!client->control_queue)
        return;
    dispatch_sync(client->control_queue, ^{
        if (SoundockRegistryRemove(&client->registry, id))
        {
            SoundockDriverControlClientRevoke(client);
            SoundockDriverControlClientSendConsumers(client);
        }
    });
}
void SoundockDriverControlClientIO(SoundockDriverControlClient *client, uint32_t id, bool start)
{
    if (!client->control_queue)
        return;
    dispatch_sync(client->control_queue, ^{
        if (SoundockRegistryIO(&client->registry, id, start))
        {
            SoundockDriverControlClientRevoke(client);
            SoundockDriverControlClientSendConsumers(client);
        }
    });
}
