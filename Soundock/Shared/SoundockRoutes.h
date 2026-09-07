#ifndef SOUNDOCK_ROUTES_H
#define SOUNDOCK_ROUTES_H
#include "SoundockRingBuffer.h"
#include <sched.h>
#include <string.h>

// 64 concurrent HAL clients: ~8.1 MiB PCM at 16384 stereo frames/client.
// No application-specific slots. Inactive registrations also have a bounded budget.
#define SOUNDOCK_MAX_CLIENTS 64u
#define SOUNDOCK_ROUTE_FRAMES 16384u
#define SOUNDOCK_ROUTE_MAGIC UINT64_C(0x53444f434b525433)
#define SOUNDOCK_ROUTE_ABI 3u
#define SOUNDOCK_GATE_CLOSED (UINT64_C(1) << 63)

typedef struct SoundockConsumer
{
    uint32_t client_id;
    int32_t pid;
    uint64_t incarnation;
} SoundockConsumer;
typedef struct SoundockConsumerSnapshot
{
    uint64_t revision;
    uint64_t generation;
    uint32_t count;
    SoundockConsumer clients[SOUNDOCK_MAX_CLIENTS];
} SoundockConsumerSnapshot;
typedef struct SoundockClientRegistry
{
    uint64_t revision;
    uint64_t next_incarnation;
    uint64_t capacity_rejections;
    SoundockConsumer clients[SOUNDOCK_MAX_CLIENTS];
    uint32_t starts[SOUNDOCK_MAX_CLIENTS];
    char bundle_ids[SOUNDOCK_MAX_CLIENTS][256]; // diagnostic copy, never routing authority
} SoundockClientRegistry;
static inline int SoundockRegistryFind(SoundockClientRegistry *r, uint32_t id)
{
    if (!id)
        return -1;
    for (unsigned i = 0; i < SOUNDOCK_MAX_CLIENTS; i++)
        if (r->clients[i].client_id == id)
            return (int)i;
    return -1;
}
static inline bool SoundockRegistryAdd(SoundockClientRegistry *r, uint32_t id, int32_t pid)
{
    if (!id || pid <= 0)
        return false;
    int slot = SoundockRegistryFind(r, id);
    if (slot < 0)
        for (unsigned i = 0; i < SOUNDOCK_MAX_CLIENTS; i++)
            if (!r->clients[i].client_id)
            {
                slot = (int)i;
                break;
            }
    if (slot < 0)
    {
        r->capacity_rejections++;
        return false;
    }
    r->clients[slot] = (SoundockConsumer){id, pid, ++r->next_incarnation};
    r->bundle_ids[slot][0] = 0;
    r->starts[slot] = 0;
    r->revision++;
    return true;
}
static inline bool SoundockRegistryRemove(SoundockClientRegistry *r, uint32_t id)
{
    int i = SoundockRegistryFind(r, id);
    if (i < 0)
        return false;
    memset(&r->clients[i], 0, sizeof(r->clients[i]));
    r->bundle_ids[i][0] = 0;
    r->starts[i] = 0;
    r->revision++;
    return true;
}
static inline bool SoundockRegistryIO(SoundockClientRegistry *r, uint32_t id, bool start)
{
    int i = SoundockRegistryFind(r, id);
    if (i < 0)
        return false;
    if (start)
    {
        if (r->starts[i] == UINT32_MAX)
            return false;
        r->starts[i]++;
    }
    else
    {
        if (!r->starts[i])
            return false;
        r->starts[i]--;
    }
    r->revision++;
    return true;
}
static inline SoundockConsumerSnapshot SoundockRegistrySnapshot(const SoundockClientRegistry *r)
{
    SoundockConsumerSnapshot s = {0};
    s.revision = r->revision;
    for (unsigned i = 0; i < SOUNDOCK_MAX_CLIENTS; i++)
        if (r->clients[i].client_id && r->starts[i])
            s.clients[s.count++] = r->clients[i];
    return s;
}
// Header is immutable after publication except for valid. Helper revokes the
// backing object before sending messages, so delayed peers cannot play old PCM.
typedef struct SoundockRouteBank
{
    _Alignas(128) uint64_t magic;
    uint32_t abi;
    uint32_t reserved;
    SoundockConsumerSnapshot snapshot;
    _Alignas(128) _Atomic(uint64_t) valid;
} SoundockRouteBank;
_Static_assert(sizeof(SoundockConsumer) == 16, "consumer ABI");
_Static_assert(sizeof(SoundockConsumerSnapshot) == 1048, "snapshot ABI");
_Static_assert(sizeof(SoundockRouteBank) == 1280, "bank ABI");
_Static_assert(ATOMIC_LLONG_LOCK_FREE == 2, "route gate must be lock-free");
_Static_assert(ATOMIC_BOOL_LOCK_FREE == 2, "slot gates must be lock-free");
static inline size_t SoundockRouteStride(void)
{
    return (SoundockRingRequiredSize(SOUNDOCK_ROUTE_FRAMES) + 127u) & ~(size_t)127u;
}
static inline size_t SoundockRouteBankSize(uint32_t n)
{
    return n > SOUNDOCK_MAX_CLIENTS ? 0 : sizeof(SoundockRouteBank) + n * SoundockRouteStride();
}
static inline void *SoundockRouteRing(SoundockRouteBank *b, unsigned i)
{
    return (char *)b + sizeof(*b) + i * SoundockRouteStride();
}
static inline bool SoundockRouteBankInitialize(void *address, size_t size,
                                               SoundockConsumerSnapshot s)
{
    if (!address || !s.generation || !s.revision || s.count > SOUNDOCK_MAX_CLIENTS ||
        size < SoundockRouteBankSize(s.count))
        return false;
    SoundockRouteBank *b = address;
    memset(b, 0, size);
    b->magic = SOUNDOCK_ROUTE_MAGIC;
    b->abi = SOUNDOCK_ROUTE_ABI;
    b->snapshot = s;
    atomic_init(&b->valid, 0);
    for (unsigned i = 0; i < s.count; i++)
    {
        if (!s.clients[i].client_id || s.clients[i].pid <= 0 || !s.clients[i].incarnation)
            return false;
        for (unsigned j = 0; j < i; j++)
            if (s.clients[j].client_id == s.clients[i].client_id)
                return false;
        if (SoundockRingInitialize(SoundockRouteRing(b, i), SoundockRouteStride(),
                                   SOUNDOCK_ROUTE_FRAMES, s.generation) != kSoundockRingStatusOK)
            return false;
    }
    atomic_store_explicit(&b->valid, 1, memory_order_release);
    return true;
}
static inline bool SoundockRouteBankValidate(SoundockRouteBank *b, size_t size, uint64_t gen)
{
    if (!b || size < sizeof(*b) || b->magic != SOUNDOCK_ROUTE_MAGIC ||
        b->abi != SOUNDOCK_ROUTE_ABI || !gen || b->snapshot.generation != gen ||
        !b->snapshot.revision || b->snapshot.count > SOUNDOCK_MAX_CLIENTS ||
        size < SoundockRouteBankSize(b->snapshot.count) ||
        !atomic_load_explicit(&b->valid, memory_order_acquire))
        return false;
    for (unsigned i = 0; i < b->snapshot.count; i++)
    {
        SoundockConsumer c = b->snapshot.clients[i];
        if (!c.client_id || c.pid <= 0 || !c.incarnation)
            return false;
        for (unsigned j = 0; j < i; j++)
            if (b->snapshot.clients[j].client_id == c.client_id)
                return false;
        if (SoundockRingValidate(SoundockRouteRing(b, i), SoundockRouteStride(), gen) !=
            kSoundockRingStatusOK)
            return false;
    }
    return true;
}
// One attempt, never spin in RT. Per-slot gates serialize overlapping calls
// for the same client without serializing independent clients/processes.
typedef struct SoundockRouteView
{
    _Atomic(uint64_t) gate;
    SoundockRouteBank *bank;
    size_t size;
    _Atomic(bool) readers[SOUNDOCK_MAX_CLIENTS];
    _Atomic(bool) writers[SOUNDOCK_MAX_CLIENTS];
} SoundockRouteView;
static inline void SoundockRouteViewInit(SoundockRouteView *v)
{
    memset(v, 0, sizeof(*v));
    atomic_init(&v->gate, SOUNDOCK_GATE_CLOSED);
    for (unsigned i = 0; i < SOUNDOCK_MAX_CLIENTS; i++)
    {
        atomic_init(&v->readers[i], false);
        atomic_init(&v->writers[i], false);
    }
}
static inline bool SoundockRouteEnter(SoundockRouteView *v)
{
    uint64_t expected = atomic_load_explicit(&v->gate, memory_order_acquire);
    if (expected >= SOUNDOCK_GATE_CLOSED - 1)
        return false;
    return atomic_compare_exchange_strong_explicit(&v->gate, &expected, expected + 1,
                                                   memory_order_acq_rel, memory_order_acquire);
}
static inline void SoundockRouteLeave(SoundockRouteView *v)
{
    atomic_fetch_sub_explicit(&v->gate, 1, memory_order_release);
}
static inline void SoundockRouteClose(SoundockRouteView *v)
{
    atomic_fetch_or_explicit(&v->gate, SOUNDOCK_GATE_CLOSED, memory_order_acq_rel);
    while (atomic_load_explicit(&v->gate, memory_order_acquire) & ~SOUNDOCK_GATE_CLOSED)
        sched_yield();
}
static inline uint32_t SoundockRouteRead(SoundockRouteView *v, uint32_t id, float *out, uint32_t n)
{
    if (!out)
        return 0;
    memset(out, 0, (size_t)n * 2 * sizeof(float));
    if (!SoundockRouteEnter(v))
        return 0;
    uint32_t frames = 0;
    SoundockRouteBank *b = v->bank;
    if (b && atomic_load_explicit(&b->valid, memory_order_acquire))
        for (unsigned i = 0; i < b->snapshot.count; i++)
            if (b->snapshot.clients[i].client_id == id)
            {
                if (atomic_exchange_explicit(&v->readers[i], true, memory_order_acquire))
                    break;
                void *ring = SoundockRouteRing(b, i);
                uint32_t target = n > 4096 ? n : 4096;
                if (target > SOUNDOCK_ROUTE_FRAMES)
                    target = SOUNDOCK_ROUTE_FRAMES;
                SoundockRingTrimToFill(ring, SoundockRouteStride(), b->snapshot.generation, target);
                frames =
                    SoundockRingRead(ring, SoundockRouteStride(), b->snapshot.generation, out, n)
                        .frames;
                atomic_store_explicit(&v->readers[i], false, memory_order_release);
                break;
            }
    if (b && !atomic_load_explicit(&b->valid, memory_order_acquire))
    {
        memset(out, 0, (size_t)n * 2 * sizeof(float));
        frames = 0;
    }
    SoundockRouteLeave(v);
    return frames;
}
static inline uint32_t SoundockRouteWriteProcess(SoundockRouteView *v, uint64_t gen, int32_t pid,
                                                 const float *in, uint32_t n)
{
    if (!in || !SoundockRouteEnter(v))
        return 0;
    uint32_t frames = 0;
    SoundockRouteBank *b = v->bank;
    if (b && b->snapshot.generation == gen && atomic_load_explicit(&b->valid, memory_order_acquire))
        for (unsigned i = 0; i < b->snapshot.count; i++)
            if (b->snapshot.clients[i].pid == pid)
            {
                if (atomic_exchange_explicit(&v->writers[i], true, memory_order_acquire))
                    continue;
                frames =
                    SoundockRingWrite(SoundockRouteRing(b, i), SoundockRouteStride(), gen, in, n)
                        .frames;
                atomic_store_explicit(&v->writers[i], false, memory_order_release);
            }
    SoundockRouteLeave(v);
    return frames;
}
#endif
