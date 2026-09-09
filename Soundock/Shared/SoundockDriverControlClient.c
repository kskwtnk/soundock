#include "SoundockDriverControlClient.h"

#include "SoundockControlProtocol.h"

#include <dispatch/dispatch.h>
#include <errno.h>
#include <libproc.h>
#include <os/log.h>
#include <signal.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/proc_info.h>

static void SoundockDriverControlClientConnect(SoundockDriverControlClient *client);
static void SoundockDriverControlClientSendConsumers(SoundockDriverControlClient *client);
static uint32_t SoundockDriverControlClientDrainObserved(SoundockDriverControlClient *client);
static void SoundockDriverControlClientDrainIODiagnostics(SoundockDriverControlClient *client);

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
    SoundockDriverControlClientDrainIODiagnostics(client);
    const uint32_t pruned = SoundockDriverControlClientPruneDead(client);
    const uint32_t observed = SoundockDriverControlClientDrainObserved(client);
    if (!pruned && !observed)
        return;
    SoundockDriverControlClientRevoke(client);
    SoundockDriverControlClientSendConsumers(client);
}

static void SoundockDriverControlClientResetIODiagnostics(
    SoundockDriverControlClient *client)
{
    for (unsigned i = 0; i < SOUNDOCK_IO_DIAGNOSTIC_SLOTS; ++i)
    {
        SoundockIODiagnosticSlot *slot = &client->io_diagnostics[i];
        atomic_store_explicit(&slot->main_buffer, (uintptr_t)0u, memory_order_relaxed);
        atomic_store_explicit(&slot->secondary_buffer, (uintptr_t)0u, memory_order_relaxed);
        atomic_store_explicit(&slot->frame_count, 0u, memory_order_relaxed);
        atomic_store_explicit(&slot->call_count, 0u, memory_order_relaxed);
        slot->logged_call_count = 0u;
        atomic_store_explicit(&slot->key, 0u, memory_order_release);
    }
    atomic_store_explicit(&client->dropped_io_diagnostics, 0u, memory_order_relaxed);
}

static void SoundockDriverControlClientDrainIODiagnostics(
    SoundockDriverControlClient *client)
{
    for (unsigned i = 0; i < SOUNDOCK_IO_DIAGNOSTIC_SLOTS; ++i)
    {
        SoundockIODiagnosticSlot *slot = &client->io_diagnostics[i];
        const uint64_t key = atomic_load_explicit(&slot->key, memory_order_acquire);
        const uint64_t total = atomic_load_explicit(&slot->call_count, memory_order_acquire);
        if (key == 0u || total == slot->logged_call_count)
            continue;
        const uint64_t calls = total - slot->logged_call_count;
        slot->logged_call_count = total;
        const uint32_t operation_id = (uint32_t)(key >> 32u);
        const uint32_t client_id = (uint32_t)key;
        const uintptr_t main_buffer = atomic_load_explicit(
            &slot->main_buffer, memory_order_relaxed);
        const uintptr_t secondary_buffer = atomic_load_explicit(
            &slot->secondary_buffer, memory_order_relaxed);
        const uint32_t frame_count = atomic_load_explicit(
            &slot->frame_count, memory_order_relaxed);
        os_log_info(OS_LOG_DEFAULT,
                    "Soundock IO diagnostic operation 0x%x client %u main 0x%llx "
                    "secondary 0x%llx frames %u calls %llu total %llu",
                    operation_id, client_id, (unsigned long long)main_buffer,
                    (unsigned long long)secondary_buffer, frame_count, calls, total);
    }
    const uint64_t dropped = atomic_exchange_explicit(
        &client->dropped_io_diagnostics, 0u, memory_order_acq_rel);
    if (dropped != 0u)
        os_log_error(OS_LOG_DEFAULT,
                     "Soundock IO diagnostic dropped observations %llu", dropped);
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
    xpc_dictionary_set_data(message, SOUNDOCK_CONTROL_KEY_CONSUMERS, &snapshot, sizeof(snapshot));
    xpc_connection_send_message(client->connection, message);
    xpc_release(message);
}

