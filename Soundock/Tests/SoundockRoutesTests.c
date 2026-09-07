#include "SoundockMixer.h"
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
    assert(SoundockRegistryIO(&r, 100, true));
    assert(SoundockRegistrySnapshot(&r).count == 1);
    assert(SoundockRegistryAdd(&r, 101, 500));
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
    assert(!SoundockRegistryIO(&r, 100, false));
    for (unsigned i = 2; i < SOUNDOCK_MAX_CLIENTS; i++)
        assert(SoundockRegistryAdd(&r, 100 + i, 500 + i));
    assert(!SoundockRegistryAdd(&r, 900, 900));
    assert(r.capacity_rejections == 1);
}
static void routing(void)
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
    atomic_store(&v.gate, 0);
    // Disjoint deterministic components A/B/C/other/mic. Emulates the SDK tap
    // exclusion at the capture boundary; actual CATapDescription tested separately.
    for (unsigned mic = 0; mic < 2; mic++)
    {
        for (unsigned excluded = 0; excluded < 3; excluded++)
        {
            float system[10] = {0}, microphone[10] = {0}, mixed[10];
            for (unsigned j = 0; j < 4; j++)
                if (j != excluded)
                    system[2 * j] = system[2 * j + 1] = 0.2f;
            microphone[8] = microphone[9] = 0.2f;
            SoundockMixerConfiguration config = {0.5f, 0.5f, true, mic != 0};
            SoundockMixerProcess(&config, system, 5, microphone, 5, mixed, 5);
            assert(SoundockRouteWriteProcess(&v, 8, 10 + (int32_t)excluded * 10, mixed, 5) == 5);
        }
        for (unsigned i = 0; i < 4; i++)
        {
            float out[14];
            memset(out, 0x7f, sizeof(out));
            assert(SoundockRouteRead(&v, 100 + i, out, 7) == 5);
            unsigned self = i == 3 ? 0 : i;
            for (unsigned j = 0; j < 3; j++)
                assert(out[2 * j] == (j == self ? 0 : 0.1f));
            assert(out[6] == 0.1f && out[8] == (mic ? 0.1f : 0));
            assert(out[10] == 0 && out[13] == 0);
        }
    }
    float tone[2] = {0.25f, 0.5f}, out[2];
    assert(SoundockRouteWriteProcess(&v, 8, 10, tone, 1) == 1);
    assert(SoundockRouteRead(&v, 100, out, 1) == 1);
    assert(SoundockRingFillFrames(SoundockRouteRing(bank, 3)) == 1); // independent index
    assert(SoundockRouteRead(&v, 103, out, 1) == 1);
    assert(SoundockRouteWriteProcess(&v, 7, 10, tone, 1) == 0);
    assert(SoundockRouteRead(&v, 999, out, 1) == 0 && out[0] == 0);
    assert(SoundockRouteWriteProcess(&v, 8, 10, tone, 1) == 1);
    atomic_store(&bank->valid, 0);
    assert(SoundockRouteRead(&v, 100, out, 1) == 0 && out[0] == 0);
    SoundockRouteClose(&v);
    free(bank);
    s.generation = 9;
    v.bank = make_bank(s);
    atomic_store(&v.gate, 0);
    assert(SoundockRouteRead(&v, 100, out, 1) == 0 && out[0] == 0);
    float *full=calloc(SOUNDOCK_ROUTE_FRAMES*2,sizeof(float));assert(full);
    assert(SoundockRouteWriteProcess(&v,9,10,full,SOUNDOCK_ROUTE_FRAMES)==SOUNDOCK_ROUTE_FRAMES);
    assert(SoundockRouteWriteProcess(&v,9,10,tone,1)==0); // drop newest independently
    assert(SoundockRouteWriteProcess(&v,9,20,tone,1)==1);
    assert(SoundockRouteRead(&v,101,out,1)==1&&out[0]==tone[0]);free(full);
    assert(!SoundockRouteBankValidate(v.bank,v.size,8));
    v.bank->abi=2;assert(!SoundockRouteBankValidate(v.bank,v.size,9));v.bank->abi=3;
    SoundockRouteClose(&v);
    free(v.bank);
    s.count = 0;
    bank = make_bank(s);
    assert(SoundockRouteBankValidate(bank, SoundockRouteBankSize(0), 9));
    free(bank);
}
static SoundockRouteView concurrent;
static _Atomic(bool) finish;
static void *reader(void *unused)
{
    (void)unused;
    float out[128];
    while (!atomic_load(&finish))
        SoundockRouteRead(&concurrent, 100, out, 64);
    return NULL;
}
static void race(void)
{
    SoundockConsumerSnapshot s = {
        .revision = 1, .generation = 1, .count = 1, .clients = {{100, 10, 1}}};
    SoundockRouteViewInit(&concurrent);
    concurrent.bank = make_bank(s);
    atomic_store(&concurrent.gate, 0);
    pthread_t thread;
    assert(!pthread_create(&thread, NULL, reader, NULL));
    for (unsigned i = 0; i < 1000; i++)
    {
        SoundockRouteClose(&concurrent);
        free(concurrent.bank);
        s.generation++;
        s.clients[0].incarnation++;
        concurrent.bank = make_bank(s);
        atomic_store_explicit(&concurrent.gate, 0, memory_order_release);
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
    race();
    puts("Client registry, N-way mix-minus, independent rings, generation and revoke race tests "
         "passed");
}
