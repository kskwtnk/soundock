#include "SoundockDriverControlClient.h"

#include "SoundockControlProtocol.h"
#include "SoundockControlHub.h"

#include <dispatch/dispatch.h>
#include <errno.h>
#include <libproc.h>
#include <os/log.h>
#include <signal.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/proc_info.h>

static void SoundockDriverControlClientConnect(SoundockDriverControlClient *client);
static void SoundockDriverControlClientSendConsumers(SoundockDriverControlClient *client);
static uint32_t SoundockDriverControlClientDrainObserved(SoundockDriverControlClient *client);
static SoundockControlHub gDriverControlHub;
static uint64_t gDriverDevices[SOUNDOCK_MAX_INPUTS];
static size_t gDriverDeviceCount;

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

static void SoundockDriverControlClientSendHello(
    xpc_connection_t connection, const SoundockDriverControlClient *client)
{
    dispatch_sync(gDriverControlHub.queue, ^{
        xpc_object_t hello = xpc_dictionary_create(NULL, NULL, 0u);
        xpc_dictionary_set_string(hello, SOUNDOCK_CONTROL_KEY_COMMAND, SOUNDOCK_CONTROL_COMMAND_HELLO);
        xpc_dictionary_set_string(hello, SOUNDOCK_CONTROL_KEY_ROLE, SOUNDOCK_CONTROL_ROLE_DRIVER);
        xpc_dictionary_set_uint64(hello, SOUNDOCK_CONTROL_KEY_VERSION,
                                  SOUNDOCK_CONTROL_PROTOCOL_VERSION);
        xpc_dictionary_set_uint64(hello, SOUNDOCK_CONTROL_KEY_DEVICE, client->device);
        if (client->device == SOUNDOCK_CONTROL_DEFAULT_DEVICE)
            xpc_dictionary_set_data(hello, SOUNDOCK_CONTROL_KEY_DEVICES, gDriverDevices,
                                    gDriverDeviceCount * sizeof(*gDriverDevices));
        xpc_connection_send_message(connection, hello);
        xpc_release(hello);
    });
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

static uint64_t SoundockDriverProcessStartUsec(int32_t pid)
{
    struct proc_bsdinfo info = {0};
    int size = proc_pidinfo((pid_t)pid, PROC_PIDTBSDINFO, 0, &info, sizeof(info));
    if (size != (int)sizeof(info) || info.pbi_pid != (uint32_t)pid)
        return 0;
    return (uint64_t)info.pbi_start_tvsec * UINT64_C(1000000) +
           (uint64_t)info.pbi_start_tvusec;
}

// HAL may leave a client registration behind when a process exits without a
// matching RemoveDeviceClient. This runs only on the serialized non-RT queue;
// never call it from an audio callback.
static uint32_t SoundockDriverControlClientPruneDead(
    SoundockDriverControlClient *client)
{
    uint32_t pruned = 0;
    for (unsigned i = 0; i < SOUNDOCK_MAX_CLIENTS; i++)
    {
        const SoundockConsumer consumer = client->registry.clients[i];
        if (!consumer.client_id || consumer.pid <= 0)
            continue;
        const uint64_t recorded_start = client->registry.process_start_usec[i];
        const uint64_t current_start = SoundockDriverProcessStartUsec(consumer.pid);
        bool dead = recorded_start != 0 && current_start != 0 &&
                    recorded_start != current_start;
        errno = 0;
        if (!dead && !(kill((pid_t)consumer.pid, 0) == -1 && errno == ESRCH))
            continue;
        if (SoundockRegistryRemove(&client->registry, consumer.client_id))
            pruned++;
    }
    if (pruned)
        os_log_info(OS_LOG_DEFAULT, "Soundock pruned dead clients %u", pruned);
    return pruned;
}

static void SoundockDriverControlClientPruneAndPublish(
    SoundockDriverControlClient *client)
{
    const uint64_t revision = client->registry.revision;
    (void)SoundockDriverControlClientPruneDead(client);
    (void)SoundockDriverControlClientDrainObserved(client);
    if (revision == client->registry.revision)
        return;
    SoundockDriverControlClientRevoke(client);
    SoundockDriverControlClientSendConsumers(client);
}

// ProcessInput is observed in the realtime callback through a bounded atomic
// set. This queue runs only on the serialized control queue and is therefore
// the sole place that mutates the registry or publishes a new route bank.
static uint32_t SoundockDriverControlClientDrainObserved(SoundockDriverControlClient *client)
{
    uint32_t activated = 0;
    for (unsigned i = 0; i < SOUNDOCK_MAX_CLIENTS; i++)
    {
        const uint32_t id = atomic_exchange_explicit(
            &client->observed_process_input[i], 0u, memory_order_acq_rel);
        if (!id)
            continue;
        if (!client->device_io_running)
            continue;
        if (SoundockRegistryObserveInputClient(&client->registry, id))
        {
            activated++;
            const SoundockConsumerSnapshot active =
                SoundockRegistrySnapshot(&client->registry);
            os_log_info(OS_LOG_DEFAULT,
                        "Soundock observed ProcessInput client %u active %u revision %llu",
                        id, active.count, active.revision);
        }
        else if (SoundockRegistryFind(&client->registry, id) < 0)
        {
            os_log_error(OS_LOG_DEFAULT,
                         "Soundock observed ProcessInput unknown client %u", id);
        }
    }
    return activated;
}

static void SoundockDriverControlClientClearObserved(SoundockDriverControlClient *client)
{
    for (unsigned i = 0; i < SOUNDOCK_MAX_CLIENTS; i++)
        atomic_store_explicit(&client->observed_process_input[i], 0u, memory_order_release);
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
    xpc_dictionary_set_uint64(message, SOUNDOCK_CONTROL_KEY_DEVICE, client->device);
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
            SOUNDOCK_CONTROL_PROTOCOL_VERSION ||
        xpc_dictionary_get_uint64(event, SOUNDOCK_CONTROL_KEY_DEVICE) != client->device)
    {
        SoundockDriverControlClientRevoke(client);
        return;
    }
    // Ignore an in-flight configuration for a roster already replaced locally.
    if (rev != client->registry.revision || (gen && gen <= client->last_generation))
        return;
    SoundockDriverControlClientRevoke(client);
    xpc_object_t memory = xpc_dictionary_get_value(event, SOUNDOCK_CONTROL_KEY_ROUTES);
    if (!memory || xpc_get_type(memory) != XPC_TYPE_SHMEM)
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
    SoundockRouteOpen(&client->routes);
    client->retry_delay_seconds = 1;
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
    else if (strcmp(command, SOUNDOCK_CONTROL_COMMAND_ADD_DEVICE) == 0 &&
             client->device == SOUNDOCK_CONTROL_DEFAULT_DEVICE &&
             xpc_dictionary_get_uint64(event, SOUNDOCK_CONTROL_KEY_VERSION) ==
                 SOUNDOCK_CONTROL_PROTOCOL_VERSION &&
             xpc_dictionary_get_uint64(event, SOUNDOCK_CONTROL_KEY_DEVICE) == client->device &&
             client->add_device_handler)
    {
        client->add_device_handler(client->add_device_context);
    }
    else if (strcmp(command, SOUNDOCK_CONTROL_COMMAND_REMOVE_LAST_DEVICE) == 0 &&
             client->device == SOUNDOCK_CONTROL_DEFAULT_DEVICE &&
             xpc_dictionary_get_uint64(event, SOUNDOCK_CONTROL_KEY_VERSION) ==
                 SOUNDOCK_CONTROL_PROTOCOL_VERSION &&
             xpc_dictionary_get_uint64(event, SOUNDOCK_CONTROL_KEY_DEVICE) == client->device &&
             client->remove_last_device_handler)
    {
        client->remove_last_device_handler(client->remove_last_device_context);
    }
}

