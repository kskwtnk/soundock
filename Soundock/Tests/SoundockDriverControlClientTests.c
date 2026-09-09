// Exercise the real driver client and xpc_shmem mappings without loading a HAL
// driver or modifying launchd. Only the service lookup is redirected to a local
// anonymous XPC listener; the first lookup deliberately names an absent service.
#include <assert.h>
#include <dispatch/dispatch.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <xpc/xpc.h>
#include "SoundockControlProtocol.h"
#include "SoundockDriverControlClient.h"

static xpc_endpoint_t test_endpoint;
static _Atomic(unsigned) lookups;
static _Atomic(uint64_t) lookup_flags;
static xpc_connection_t TestCreateConnection(const char *name, dispatch_queue_t queue, uint64_t flags)
{
    assert(strcmp(name, SOUNDOCK_CONTROL_SERVICE_NAME) == 0);
    atomic_store(&lookup_flags, flags);
    if(atomic_fetch_add(&lookups, 1) == 0)
    {
        return xpc_connection_create_mach_service(
            "com.kskwtnk.soundock.tests.absent-service", queue, flags);
    }
    xpc_connection_t connection = xpc_connection_create_from_endpoint(test_endpoint);
    xpc_connection_set_target_queue(connection, queue);
    return connection;
}

#define xpc_connection_create_mach_service TestCreateConnection
#ifndef SOUNDOCK_DRIVER_CLIENT_SOURCE
#define SOUNDOCK_DRIVER_CLIENT_SOURCE "../Shared/SoundockDriverControlClient.c"
#endif
#include SOUNDOCK_DRIVER_CLIENT_SOURCE
#undef xpc_connection_create_mach_service

static SoundockDriverControlClient client;

static void wait_for(dispatch_semaphore_t signal)
{
    if(dispatch_semaphore_wait(signal, dispatch_time(DISPATCH_TIME_NOW, 8 * NSEC_PER_SEC)))
    {
        fprintf(stderr, "Driver did not recover: lookups=%u, input_mapping=%s\n",
            atomic_load(&lookups),
            client.routes.bank == NULL ? "absent" : "published");
        exit(1);
    }
}