static bool SoundockDriverControlClientActiveSnapshotEqual(
    const SoundockConsumerSnapshot *a, const SoundockConsumerSnapshot *b)
{
    return a->count == b->count &&
           memcmp(a->clients, b->clients, sizeof(a->clients)) == 0;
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
    for (unsigned i = 0; i < SOUNDOCK_MAX_CLIENTS; i++)
        atomic_init(&client->observed_process_input[i], 0u);
    for (unsigned i = 0; i < SOUNDOCK_IO_DIAGNOSTIC_SLOTS; ++i)
    {
        atomic_init(&client->io_diagnostics[i].key, 0u);
        atomic_init(&client->io_diagnostics[i].main_buffer, (uintptr_t)0u);
        atomic_init(&client->io_diagnostics[i].secondary_buffer, (uintptr_t)0u);
        atomic_init(&client->io_diagnostics[i].frame_count, 0u);
        atomic_init(&client->io_diagnostics[i].call_count, 0u);
    }
    atomic_init(&client->dropped_io_diagnostics, 0u);
    SoundockRouteViewInit(&client->routes);
    client->registry.revision = 1;
    client->retry_delay_seconds = 1u;
    client->control_queue =
        dispatch_queue_create("com.kskwtnk.soundock.driver-control-client", DISPATCH_QUEUE_SERIAL);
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

void SoundockDriverControlClientStop(SoundockDriverControlClient *client)
{
    if (client == NULL || client->control_queue == NULL)
    {
        return;
    }
    dispatch_sync(client->control_queue, ^{
        client->stopped = true;
        SoundockDriverControlClientDrainIODiagnostics(client);
        dispatch_source_cancel(client->retry_timer);
        dispatch_release(client->retry_timer);
        client->retry_timer = NULL;
        dispatch_source_cancel(client->prune_timer);
        dispatch_release(client->prune_timer);
        client->prune_timer = NULL;
        if (client->connection != NULL)
        {
            xpc_connection_cancel(client->connection);
            xpc_release(client->connection);
            client->connection = NULL;
        }
        SoundockDriverControlClientClearObserved(client);
        SoundockDriverControlClientRevoke(client);
    });
    dispatch_release(client->control_queue);
    client->control_queue = NULL;
}

void SoundockDriverControlClientDeviceStarted(SoundockDriverControlClient *client)
{
    if (!client->control_queue)
        return;
    dispatch_sync(client->control_queue, ^{
        const uint32_t pruned = SoundockDriverControlClientPruneDead(client);
        SoundockDriverControlClientClearObserved(client);
        SoundockDriverControlClientResetIODiagnostics(client);
        // The HAL lifecycle, not the current roster, determines the run
        // boundary. Clear any active entries left by an older asymmetric stop
        // sequence before the first StartIO of this device run.
        const bool reset = SoundockRegistryDeviceStarted(&client->registry);
        client->device_io_running = true;
        SoundockConsumerSnapshot active = SoundockRegistrySnapshot(&client->registry);
        os_log_info(OS_LOG_DEFAULT,
                    "Soundock device IO started active %u reset %d pruned %u revision %llu",
                    active.count, reset, pruned, active.revision);
        if (reset || pruned)
        {
            SoundockDriverControlClientRevoke(client);
            SoundockDriverControlClientSendConsumers(client);
        }
    });
}

void SoundockDriverControlClientAdd(SoundockDriverControlClient *client, uint32_t id, int32_t pid,
                                    const char *bundle)
{
    if (!client->control_queue)
        return;
    dispatch_sync(client->control_queue, ^{
        const uint32_t pruned = SoundockDriverControlClientPruneDead(client);
        const SoundockConsumerSnapshot before = SoundockRegistrySnapshot(&client->registry);
        if (SoundockRegistryAdd(&client->registry, id, pid))
        {
            int slot = SoundockRegistryFind(&client->registry, id);
            client->registry.process_start_usec[slot] =
                SoundockDriverProcessStartUsec(pid);
            if (bundle)
                strlcpy(client->registry.bundle_ids[slot], bundle,
                        sizeof(client->registry.bundle_ids[slot]));
            const SoundockConsumerSnapshot active = SoundockRegistrySnapshot(&client->registry);
            os_log_info(OS_LOG_DEFAULT,
                        "Soundock registered client %u process %d active %u pruned %u revision %llu",
                        id, pid, active.count, pruned, active.revision);
            if (pruned || !SoundockDriverControlClientActiveSnapshotEqual(&before, &active))
            {
                SoundockDriverControlClientRevoke(client);
                SoundockDriverControlClientSendConsumers(client);
            }
        }
        else if (pruned)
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
        const uint32_t pruned = SoundockDriverControlClientPruneDead(client);
        const SoundockConsumerSnapshot before = SoundockRegistrySnapshot(&client->registry);
        const bool removed = SoundockRegistryRemove(&client->registry, id);
        SoundockConsumerSnapshot active = SoundockRegistrySnapshot(&client->registry);
        os_log_info(OS_LOG_DEFAULT,
                    "Soundock removed client %u result %d active %u pruned %u revision %llu",
                    id, removed, active.count, pruned, active.revision);
        if (pruned || (removed &&
                       !SoundockDriverControlClientActiveSnapshotEqual(&before, &active)))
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
        const uint32_t pruned = SoundockDriverControlClientPruneDead(client);
        const uint64_t before_revision = client->registry.revision;
        const bool accepted = SoundockRegistryIO(&client->registry, id, start);
        const bool changed = accepted && client->registry.revision != before_revision;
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
        if (changed || pruned)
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

void SoundockDriverControlClientRecordIO(
    SoundockDriverControlClient *client, uint32_t operation_id, uint32_t client_id,
    const void *main_buffer, const void *secondary_buffer, uint32_t frame_count)
{
    if (client == NULL || operation_id == 0u)
        return;
    const uint64_t key = ((uint64_t)operation_id << 32u) | client_id;
    const uint32_t start = (operation_id ^ (client_id * UINT32_C(16777619))) %
                           SOUNDOCK_IO_DIAGNOSTIC_SLOTS;
    for (unsigned probe = 0; probe < SOUNDOCK_IO_DIAGNOSTIC_SLOTS; ++probe)
    {
        SoundockIODiagnosticSlot *slot =
            &client->io_diagnostics[(start + probe) % SOUNDOCK_IO_DIAGNOSTIC_SLOTS];
        uint64_t found = atomic_load_explicit(&slot->key, memory_order_relaxed);
        if (found != key)
        {
            if (found != 0u || !atomic_compare_exchange_strong_explicit(
                    &slot->key, &found, key, memory_order_acq_rel, memory_order_relaxed))
                continue;
        }
        atomic_store_explicit(
            &slot->main_buffer, (uintptr_t)main_buffer, memory_order_relaxed);
        atomic_store_explicit(
            &slot->secondary_buffer, (uintptr_t)secondary_buffer, memory_order_relaxed);
        atomic_store_explicit(&slot->frame_count, frame_count, memory_order_relaxed);
        (void)atomic_fetch_add_explicit(&slot->call_count, 1u, memory_order_release);
        return;
    }
    (void)atomic_fetch_add_explicit(
        &client->dropped_io_diagnostics, 1u, memory_order_relaxed);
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
        const bool stopped_device = SoundockRegistryDeviceStopped(&client->registry);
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