static void SoundockDriverControlClientHubEvent(
    void *owner, xpc_connection_t connection, xpc_object_t event)
{
    SoundockDriverControlClient *client = owner;
    if (!client->stopped && client->connection == connection)
        SoundockDriverControlClientHandleEvent(client, event);
}

static void SoundockDriverControlClientConnect(SoundockDriverControlClient *client)
{
    if (client->stopped || client->connection != NULL)
    {
        return;
    }
    xpc_connection_t connection = SoundockControlHubAttach(
        &gDriverControlHub, client, client->device, client->control_queue,
        SoundockDriverControlClientHubEvent);
    if (connection == NULL)
    {
        SoundockDriverControlClientScheduleRetry(client);
        return;
    }
    client->connection = connection;
    client->last_generation = 0;
    SoundockDriverControlClientSendHello(connection, client);
    SoundockDriverControlClientSendConsumers(client);
}

bool SoundockDriverControlClientStart(SoundockDriverControlClient *client)
{
    return SoundockDriverControlClientStartForDevice(client, SOUNDOCK_CONTROL_DEFAULT_DEVICE);
}

bool SoundockDriverControlClientStartForDevice(SoundockDriverControlClient *client, uint64_t device)
{
    return SoundockDriverControlClientStartWithManifest(client, device, &device, 1u);
}

