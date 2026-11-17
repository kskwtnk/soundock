#include "SoundockRoutes.h"
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
static SoundockRouteBank *make_bank(SoundockConsumerSnapshot s)
{
    void *b = NULL;
    assert(!posix_memalign(&b, 128, SoundockRouteBankSize(s.count)));
    assert(SoundockRouteBankInitialize(b, SoundockRouteBankSize(s.count), s));
    return b;
}
static void registry(void)
{
    SoundockClientRegistry r = {.revision = 1};
    assert(SoundockRegistrySnapshot(&r).count == 0);
    assert(!SoundockRegistryRemove(&r, 99));
    assert(!SoundockRegistryAdd(&r, 0, 10));
    assert(SoundockRegistryAdd(&r, 100, 500));
    assert(SoundockRegistrySnapshot(&r).count == 0);
    assert(r.revision == 1);
    assert(SoundockRegistryIO(&r, 100, true));
    assert(SoundockRegistrySnapshot(&r).count == 1);
    const uint64_t active_revision = r.revision;
    assert(SoundockRegistryAdd(&r, 101, 500));
    assert(r.revision == active_revision);
    assert(SoundockRegistryAdd(&r, 102, 502));
    assert(SoundockRegistryRemove(&r, 102));
    assert(r.revision == active_revision);
    assert(SoundockRegistryIO(&r, 100, true));
    assert(SoundockRegistryIO(&r, 100, false));
    assert(r.revision == active_revision);
    assert(SoundockRegistryIO(&r, 101, true));
    SoundockConsumerSnapshot s = SoundockRegistrySnapshot(&r);
    assert(s.count == 2 && s.clients[0].pid == s.clients[1].pid);
    uint64_t old = s.clients[0].incarnation, revision = s.revision;
    assert(SoundockRegistryRemove(&r, 100));
    assert(!SoundockRegistryRemove(&r, 100));
    assert(SoundockRegistryAdd(&r, 100, 501));
    assert(SoundockRegistryIO(&r, 100, true));
    s = SoundockRegistrySnapshot(&r);
    assert(s.clients[0].incarnation != old && s.revision > revision);
    assert(SoundockRegistryIO(&r, 100, false));
    const uint64_t stopped_revision = r.revision;
    assert(SoundockRegistryIO(&r, 100, false));
    assert(r.revision == stopped_revision);
    assert(!SoundockRegistryIO(&r, 999, false));

    // A real HAL may add a second IOProc while device IO is already running
    // without issuing a second StartIO. ProcessInput observation must make that
    // client active, while a later StartIO remains idempotent and StopIO
    // balances it once.
    SoundockClientRegistry observed = {.revision = 1};
    assert(SoundockRegistryAdd(&observed, 200, 700));
    assert(SoundockRegistryIO(&observed, 200, true));
    assert(SoundockRegistryAdd(&observed, 201, 701));
    assert(SoundockRegistryObserveInputClient(&observed, 201));
    assert(SoundockRegistrySnapshot(&observed).count == 2);
    // The observed HAL sequence omits StartIO and sends StopIO directly.
    assert(SoundockRegistryIO(&observed, 201, false));
    assert(SoundockRegistrySnapshot(&observed).count == 1);

    // HAL can register all IOProcs before the single StartIO for the device.
    // Registration alone is not evidence that an IOProc is consuming input:
    // only the explicit StartIO or a ProcessInput observation activates it.
    SoundockClientRegistry pending = {.revision = 1};
    assert(SoundockRegistryAdd(&pending, 300, 800));
    assert(SoundockRegistryAdd(&pending, 301, 801));
    assert(SoundockRegistryAdd(&pending, 304, 804)); // registered, never consuming
    assert(SoundockRegistrySnapshot(&pending).count == 0);
    assert(SoundockRegistryIO(&pending, 300, true));
    assert(SoundockRegistrySnapshot(&pending).count == 1);
    assert(SoundockRegistryObserveInputClient(&pending, 301));
    assert(SoundockRegistrySnapshot(&pending).count == 2);
    // A later StartIO for the observed client is the same activation.
    const uint64_t observed_revision = pending.revision;
    assert(SoundockRegistryIO(&pending, 301, true));
    assert(pending.revision == observed_revision);
    assert(SoundockRegistryIO(&pending, 301, false));
    assert(SoundockRegistrySnapshot(&pending).count == 1);

    // A device-level stop is the lifecycle boundary for HAL's asymmetric
    // StartIO/StopIO callbacks. Keep identities for explicit restart, but do
    // not retain active state from the previous device run.
    assert(SoundockRegistryResetActive(&pending));
    assert(SoundockRegistrySnapshot(&pending).count == 0);
    assert(SoundockRegistryAdd(&pending, 302, 802));
    assert(SoundockRegistryAdd(&pending, 303, 803));
    assert(SoundockRegistryIO(&pending, 302, true));
    assert(SoundockRegistrySnapshot(&pending).count == 1);
    assert(SoundockRegistryObserveInputClient(&pending, 303));
    s = SoundockRegistrySnapshot(&pending);
    assert(s.count == 2);
    for (unsigned i = 0; i < s.count; i++)
        assert(s.clients[i].client_id == 302 || s.clients[i].client_id == 303);

    // If a previous HAL run lost its final StopIO, DeviceStarted must clear
    // its active state. An explicit StartIO for the old identity remains
    // valid if HAL reuses it without AddDeviceClient.
    SoundockClientRegistry recovered = {.revision = 1};
    assert(SoundockRegistryAdd(&recovered, 400, 900));
    assert(SoundockRegistryIO(&recovered, 400, true));
    assert(SoundockRegistryResetActive(&recovered));
    assert(SoundockRegistrySnapshot(&recovered).count == 0);
    assert(SoundockRegistryAdd(&recovered, 401, 901));
    assert(SoundockRegistryIO(&recovered, 400, true));
    assert(SoundockRegistrySnapshot(&recovered).count == 1);

    for (unsigned i = 2; i < SOUNDOCK_MAX_CLIENTS; i++)
        assert(SoundockRegistryAdd(&r, 100 + i, 500 + i));
    assert(!SoundockRegistryAdd(&r, 900, 900));
}
static void routing(void)
{
    {
    SoundockConsumerSnapshot s = {
        .revision = 1,
        .generation = 8,
        .count = 4,
        .clients = {{100, 10, 1}, {101, 20, 2}, {102, 30, 3}, {103, 10, 4}}};
    SoundockRouteBank *bank = make_bank(s);
    SoundockRouteView v;
    SoundockRouteViewInit(&v);
    v.bank = bank;
    v.size = SoundockRouteBankSize(s.count);
    SoundockRouteOpen(&v);
    SoundockRouteCycleCache cache;
    SoundockRouteCycleCacheInit(&cache);
    const float mixed[4] = {0.25f, -0.5f, 0.75f, -0.25f};
    assert(SoundockRouteWriteCommon(&v, 8, mixed, 2) == 2);
    for (unsigned i = 0; i < s.count; i++)
    {
        float output[6];
        memset(output, 0x7f, sizeof(output));
        assert(SoundockRouteReadCommonCycle(&v, &cache, s.clients[i].client_id, 1u, output, 3) == 3);
        assert(memcmp(output, mixed, sizeof(mixed)) == 0);
        assert(output[4] == 0.0f && output[5] == 0.0f);
    }
    float tone[2] = {0.25f, 0.5f}, out[2];
    assert(SoundockRouteWriteCommon(&v, 8, tone, 1) == 1);
    assert(SoundockRouteReadCommonCycle(&v, &cache, 100, 2u, out, 1) == 1);
    assert(SoundockRouteReadCommonCycle(&v, &cache, 103, 2u, out, 1) == 1);
    assert(SoundockRouteWriteCommon(&v, 7, tone, 1) == 0);
    assert(SoundockRouteReadCommonCycle(&v, &cache, 999, 3u, out, 1) == 0 && out[0] == 0 && out[1] == 0);
    assert(SoundockRouteWriteCommon(&v, 8, tone, 1) == 1);
    atomic_store(&bank->valid, 0);
    assert(SoundockRouteReadCommonCycle(&v, &cache, 100, 2u, out, 1) == 0 && out[0] == 0);
    SoundockRouteClose(&v);
    free(bank);
    s.generation = 9;
    v.bank = make_bank(s);
    SoundockRouteOpen(&v);
    assert(SoundockRouteReadCommonCycle(&v, &cache, 100, 4u, out, 1) == 1 && out[0] == 0);
    float *full=calloc(SOUNDOCK_ROUTE_FRAMES*2,sizeof(float));assert(full);
    assert(SoundockRouteWriteCommon(&v,9,full,SOUNDOCK_ROUTE_FRAMES)==SOUNDOCK_ROUTE_FRAMES);
    assert(SoundockRouteWriteCommon(&v,9,tone,1)==0);
    assert(SoundockRouteReadCommonCycle(&v,&cache,101,5u,out,1)==1&&out[0]==0);free(full);
    assert(!SoundockRouteBankValidate(v.bank,v.size,8));
    v.bank->abi=2;assert(!SoundockRouteBankValidate(v.bank,v.size,9));v.bank->abi=3;
    SoundockRouteClose(&v);
    free(v.bank);
    s.count = 0;
    bank = make_bank(s);
    assert(SoundockRouteBankValidate(bank, SoundockRouteBankSize(0), 9));
    free(bank);
    }
    {
    enum { block_frames = 512, callbacks = SOUNDOCK_ROUTE_FRAMES / block_frames + 4u };
    const SoundockConsumerSnapshot snapshot = {
        .revision = 1,
        .generation = 20,
        .count = 2,
        .clients = {{200, 10, 1}, {201, 20, 2}}};

    // The production common-mix read consumes ring zero once per IO cycle and
    // copies the same block to every client callback in that cycle.
    SoundockRouteView common;
    SoundockRouteCycleCache cache;
    SoundockRouteViewInit(&common);
    SoundockRouteCycleCacheInit(&cache);
    common.bank = make_bank(snapshot);
    common.size = SoundockRouteBankSize(snapshot.count);
    SoundockRouteOpen(&common);
    // Cross a whole ring capacity: unused ABI-v3 rings must never stall the
    // canonical writer while both clients share one continuous timeline.
    for (unsigned callback = 0; callback < callbacks; ++callback)
    {
        float input[block_frames * 2];
        float first[block_frames * 2];
        float second[block_frames * 2];
        for (unsigned sample = 0; sample < block_frames * 2u; ++sample)
            input[sample] = (float)callback;
        assert(SoundockRouteWriteCommon(&common, 20, input, block_frames) == block_frames);
        assert(SoundockRouteReadCommonCycle(
                   &common, &cache, 200u, callback, first, block_frames) == block_frames);
        assert(SoundockRouteReadCommonCycle(
                   &common, &cache, 201u, callback, second, block_frames) == block_frames);
        for (unsigned sample = 0; sample < block_frames * 2u; ++sample)
        {
            assert(first[sample] == (float)callback);
            assert(second[sample] == (float)callback);
        }
    }
    SoundockRouteCycleCacheReset(&cache);
    float restarted_input[block_frames * 2];
    float restarted_output[block_frames * 2];
    for (unsigned sample = 0; sample < block_frames * 2u; ++sample)
        restarted_input[sample] = 6.0f;
    assert(SoundockRouteWriteCommon(&common, 20, restarted_input, block_frames) == block_frames);
    // A device restart may reuse a cycle counter; the cache epoch must prevent stale PCM.
    assert(SoundockRouteReadCommonCycle(
               &common, &cache, 200u, callbacks - 1u, restarted_output, block_frames) == block_frames);
    for (unsigned sample = 0; sample < block_frames * 2u; ++sample)
        assert(restarted_output[sample] == 6.0f);
    SoundockRouteClose(&common);
    free(common.bank);
    }
}