int main(void)
{
    dispatch_queue_t queue = dispatch_queue_create("soundock.test.helper", DISPATCH_QUEUE_SERIAL);
    dispatch_semaphore_t ready = dispatch_semaphore_create(0);
    const size_t page = (size_t)sysconf(_SC_PAGESIZE);
    const size_t size = (SoundockRouteBankSize(1) + page - 1) & ~(page - 1);
    void *system = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_ANON | MAP_SHARED, -1, 0);
    void *mixed = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_ANON | MAP_SHARED, -1, 0);
    assert(system != MAP_FAILED && mixed != MAP_FAILED);
    const int32_t test_pid = (int32_t)getpid();
    SoundockConsumerSnapshot snapshot={.revision=3,.generation=7,.count=1,.clients={{100,test_pid,1}}};
    assert(SoundockRouteBankInitialize(mixed,size,snapshot));
    xpc_object_t configuration = xpc_dictionary_create(NULL, NULL, 0);
    xpc_dictionary_set_string(configuration, SOUNDOCK_CONTROL_KEY_COMMAND, SOUNDOCK_CONTROL_COMMAND_CONFIGURE);
    xpc_dictionary_set_uint64(configuration, SOUNDOCK_CONTROL_KEY_VERSION, SOUNDOCK_CONTROL_PROTOCOL_VERSION);
    xpc_dictionary_set_uint64(configuration, SOUNDOCK_CONTROL_KEY_GENERATION, 7);
    xpc_dictionary_set_uint64(configuration, SOUNDOCK_CONTROL_KEY_MAPPED_SIZE, size);
    xpc_object_t system_object = xpc_shmem_create(system, size);
    xpc_object_t mixed_object = xpc_shmem_create(mixed, size);
    xpc_dictionary_set_value(configuration, SOUNDOCK_CONTROL_KEY_ROUTES, mixed_object);
    xpc_dictionary_set_uint64(configuration, SOUNDOCK_CONTROL_KEY_REVISION, 3);
    xpc_release(system_object);
    xpc_release(mixed_object);

    xpc_connection_t listener = xpc_connection_create(NULL, queue);
    xpc_connection_set_event_handler(listener, ^(xpc_object_t event) {
        if(xpc_get_type(event) != XPC_TYPE_CONNECTION) { return; }
        xpc_connection_t peer = (xpc_connection_t)event;
        xpc_connection_set_target_queue(peer, queue);
        xpc_connection_set_event_handler(peer, ^(xpc_object_t message) {
            if(xpc_get_type(message) != XPC_TYPE_DICTIONARY) { return; }
            const char *command = xpc_dictionary_get_string(message, SOUNDOCK_CONTROL_KEY_COMMAND);
            if(command && strcmp(command, SOUNDOCK_CONTROL_COMMAND_HELLO) == 0)
            {
                xpc_connection_send_message(peer, configuration);
            }
            else if(command && strcmp(command, SOUNDOCK_CONTROL_COMMAND_DRIVER_READY) == 0)
            {
                assert(xpc_dictionary_get_uint64(message, SOUNDOCK_CONTROL_KEY_GENERATION) == 7);
                dispatch_semaphore_signal(ready);
            }
        });
        xpc_connection_activate(peer);
    });
    xpc_connection_activate(listener);
    test_endpoint = xpc_endpoint_create(listener);
    assert(SoundockDriverControlClientStart(&client));
    SoundockDriverControlClientAdd(&client,100,test_pid,"test.consumer");
    SoundockDriverControlClientIO(&client,100,true);
    wait_for(ready);
    assert(atomic_load(&lookups) >= 2);
    assert(atomic_load(&lookup_flags) == XPC_CONNECTION_MACH_SERVICE_PRIVILEGED);

    int main_buffer = 1;
    int secondary_buffer = 2;
    SoundockDriverControlClientRecordIO(
        &client, 0x1234u, 100u, &main_buffer, &secondary_buffer, 256u);
    SoundockDriverControlClientRecordIO(
        &client, 0x1234u, 100u, &main_buffer, &secondary_buffer, 512u);
    const uint64_t diagnostic_key = (UINT64_C(0x1234) << 32u) | UINT64_C(100);
    SoundockIODiagnosticSlot *diagnostic = NULL;
    for (unsigned i = 0; i < SOUNDOCK_IO_DIAGNOSTIC_SLOTS; ++i)
        if (atomic_load(&client.io_diagnostics[i].key) == diagnostic_key)
            diagnostic = &client.io_diagnostics[i];
    assert(diagnostic != NULL);
    assert(atomic_load(&diagnostic->main_buffer) == (uintptr_t)&main_buffer);
    assert(atomic_load(&diagnostic->secondary_buffer) == (uintptr_t)&secondary_buffer);
    assert(atomic_load(&diagnostic->frame_count) == 512u);
    assert(atomic_load(&diagnostic->call_count) == 2u);

    float source[4] = {0.25f, -0.25f, 0.5f, -0.5f};
    float destination[4] = {0};
    assert(SoundockRingWrite(SoundockRouteRing(mixed,0), SoundockRouteStride(), 7, source, 2).frames == 2);
    assert(SoundockRouteRead(&client.routes,100,destination,2) == 2);
    assert(memcmp(source, destination, sizeof(source)) == 0);

    // A helper interruption must revoke immediately, then establish a fresh
    // connection. Queue barriers make this deterministic without audio sleeps.
    dispatch_sync(client.control_queue, ^{
        SoundockDriverControlClientHandleEvent(&client, (xpc_object_t)XPC_ERROR_CONNECTION_INTERRUPTED);
    });
    memset(destination, 0x7f, sizeof(destination));
    assert(SoundockRouteRead(&client.routes,100,destination,2) == 0);
    assert(destination[0] == 0 && destination[3] == 0);
    wait_for(ready);
    assert(SoundockRingWrite(SoundockRouteRing(mixed,0), SoundockRouteStride(), 7, source, 2).frames == 2);
    assert(SoundockRouteRead(&client.routes,100,destination,2) == 2);

    // Invalid configuration must close the endpoint, never acknowledge ready.
    dispatch_sync(client.control_queue, ^{
        xpc_object_t invalid = xpc_dictionary_create(NULL, NULL, 0);
        xpc_dictionary_set_uint64(invalid,SOUNDOCK_CONTROL_KEY_REVISION,3);
        SoundockDriverControlClientConfigure(&client, invalid);
        xpc_release(invalid);
    });
    assert(SoundockRouteRead(&client.routes,100,destination,2) == 0);
    assert(destination[0] == 0 && destination[3] == 0);

    // Stop during a scheduled retry must leave the endpoint closed.
    dispatch_sync(client.control_queue, ^{
        SoundockDriverControlClientHandleEvent(&client, (xpc_object_t)XPC_ERROR_CONNECTION_INVALID);
    });
    SoundockDriverControlClientStop(&client);
    unsigned stopped_lookups = atomic_load(&lookups);
    dispatch_semaphore_t settled = dispatch_semaphore_create(0);
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 2 * NSEC_PER_SEC), queue, ^{
        dispatch_semaphore_signal(settled);
    });
    wait_for(settled);
    assert(atomic_load(&lookups) == stopped_lookups);
    assert(SoundockRouteRead(&client.routes,100,destination,2) == 0);
    puts("Driver control retry, mapping, acknowledgement, revoke and stop tests passed");
    return 0;
}