static bool SoundockDriverControlClientValidManifest(
    uint64_t device, const uint64_t *devices, size_t count)
{
    if (!device || device > SOUNDOCK_MAX_INPUTS || !devices || !count ||
        count > SOUNDOCK_MAX_INPUTS)
        return false;
    bool found = false;
    for (size_t i = 0; i < count; ++i)
    {
        if (!devices[i] || devices[i] > SOUNDOCK_MAX_INPUTS ||
            (i && devices[i] <= devices[i - 1u]))
            return false;
        if (devices[i] == device)
            found = true;
    }
    return found;
}

bool SoundockDriverControlClientStartWithManifest(
    SoundockDriverControlClient *client, uint64_t device, const uint64_t *devices, size_t count)
{
    if (!client || !SoundockDriverControlClientValidManifest(device, devices, count))
        return false;
    memset(client, 0, sizeof(*client));
    client->device = device;
    if (device == SOUNDOCK_CONTROL_DEFAULT_DEVICE)
    {
        SoundockControlHubInit(&gDriverControlHub);
        if (!gDriverControlHub.queue)
            return false;
        dispatch_sync(gDriverControlHub.queue, ^{
            memcpy(gDriverDevices, devices, count * sizeof(*devices));
            gDriverDeviceCount = count;
        });
    }
    for (unsigned i = 0; i < SOUNDOCK_MAX_CLIENTS; i++)
        atomic_init(&client->observed_process_input[i], 0u);
    SoundockRouteViewInit(&client->routes);
    client->registry.revision = 1;
    client->retry_delay_seconds = 1u;
    client->control_queue =
        dispatch_queue_create("com.kskwtnk.soundock.driver-control-client", DISPATCH_QUEUE_SERIAL);
    if (!client->control_queue)
    {
        client->control_queue = NULL;
        return false;
    }
    client->retry_timer =
        dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, client->control_queue);
    client->prune_timer =
        dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, client->control_queue);
    if (client->retry_timer == NULL || client->prune_timer == NULL)
    {
        if (client->retry_timer)
            dispatch_release(client->retry_timer);
        if (client->prune_timer)
            dispatch_release(client->prune_timer);
        dispatch_release(client->control_queue);
        client->retry_timer = NULL;
        client->prune_timer = NULL;
        client->control_queue = NULL;
        return false;
    }
    dispatch_source_set_event_handler(client->retry_timer, ^{
        SoundockDriverControlClientConnect(client);
    });
    dispatch_activate(client->retry_timer);
    dispatch_source_set_timer(client->prune_timer,
                              dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC),
                              NSEC_PER_SEC, NSEC_PER_SEC / 10);
    dispatch_source_set_event_handler(client->prune_timer, ^{
        if (!client->stopped)
            SoundockDriverControlClientPruneAndPublish(client);
    });
    dispatch_activate(client->prune_timer);
    dispatch_sync(client->control_queue, ^{
        SoundockDriverControlClientConnect(client);
    });
    return true;
}

