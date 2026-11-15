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
    // Version of the active snapshot, not the set of idle HAL registrations.
    uint64_t revision;
    uint64_t next_incarnation;
    SoundockConsumer clients[SOUNDOCK_MAX_CLIENTS];
    // Non-routing process start tokens used by the non-RT stale-client sweep.
    // They are kept out of SoundockConsumer so the route-bank ABI stays v3.
    uint64_t process_start_usec[SOUNDOCK_MAX_CLIENTS];
    uint32_t starts[SOUNDOCK_MAX_CLIENTS];
    // Some HAL versions call StartIO only for the first IOProc while still
    // calling ProcessInput for later IOProcs. Track registrations activated
    // from that realtime observation so a later StartIO can be idempotent.
    uint8_t implicit_starts[SOUNDOCK_MAX_CLIENTS];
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
        return false;
    const bool was_active = r->starts[slot] != 0u;
    r->clients[slot] = (SoundockConsumer){id, pid, ++r->next_incarnation};
    r->process_start_usec[slot] = 0;
    r->starts[slot] = 0;
    r->implicit_starts[slot] = 0;
    if (was_active)
        r->revision++;
    return true;
}
// Activate only the client whose ProcessInput callback was observed. Add and
// a live PID are deliberately insufficient evidence: HAL may register idle or
// stale clients without ever asking the driver to deliver their input.
static inline bool SoundockRegistryObserveInputClient(SoundockClientRegistry *r, uint32_t id)
{
    int i = SoundockRegistryFind(r, id);
    if (i < 0 || r->starts[i] || r->implicit_starts[i])
        return false;
    r->starts[i] = 1;
    r->implicit_starts[i] = 1;
    r->revision++;
    return true;
}
static inline bool SoundockRegistryRemove(SoundockClientRegistry *r, uint32_t id)
{
    int i = SoundockRegistryFind(r, id);
    if (i < 0)
        return false;
    const bool was_active = r->starts[i] != 0u;
    memset(&r->clients[i], 0, sizeof(r->clients[i]));
    r->process_start_usec[i] = 0;
    r->starts[i] = 0;
    r->implicit_starts[i] = 0;
    if (was_active)
        r->revision++;
    return true;
}

// Device run boundaries clear delivery state while retaining registered clients.
static inline bool SoundockRegistryResetActive(SoundockClientRegistry *r)
{
    bool changed = false;
    for (unsigned i = 0; i < SOUNDOCK_MAX_CLIENTS; i++)
    {
        if (r->starts[i] || r->implicit_starts[i])
            changed = true;
        r->starts[i] = 0;
        r->implicit_starts[i] = 0;
    }
    if (changed)
        r->revision++;
    return changed;
}

