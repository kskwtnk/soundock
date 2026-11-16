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
#define SOUNDOCK_DRIVER_CLIENT_SOURCE "../Sources/Driver/SoundockDriverControlClient.c"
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

static void wait_for_mapping(void)
{
    for(unsigned attempt = 0; attempt < 8000; ++attempt)
    {
        __block bool mapped = false;
        dispatch_sync(client.control_queue, ^{
            mapped = client.routes.bank != NULL;
        });
        if(mapped)
            return;
        usleep(1000);
    }
    fprintf(stderr, "Driver mapping was not published.\n");
    exit(1);
}

int main(void)
{
    dispatch_queue_t queue = dispatch_queue_create("soundock.test.helper", DISPATCH_QUEUE_SERIAL);
    dispatch_semaphore_t ready = dispatch_semaphore_create(0);
    const size_t page = (size_t)sysconf(_SC_PAGESIZE);
    const size_t size = (SoundockRouteBankSize(1) + page - 1) & ~(page - 1);
    void *mixed = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_ANON | MAP_SHARED, -1, 0);
    assert(mixed != MAP_FAILED);
    const int32_t test_pid = (int32_t)getpid();
    SoundockConsumerSnapshot snapshot={.revision=2,.generation=7,.count=1,.clients={{100,test_pid,1}}};
    assert(SoundockRouteBankInitialize(mixed,size,snapshot));
    xpc_object_t configuration = xpc_dictionary_create(NULL, NULL, 0);
    xpc_dictionary_set_string(configuration, SOUNDOCK_CONTROL_KEY_COMMAND, SOUNDOCK_CONTROL_COMMAND_CONFIGURE);
    xpc_dictionary_set_uint64(configuration, SOUNDOCK_CONTROL_KEY_VERSION, SOUNDOCK_CONTROL_PROTOCOL_VERSION);
    xpc_dictionary_set_uint64(configuration, SOUNDOCK_CONTROL_KEY_DEVICE, SOUNDOCK_CONTROL_DEFAULT_DEVICE);
    const uint64_t configured_devices[] = {SOUNDOCK_CONTROL_DEFAULT_DEVICE};
    xpc_dictionary_set_data(configuration, SOUNDOCK_CONTROL_KEY_DEVICES,
                            configured_devices, sizeof(configured_devices));
    xpc_dictionary_set_uint64(configuration, SOUNDOCK_CONTROL_KEY_GENERATION, 7);
    xpc_dictionary_set_uint64(configuration, SOUNDOCK_CONTROL_KEY_MAPPED_SIZE, size);
    xpc_object_t mixed_object = xpc_shmem_create(mixed, size);
    xpc_dictionary_set_value(configuration, SOUNDOCK_CONTROL_KEY_ROUTES, mixed_object);
    xpc_dictionary_set_uint64(configuration, SOUNDOCK_CONTROL_KEY_REVISION, 2);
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
                size_t manifest_size = 0u;
                const uint64_t *manifest = xpc_dictionary_get_data(
                    message, SOUNDOCK_CONTROL_KEY_DEVICES, &manifest_size);
                assert(manifest && (manifest_size == sizeof(uint64_t) ||
                                    manifest_size == 2u * sizeof(uint64_t)));
                uint64_t device = 0u;
                memcpy(&device, manifest, sizeof(device));
                assert(device == SOUNDOCK_CONTROL_DEFAULT_DEVICE);
                xpc_connection_send_message(peer, configuration);
                xpc_connection_send_barrier(peer, ^{
                    dispatch_semaphore_signal(ready);
                });
            }
        });
        xpc_connection_activate(peer);
    });
    xpc_connection_activate(listener);
    test_endpoint = xpc_endpoint_create(listener);
    SoundockDriverControlClient invalid_client = {0};
    const uint64_t unsorted[] = {2u, 1u};
    const uint64_t missing[] = {1u, 3u};
    assert(!SoundockDriverControlClientStartWithManifest(&invalid_client, 1u, unsorted, 2u));
    assert(!SoundockDriverControlClientStartWithManifest(&invalid_client, 2u, missing, 2u));
    const uint64_t default_device = SOUNDOCK_CONTROL_DEFAULT_DEVICE;
    assert(SoundockDriverControlClientStartWithManifest(&client, default_device, &default_device, 1u));
    SoundockDriverControlClientAdd(&client,100,test_pid);
    SoundockDriverControlClientIO(&client,100,true);
    wait_for(ready);
    wait_for_mapping();
    assert(atomic_load(&lookups) >= 2);
    assert(atomic_load(&lookup_flags) == XPC_CONNECTION_MACH_SERVICE_PRIVILEGED);

    float source[4] = {0.25f, -0.25f, 0.5f, -0.5f};
    float destination[4] = {0};
    SoundockRouteCycleCache cache;
    SoundockRouteCycleCacheInit(&cache);
    assert(SoundockRingWrite(SoundockRouteRing(mixed,0), SoundockRouteStride(), 7, source, 2).frames == 2);
    assert(SoundockRouteReadCommonCycle(&client.routes,&cache,100,1,destination,2) == 2);
    assert(memcmp(source, destination, sizeof(source)) == 0);

    // A helper interruption must revoke immediately, then establish a fresh
    // connection. Queue barriers make this deterministic without audio sleeps.
    dispatch_sync(client.control_queue, ^{
        SoundockDriverControlClientHandleEvent(&client, (xpc_object_t)XPC_ERROR_CONNECTION_INTERRUPTED);
    });
    memset(destination, 0x7f, sizeof(destination));
    assert(SoundockRouteReadCommonCycle(&client.routes,&cache,100,1,destination,2) == 0);
    assert(destination[0] == 0 && destination[3] == 0);
    wait_for(ready);
    wait_for_mapping();
    assert(SoundockRingWrite(SoundockRouteRing(mixed,0), SoundockRouteStride(), 7, source, 2).frames == 2);
    assert(SoundockRouteReadCommonCycle(&client.routes,&cache,100,2,destination,2) == 2);

    // A configuration for a different device must close the endpoint.
    dispatch_sync(client.control_queue, ^{
        xpc_object_t invalid = xpc_dictionary_create(NULL, NULL, 0);
        xpc_dictionary_set_uint64(invalid,SOUNDOCK_CONTROL_KEY_VERSION,SOUNDOCK_CONTROL_PROTOCOL_VERSION);
        xpc_dictionary_set_uint64(invalid,SOUNDOCK_CONTROL_KEY_DEVICE,2u);
        xpc_dictionary_set_uint64(invalid,SOUNDOCK_CONTROL_KEY_REVISION,2);
        SoundockDriverControlClientConfigure(&client, invalid);
        xpc_release(invalid);
    });
    assert(SoundockRouteReadCommonCycle(&client.routes,&cache,100,2,destination,2) == 0);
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
    assert(SoundockRouteReadCommonCycle(&client.routes,&cache,100,3,destination,2) == 0);
    // Stop must drain queued XPC events before the owner frees the client,
    // including immediately after a topology update.
    for (unsigned i = 0u; i < 100u; ++i)
    {
        SoundockDriverControlClient *temporary = calloc(1u, sizeof(*temporary));
        assert(temporary && SoundockDriverControlClientStartWithManifest(temporary, default_device, &default_device, 1u));
        const uint64_t expanded[] = {1u, 2u};
        assert(SoundockDriverControlClientUpdateManifest(temporary, expanded, 2u));
        SoundockDriverControlClientStop(temporary);
        free(temporary);
    }
    puts("Driver control retry, mapping, revoke and stop tests passed");
    return 0;
}