bool SoundockDriverControlClientUpdateManifest(
    SoundockDriverControlClient *client, const uint64_t *devices, size_t count)
{
    if (!client || !client->control_queue ||
        client->device != SOUNDOCK_CONTROL_DEFAULT_DEVICE ||
        !SoundockDriverControlClientValidManifest(client->device, devices, count))
        return false;
    __block bool accepted = false;
    dispatch_sync(client->control_queue, ^{
        if (client->stopped)
            return;
        dispatch_sync(gDriverControlHub.queue, ^{
            if (gDriverDeviceCount == count &&
                memcmp(gDriverDevices, devices, count * sizeof(*devices)) == 0)
                return;
            memcpy(gDriverDevices, devices, count * sizeof(*devices));
            gDriverDeviceCount = count;
            if (client->connection)
            {
                xpc_object_t message = xpc_dictionary_create(NULL, NULL, 0u);
                xpc_dictionary_set_string(message, SOUNDOCK_CONTROL_KEY_COMMAND,
                                          SOUNDOCK_CONTROL_COMMAND_TOPOLOGY);
                xpc_dictionary_set_uint64(message, SOUNDOCK_CONTROL_KEY_VERSION,
                                          SOUNDOCK_CONTROL_PROTOCOL_VERSION);
                xpc_dictionary_set_uint64(message, SOUNDOCK_CONTROL_KEY_DEVICE, client->device);
                xpc_dictionary_set_data(message, SOUNDOCK_CONTROL_KEY_DEVICES,
                                        gDriverDevices, count * sizeof(*devices));
                xpc_connection_send_message(client->connection, message);
                xpc_release(message);
            }
        });
        accepted = true;
    });
    return accepted;
}

void SoundockDriverControlClientSetAddDeviceHandler(
    SoundockDriverControlClient *client, void (*handler)(void *), void *context)
{
    if (!client || !client->control_queue)
        return;
    dispatch_sync(client->control_queue, ^{
        client->add_device_handler = handler;
        client->add_device_context = context;
    });
}

void SoundockDriverControlClientSetRemoveLastDeviceHandler(
    SoundockDriverControlClient *client, void (*handler)(void *), void *context)
{
    if (!client || !client->control_queue)
        return;
    dispatch_sync(client->control_queue, ^{
        client->remove_last_device_handler = handler;
        client->remove_last_device_context = context;
    });
}

void SoundockDriverControlClientSuspend(SoundockDriverControlClient *client)
{
    if (!client || !client->control_queue)
        return;
    dispatch_sync(client->control_queue, ^{
        client->stopped = true;
        if (client->connection)
        {
            xpc_object_t message = xpc_dictionary_create(NULL, NULL, 0u);
            xpc_dictionary_set_string(message, SOUNDOCK_CONTROL_KEY_COMMAND,
                                      SOUNDOCK_CONTROL_COMMAND_GOODBYE);
            xpc_dictionary_set_uint64(message, SOUNDOCK_CONTROL_KEY_DEVICE, client->device);
            xpc_connection_send_message(client->connection, message);
            xpc_release(message);
        }
        SoundockControlHubDetach(&gDriverControlHub, client, client->device);
        if (client->connection)
        {
            xpc_release(client->connection);
            client->connection = NULL;
        }
        SoundockDriverControlClientClearObserved(client);
        SoundockDriverControlClientRevoke(client);
    });
    dispatch_sync(client->control_queue, ^{});
}