static inline bool SoundockRegistryIO(SoundockClientRegistry *r, uint32_t id, bool start)
{
    int i = SoundockRegistryFind(r, id);
    if (i < 0)
        return false;
    if (start)
    {
        if (r->implicit_starts[i])
        {
            // ProcessInput observation activated this registration while
            // device IO was already running. A subsequent StartIO is the same
            // activation.
            r->implicit_starts[i] = 0;
            return true;
        }
        if (r->starts[i] == UINT32_MAX)
            return false;
        if (r->starts[i]++ == 0u)
            r->revision++;
    }
    else
    {
        // StopIO can be fanned out by HAL after the device-level stop has
        // already cleared this client's activation. A known inactive client
        // is therefore an idempotent no-op; unknown client IDs remain errors.
        if (!r->starts[i])
            return true;
        r->starts[i]--;
        r->implicit_starts[i] = 0;
        if (!r->starts[i])
            r->revision++;
    }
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
    // The helper publishes immutable metadata and initialized rings before
    // the release-store to valid. Acquire that publication before reading any
    // of those non-atomic fields.
    if (!b || size < sizeof(*b) ||
        !atomic_load_explicit(&b->valid, memory_order_acquire) ||
        b->magic != SOUNDOCK_ROUTE_MAGIC ||
        b->abi != SOUNDOCK_ROUTE_ABI || !gen || b->snapshot.generation != gen ||
        !b->snapshot.revision || b->snapshot.count > SOUNDOCK_MAX_CLIENTS ||
        size < SoundockRouteBankSize(b->snapshot.count))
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

// HAL can invoke ProcessInput once per client for the same device IO cycle even
// though the stream PCM is common. Cache one preallocated block by cycle so each
// known client receives identical samples without consuming the SPSC ring twice.
typedef struct SoundockRouteCycleCache
{
    _Atomic(bool) busy;
    _Atomic(uint64_t) epoch;
    bool valid;
    uint64_t cache_epoch;
    uint64_t cycle;
    uint64_t generation;
    uint32_t callback_frames;
    uint32_t delivered_frames;
    float samples[SOUNDOCK_ROUTE_FRAMES * SOUNDOCK_RING_CHANNELS];
} SoundockRouteCycleCache;

static inline void SoundockRouteCycleCacheInit(SoundockRouteCycleCache *cache)
{
    memset(cache, 0, sizeof(*cache));
    atomic_init(&cache->busy, false);
    atomic_init(&cache->epoch, 0u);
}

static inline void SoundockRouteCycleCacheReset(SoundockRouteCycleCache *cache)
{
    atomic_fetch_add_explicit(&cache->epoch, 1u, memory_order_acq_rel);
}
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
    // This is a shared lifetime reference count, not a single-callback lock.
    // Distinct HAL clients commonly enter at the same host time. A one-shot
    // compare/exchange spuriously rejected one of those callbacks whenever
    // both loaded the same count, turning an otherwise valid PCM block into
    // silence. fetch_add admits every reader in one bounded lock-free step;
    // Close sets the high bit and waits for all admitted readers to leave.
    const uint64_t previous = atomic_fetch_add_explicit(
        &v->gate, UINT64_C(1), memory_order_acq_rel);
    if((previous & SOUNDOCK_GATE_CLOSED) != 0u ||
       (previous & ~SOUNDOCK_GATE_CLOSED) == SOUNDOCK_GATE_CLOSED - UINT64_C(1))
    {
        atomic_fetch_sub_explicit(&v->gate, UINT64_C(1), memory_order_release);
        return false;
    }
    return true;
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
// A rejected entrant may have incremented the count after Close observed
// zero, but not yet decremented it. Clear only the closed bit: storing zero
// here would discard that in-flight reference and its later decrement would
// underflow the gate. The view itself must outlive all possible entrants.
static inline void SoundockRouteOpen(SoundockRouteView *v)
{
    atomic_fetch_and_explicit(&v->gate, ~SOUNDOCK_GATE_CLOSED, memory_order_release);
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
// Read the canonical ring at most once for one HAL device IO cycle, then copy
// that exact block to every known client callback in the cycle. Both gates are
// one-shot atomics: a reentrant call fails closed instead of waiting in RT.
static inline uint32_t SoundockRouteReadCommonCycle(
    SoundockRouteView *v, SoundockRouteCycleCache *cache, uint32_t id,
    uint64_t cycle, float *out, uint32_t n)
{
    if (!out || !cache)
        return 0;
    memset(out, 0, (size_t)n * 2 * sizeof(float));
    if (n > SOUNDOCK_ROUTE_FRAMES ||
        atomic_exchange_explicit(&cache->busy, true, memory_order_acquire))
        return 0;
    if (!SoundockRouteEnter(v))
    {
        atomic_store_explicit(&cache->busy, false, memory_order_release);
        return 0;
    }
    uint32_t frames = 0;
    const uint64_t epoch = atomic_load_explicit(&cache->epoch, memory_order_acquire);
    SoundockRouteBank *b = v->bank;
    bool known = false;
    if (b && atomic_load_explicit(&b->valid, memory_order_acquire))
        for (unsigned i = 0; i < b->snapshot.count; ++i)
            if (b->snapshot.clients[i].client_id == id)
            {
                known = true;
                break;
            }
    if (known)
    {
        const uint64_t generation = b->snapshot.generation;
        if (cache->valid && cache->cache_epoch == epoch &&
            cache->cycle == cycle && cache->generation == generation)
        {
            if (cache->callback_frames == n)
            {
                memcpy(out, cache->samples, (size_t)n * 2u * sizeof(float));
                frames = cache->delivered_frames;
            }
        }
        else if (!atomic_exchange_explicit(&v->readers[0], true, memory_order_acquire))
        {
            memset(cache->samples, 0, (size_t)n * 2u * sizeof(float));
            void *ring = SoundockRouteRing(b, 0u);
            uint32_t target = n > 4096 ? n : 4096;
            if (target > SOUNDOCK_ROUTE_FRAMES)
                target = SOUNDOCK_ROUTE_FRAMES;
            SoundockRingTrimToFill(ring, SoundockRouteStride(), generation, target);
            frames = SoundockRingRead(
                ring, SoundockRouteStride(), generation, cache->samples, n).frames;
            atomic_store_explicit(&v->readers[0], false, memory_order_release);
            if (atomic_load_explicit(&cache->epoch, memory_order_acquire) == epoch)
            {
                cache->cache_epoch = epoch;
                cache->cycle = cycle;
                cache->generation = generation;
                cache->callback_frames = n;
                cache->delivered_frames = frames;
                cache->valid = true;
                memcpy(out, cache->samples, (size_t)n * 2u * sizeof(float));
            }
            else
            {
                cache->valid = false;
                frames = 0;
            }
        }
    }
    if (atomic_load_explicit(&cache->epoch, memory_order_acquire) != epoch)
    {
        memset(out, 0, (size_t)n * 2u * sizeof(float));
        frames = 0;
        cache->valid = false;
    }
    if (b && !atomic_load_explicit(&b->valid, memory_order_acquire))
    {
        memset(out, 0, (size_t)n * 2 * sizeof(float));
        frames = 0;
        cache->valid = false;
    }
    SoundockRouteLeave(v);
    atomic_store_explicit(&cache->busy, false, memory_order_release);
    return frames;
}
// Publish one block to the canonical ring for a device. The driver's cycle
// cache reads this ring once and shares the block with every client. The other
// ABI-v3 rings are not consumed by that path and must not determine success.
// There is one producer per bank; the gate fails closed on reentrancy.
static inline uint32_t SoundockRouteWriteCommon(SoundockRouteView *v, uint64_t gen,
                                                const float *in, uint32_t n)
{
    if (!in || !SoundockRouteEnter(v))
        return 0;
    uint32_t frames = 0;
    SoundockRouteBank *b = v->bank;
    if (b && atomic_load_explicit(&b->valid, memory_order_acquire) &&
        b->snapshot.count && b->snapshot.generation == gen &&
        !atomic_exchange_explicit(&v->writers[0], true, memory_order_acquire))
    {
        frames = SoundockRingWrite(
            SoundockRouteRing(b, 0u), SoundockRouteStride(), gen, in, n).frames;
        atomic_store_explicit(&v->writers[0], false, memory_order_release);
    }
    SoundockRouteLeave(v);
    return frames;
}

// Publishes one common PCM block to every active HAL client ring. There is one
// realtime producer for this operation: either the process tap (system-only)
// or the physical-microphone callback (system + microphone).
static inline uint32_t SoundockRouteWriteAll(SoundockRouteView *v, uint64_t gen,
                                             const float *in, uint32_t n)
{
    if (!in || !SoundockRouteEnter(v))
        return 0;
    uint32_t frames = n;
    bool wrote = false;
    SoundockRouteBank *b = v->bank;
    if (b && atomic_load_explicit(&b->valid, memory_order_acquire) && b->snapshot.generation == gen)
        for (unsigned i = 0; i < b->snapshot.count; i++)
        {
            if (atomic_exchange_explicit(&v->writers[i], true, memory_order_acquire))
            {
                frames = 0;
                continue;
            }
            const uint32_t current = SoundockRingWrite(
                SoundockRouteRing(b, i), SoundockRouteStride(), gen, in, n).frames;
            atomic_store_explicit(&v->writers[i], false, memory_order_release);
            wrote = true;
            if (current < frames)
                frames = current;
        }
    SoundockRouteLeave(v);
    return wrote ? frames : 0;
}
#endif