static void split_cycle(void)
{
    enum { block = 512, head = 460, tail = 52 };
    const SoundockConsumerSnapshot snapshot = {
        .revision = 1, .generation = 30, .count = 2,
        .clients = {{200, 10, 1}, {201, 20, 2}}};
    SoundockRouteView view;
    SoundockRouteCycleCache cache;
    SoundockRouteViewInit(&view);
    SoundockRouteCycleCacheInit(&cache);
    view.bank = make_bank(snapshot);
    view.size = SoundockRouteBankSize(snapshot.count);
    SoundockRouteOpen(&view);
    SoundockRingHeader *ring = SoundockRouteRing(view.bank, 0u);
    float input[block * 4], first[block * 2], second[block * 2];
    for (unsigned i = 0; i < block * 4u; ++i)
        input[i] = (float)(i + 1u);
    assert(SoundockRouteWriteCommon(&view, 30, input, block * 2) == block * 2);

    // Reentrant attempts fail closed without consuming PCM or client offsets.
    atomic_store(&cache.busy, true);
    assert(SoundockRouteReadCommonCycle(&view, &cache, 200, 1, first, head) == 0);
    assert(first[0] == 0 && atomic_load(&ring->consumer.read_frame_index) == 0);
    atomic_store(&cache.busy, false);
    atomic_store(&view.readers[0], true);
    assert(SoundockRouteReadCommonCycle(&view, &cache, 200, 1, first, head) == 0);
    assert(first[0] == 0 && atomic_load(&ring->consumer.read_frame_index) == 0);
    atomic_store(&view.readers[0], false);

    for (unsigned client = 0; client < 2; ++client)
    {
        float *out = client ? second : first;
        assert(SoundockRouteReadCommonCycle(&view, &cache, 200 + client, 1, out, head) == head);
        assert(atomic_load(&ring->consumer.read_frame_index) == head);
    }
    for (unsigned client = 0; client < 2; ++client)
    {
        float *out = client ? second : first;
        assert(SoundockRouteReadCommonCycle(
            &view, &cache, 200 + client, 1, out + head * 2, tail) == tail);
        assert(atomic_load(&ring->consumer.read_frame_index) == block);
        assert(memcmp(out, input, sizeof(first)) == 0);
    }
    assert(memcmp(first, second, sizeof(first)) == 0);

    // Next cycle continues at frame 512, even with different client splits
    // and with one client completing its calls before the other starts.
    assert(SoundockRouteReadCommonCycle(&view, &cache, 201, 2, second, block) == block);
    assert(SoundockRouteReadCommonCycle(&view, &cache, 200, 2, first, head) == head);
    assert(SoundockRouteReadCommonCycle(&view, &cache, 200, 2, first + head * 2, tail) == tail);
    assert(memcmp(first, input + block * 2, sizeof(first)) == 0);
    assert(memcmp(first, second, sizeof(first)) == 0);
    assert(atomic_load(&ring->consumer.read_frame_index) == block * 2);

    assert(atomic_load(&ring->consumer.discarded_frames) == 0);
    SoundockRouteClose(&view);
    free(view.bank);
}