void SoundockDriverControlClientResume(SoundockDriverControlClient *client)
{
    if (!client || !client->control_queue)
        return;
    dispatch_sync(client->control_queue, ^{
        client->stopped = false;
        SoundockDriverControlClientConnect(client);
    });
}

void SoundockDriverControlClientStop(SoundockDriverControlClient *client)
{
    if (client == NULL || client->control_queue == NULL)
    {
        return;
    }
    dispatch_sync(client->control_queue, ^{
        client->stopped = true;
        if (client->connection)
        {
            xpc_object_t message = xpc_dictionary_create(NULL, NULL, 0u);
            xpc_dictionary_set_string(message, SOUNDOCK_CONTROL_KEY_COMMAND,
                                      SOUNDOCK_CONTROL_COMMAND_GOODBYE);
            xpc_dictionary_set_uint64(message, SOUNDOCK_CONTROL_KEY_DEVICE, client->device);
            xpc_connection_send_message(client->connection, message);
            xpc_release(message);
        }
        SoundockControlHubDetach(&gDriverControlHub, client, client->device);
        dispatch_source_cancel(client->retry_timer);
        dispatch_release(client->retry_timer);
        client->retry_timer = NULL;
        dispatch_source_cancel(client->prune_timer);
        dispatch_release(client->prune_timer);
        client->prune_timer = NULL;
        if (client->connection != NULL)
        {
            xpc_release(client->connection);
            client->connection = NULL;
        }
        SoundockDriverControlClientClearObserved(client);
        SoundockDriverControlClientRevoke(client);
    });
    // Drain any hub event queued before detachment.
    dispatch_sync(client->control_queue, ^{});
    dispatch_release(client->control_queue);
    client->control_queue = NULL;
}

void SoundockDriverControlClientDeviceStarted(SoundockDriverControlClient *client)
{
    if (!client->control_queue)
        return;
    dispatch_sync(client->control_queue, ^{
        const uint64_t revision = client->registry.revision;
        const uint32_t pruned = SoundockDriverControlClientPruneDead(client);
        SoundockDriverControlClientClearObserved(client);
        // The HAL lifecycle, not the current roster, determines the run
        // boundary. Clear any active entries left by an older asymmetric stop
        // sequence before the first StartIO of this device run.
        const bool reset = SoundockRegistryResetActive(&client->registry);
        client->device_io_running = true;
        SoundockConsumerSnapshot active = SoundockRegistrySnapshot(&client->registry);
        os_log_info(OS_LOG_DEFAULT,
                    "Soundock device IO started active %u reset %d pruned %u revision %llu",
                    active.count, reset, pruned, active.revision);
        if (revision != active.revision)
        {
            SoundockDriverControlClientRevoke(client);
            SoundockDriverControlClientSendConsumers(client);
        }
    });
}

void SoundockDriverControlClientAdd(SoundockDriverControlClient *client, uint32_t id, int32_t pid)
{
    if (!client->control_queue)
        return;
    dispatch_sync(client->control_queue, ^{
        const uint64_t revision = client->registry.revision;
        const uint32_t pruned = SoundockDriverControlClientPruneDead(client);
        if (SoundockRegistryAdd(&client->registry, id, pid))
        {
            int slot = SoundockRegistryFind(&client->registry, id);
            client->registry.process_start_usec[slot] =
                SoundockDriverProcessStartUsec(pid);
            const SoundockConsumerSnapshot active = SoundockRegistrySnapshot(&client->registry);
            os_log_info(OS_LOG_DEFAULT,
                        "Soundock registered client %u process %d active %u pruned %u revision %llu",
                        id, pid, active.count, pruned, active.revision);
            if (revision != active.revision)
            {
                SoundockDriverControlClientRevoke(client);
                SoundockDriverControlClientSendConsumers(client);
            }
        }
        else if (revision != client->registry.revision)
        {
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
        const uint64_t revision = client->registry.revision;
        const uint32_t pruned = SoundockDriverControlClientPruneDead(client);
        const bool removed = SoundockRegistryRemove(&client->registry, id);
        SoundockConsumerSnapshot active = SoundockRegistrySnapshot(&client->registry);
        os_log_info(OS_LOG_DEFAULT,
                    "Soundock removed client %u result %d active %u pruned %u revision %llu",
                    id, removed, active.count, pruned, active.revision);
        if (revision != active.revision)
        {
            SoundockDriverControlClientRevoke(client);
            SoundockDriverControlClientSendConsumers(client);
        }
    });
}
void SoundockDriverControlClientIO(SoundockDriverControlClient *client, uint32_t id, bool start)
{
    const unsigned action = start ? 1u : 0u; // 1=start, 0=stop; keep unified logs readable.
    if (!client->control_queue)
    {
        os_log_error(OS_LOG_DEFAULT,
                     "Soundock IO action %u client %u ignored: control queue unavailable",
                     action, id);
        return;
    }
    dispatch_sync(client->control_queue, ^{
        const uint64_t revision = client->registry.revision;
        const uint32_t pruned = SoundockDriverControlClientPruneDead(client);
        const bool accepted = SoundockRegistryIO(&client->registry, id, start);
        SoundockConsumerSnapshot active = SoundockRegistrySnapshot(&client->registry);
        os_log_info(OS_LOG_DEFAULT,
                    "Soundock IO action %u client %u result %d active %u pruned %u revision %llu",
                    action, id, accepted, active.count, pruned, active.revision);
        if (!accepted)
        {
            os_log_error(OS_LOG_DEFAULT,
                         "Soundock IO action %u client %u rejected: unknown or unbalanced",
                         action, id);
        }
        if (revision != active.revision)
        {
            SoundockDriverControlClientRevoke(client);
            SoundockDriverControlClientSendConsumers(client);
        }
    });
}

void SoundockDriverControlClientObserveProcessInput(SoundockDriverControlClient *client, uint32_t id)
{
    if (!client || !id)
        return;
    // A fixed-size atomic set avoids allocation and blocking in DoIOOperation.
    // Repeated observations are naturally coalesced until the control queue
    // drains one slot.
    for (unsigned i = 0; i < SOUNDOCK_MAX_CLIENTS; i++)
    {
        uint32_t seen = atomic_load_explicit(&client->observed_process_input[i],
                                             memory_order_relaxed);
        if (seen == id)
            return;
        if (seen == 0u && atomic_compare_exchange_strong_explicit(
                &client->observed_process_input[i], &seen, id,
                memory_order_release, memory_order_relaxed))
            return;
    }
}

void SoundockDriverControlClientDeviceStopped(SoundockDriverControlClient *client, uint32_t id)
{
    if (!client->control_queue)
        return;
    dispatch_sync(client->control_queue, ^{
        const uint32_t pruned = SoundockDriverControlClientPruneDead(client);
        // Balance the callback that caused the device-level transition first,
        // then clear every other active registration at the same lifecycle
        // boundary. This handles HAL's one-StartIO/many-StopIO sequence while
        // retaining identities for a later explicit StartIO or observation.
        const bool stopped_client = SoundockRegistryIO(&client->registry, id, false);
        const bool stopped_device = SoundockRegistryResetActive(&client->registry);
        SoundockDriverControlClientClearObserved(client);
        SoundockConsumerSnapshot active = SoundockRegistrySnapshot(&client->registry);
        client->device_io_running = false;
        os_log_info(OS_LOG_DEFAULT,
                    "Soundock device IO stopped client %u result %d reset %d active %u pruned %u revision %llu",
                    id, stopped_client, stopped_device, active.count, pruned, active.revision);
        // A device stop is a hard route boundary even if the roster was
        // already empty: no old mapping may continue to feed the driver.
        SoundockDriverControlClientRevoke(client);
        SoundockDriverControlClientSendConsumers(client);
    });
}