static void late_rejected_entry(void)
{
    SoundockRouteView view;
    SoundockRouteViewInit(&view);
    SoundockRouteClose(&view);
    // Close has observed zero. A callback can still start and increment the
    // closed gate, then be preempted before undoing its rejected reference.
    const uint64_t previous = atomic_fetch_add_explicit(&view.gate, 1u, memory_order_acq_rel);
    assert(previous == SOUNDOCK_GATE_CLOSED);
    SoundockRouteOpen(&view);
    assert(atomic_load(&view.gate) == 1u);
    atomic_fetch_sub_explicit(&view.gate, 1u, memory_order_release);
    assert(atomic_load(&view.gate) == 0u);
    assert(SoundockRouteEnter(&view));
    SoundockRouteLeave(&view);
    SoundockRouteClose(&view);
}

static SoundockRouteView concurrent;
static _Atomic(bool) finish;
static _Atomic(unsigned) simultaneous_ready;
static _Atomic(unsigned) simultaneous_attempted;
static _Atomic(unsigned) simultaneous_succeeded;
static _Atomic(bool) simultaneous_go;
#define SIMULTANEOUS_ROUTE_ENTRIES 64u
static void *independent_entry(void *unused)
{
    const uintptr_t index = (uintptr_t)unused;
    atomic_fetch_add(&simultaneous_ready, 1u);
    while (!atomic_load(&simultaneous_go))
        sched_yield();
    const bool entered = SoundockRouteEnter(&concurrent);
    float output[2] = {0};
    bool delivered = false;
    if (entered)
    {
        SoundockRouteBank *bank = concurrent.bank;
        const SoundockRingResult result = SoundockRingRead(
            SoundockRouteRing(bank, (unsigned)index),
            SoundockRouteStride(), bank->snapshot.generation, output, 1u);
        delivered = result.frames == 1u && output[0] == 0.25f && output[1] == -0.25f;
    }
    if (delivered)
        atomic_fetch_add(&simultaneous_succeeded, 1u);
    atomic_fetch_add(&simultaneous_attempted, 1u);
    while (atomic_load(&simultaneous_attempted) != SIMULTANEOUS_ROUTE_ENTRIES)
        sched_yield();
    if (entered)
        SoundockRouteLeave(&concurrent);
    return NULL;
}
static void concurrent_entries(void)
{
    SoundockRouteViewInit(&concurrent);
    SoundockConsumerSnapshot snapshot = {
        .revision = 1u, .generation = 1u, .count = SIMULTANEOUS_ROUTE_ENTRIES};
    for (unsigned i = 0; i < SIMULTANEOUS_ROUTE_ENTRIES; i++)
        snapshot.clients[i] = (SoundockConsumer){1000u + i, 2000 + (int32_t)i, 1u + i};
    concurrent.bank = make_bank(snapshot);
    concurrent.size = SoundockRouteBankSize(snapshot.count);
    SoundockRouteOpen(&concurrent);
    const float input[2] = {0.25f, -0.25f};
    for (unsigned i = 0u; i < SIMULTANEOUS_ROUTE_ENTRIES; ++i)
        assert(SoundockRingWrite(SoundockRouteRing(concurrent.bank, i),
                                 SoundockRouteStride(), 1u, input, 1u).frames == 1u);
    pthread_t threads[SIMULTANEOUS_ROUTE_ENTRIES];
    for (unsigned i = 0; i < SIMULTANEOUS_ROUTE_ENTRIES; i++)
        assert(!pthread_create(&threads[i], NULL, independent_entry, (void *)(uintptr_t)i));
    while (atomic_load(&simultaneous_ready) != SIMULTANEOUS_ROUTE_ENTRIES)
        sched_yield();
    atomic_store(&simultaneous_go, true);
    for (unsigned i = 0; i < SIMULTANEOUS_ROUTE_ENTRIES; i++)
        assert(!pthread_join(threads[i], NULL));
    const unsigned succeeded = atomic_load(&simultaneous_succeeded);
    printf("simultaneous independent final PCM reads: %u/%u succeeded\n",
           succeeded, SIMULTANEOUS_ROUTE_ENTRIES);
    fflush(stdout);
    assert(succeeded == SIMULTANEOUS_ROUTE_ENTRIES);
    SoundockRouteClose(&concurrent);
    free(concurrent.bank);
    concurrent.bank = NULL;
}
static void *reader(void *unused)
{
    (void)unused;
    float out[128];
    SoundockRouteCycleCache cache;
    SoundockRouteCycleCacheInit(&cache);
    uint64_t cycle = 0u;
    while (!atomic_load(&finish))
        SoundockRouteReadCommonCycle(&concurrent, &cache, 100, cycle++, out, 64);
    return NULL;
}
static void race(void)
{
    SoundockConsumerSnapshot s = {
        .revision = 1, .generation = 1, .count = 1, .clients = {{100, 10, 1}}};
    SoundockRouteViewInit(&concurrent);
    concurrent.bank = make_bank(s);
    SoundockRouteOpen(&concurrent);
    pthread_t thread;
    assert(!pthread_create(&thread, NULL, reader, NULL));
    for (unsigned i = 0; i < 1000; i++)
    {
        SoundockRouteClose(&concurrent);
        free(concurrent.bank);
        s.generation++;
        s.clients[0].incarnation++;
        concurrent.bank = make_bank(s);
        SoundockRouteOpen(&concurrent);
    }
    SoundockRouteClose(&concurrent);
    free(concurrent.bank);
    concurrent.bank = NULL;
    atomic_store(&finish, true);
    assert(!pthread_join(thread, NULL));
}
int main(void)
{
    registry();
    routing();
    split_cycle();
    late_rejected_entry();
    concurrent_entries();
    race();
    puts("Client registry, common fan-out, continuous shared timeline, independent rings, "
         "generation and revoke race tests passed");
}
