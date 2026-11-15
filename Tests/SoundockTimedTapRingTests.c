#include "SoundockTimedTapRing.h"
#include <assert.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>

static void Fill(float *samples, uint32_t frames, float first)
{
    for (uint32_t i = 0u; i < frames; ++i)
    {
        samples[2u * i] = first + (float)i;
        samples[2u * i + 1u] = -samples[2u * i];
    }
}

static void Check(const float *samples, uint32_t index, float value)
{
    assert(samples[index * 2u] == value && samples[index * 2u + 1u] == -value);
}

static void Windows(void)
{
    assert(!SoundockTimedTapRingCreate(1u, 8u, 100.0));
    assert(!SoundockTimedTapRingCreate(2u, 4097u, 100.0));
    assert(!SoundockTimedTapRingCreate(2u, 8u, NAN));
    SoundockTimedTapRing *ring = SoundockTimedTapRingCreate(2u, 8u, 100.0);
    assert(ring);
    float first[8], second[6], output[8];
    Fill(first, 4u, 1.0f);
    Fill(second, 3u, 5.0f);
    assert(SoundockTimedTapRingWrite(ring, first, 4u, 1000u) == 4u);
    assert(SoundockTimedTapRingWrite(ring, second, 3u, 1600u) == 3u);
    assert(SoundockTimedTapRingReadWindow(ring, 1000u, output, 3u) == 3u);
    Check(output, 0u, 1.0f); Check(output, 1u, 2.0f); Check(output, 2u, 3.0f);
    assert(SoundockTimedTapRingReadWindow(ring, 1300u, output, 3u) == 1u);
    Check(output, 0u, 4.0f); Check(output, 1u, 0.0f); Check(output, 2u, 0.0f);
    assert(SoundockTimedTapRingReadWindow(ring, 1600u, output, 4u) == 3u);
    Check(output, 0u, 5.0f); Check(output, 1u, 6.0f); Check(output, 2u, 7.0f);
    Check(output, 3u, 0.0f);
    // A repeated or overlapping window cannot replay a cached packet.
    output[0] = output[1] = 99.0f;
    assert(SoundockTimedTapRingReadWindow(ring, 1600u, output, 1u) == 0u);
    Check(output, 0u, 0.0f);

    SoundockTimedTapRingReset(ring);
    assert(SoundockTimedTapRingWrite(ring, first, 4u, 1000u) == 4u);
    assert(SoundockTimedTapRingReadWindow(ring, 1200u, output, 4u) == 2u);
    Check(output, 0u, 3.0f); Check(output, 1u, 4.0f);
    Check(output, 2u, 0.0f); Check(output, 3u, 0.0f);
    assert(SoundockTimedTapRingWrite(ring, second, 3u, 3000u) == 3u);
    assert(SoundockTimedTapRingReadWindow(ring, 2500u, output, 4u) == 0u);
    assert(SoundockTimedTapRingReadWindow(ring, 2900u, output, 4u) == 3u);
    Check(output, 0u, 0.0f); Check(output, 1u, 5.0f);
    Check(output, 2u, 6.0f); Check(output, 3u, 7.0f);

    SoundockTimedTapRingReset(ring);
    assert(!SoundockTimedTapRingWrite(ring, first, 4u, 0u));
    assert(atomic_load(&ring->missing_timestamp_frames) == 4u);
    assert(SoundockTimedTapRingWrite(ring, first, 4u, 1000u) == 4u);
    assert(!SoundockTimedTapRingWrite(ring, second, 3u, 1200u)); // overlap
    assert(SoundockTimedTapRingWrite(ring, second, 3u, 1400u) == 3u);
    assert(!SoundockTimedTapRingWrite(ring, first, 4u, 1700u)); // full
    assert(atomic_load(&ring->dropped_frames) == 7u);
    assert(SoundockTimedTapRingReadWindow(ring, 1000u, output, 4u) == 4u);
    assert(SoundockTimedTapRingWrite(ring, first, 4u, 1700u) == 4u); // wrap
    assert(SoundockTimedTapRingReadWindow(ring, 1400u, output, 3u) == 3u);
    assert(SoundockTimedTapRingReadWindow(ring, 1700u, output, 4u) == 4u);
    Check(output, 0u, 1.0f); Check(output, 3u, 4.0f);
    SoundockTimedTapRingDestroy(ring);

    // One host-tick overlap is only rounding tolerance when it is strictly
    // less than half a frame, never a whole-frame replay.
    ring = SoundockTimedTapRingCreate(2u, 8u, 1.0);
    assert(ring);
    assert(SoundockTimedTapRingWrite(ring, first, 4u, 1000u) == 4u);
    assert(SoundockTimedTapRingReadWindow(ring, 1000u, output, 2u) == 2u);
    assert(!SoundockTimedTapRingReadWindow(ring, 1001u, output, 2u));
    Check(output, 0u, 0.0f);
    SoundockTimedTapRingDestroy(ring);
}

typedef struct Concurrent {
    SoundockTimedTapRing *ring;
    _Atomic(bool) done;
} Concurrent;

static void *Producer(void *context)
{
    Concurrent *test = context;
    for (uint32_t block = 0u; block < 10000u; ++block)
    {
        float samples[16];
        Fill(samples, 8u, (float)(block * 8u + 1u));
        (void)SoundockTimedTapRingWrite(test->ring, samples, 8u, 1000u + (uint64_t)block * 800u);
        if ((block & 31u) == 0u) sched_yield();
    }
    atomic_store_explicit(&test->done, true, memory_order_release);
    return NULL;
}

static void ConcurrentWindows(void)
{
    Concurrent test = {.ring = SoundockTimedTapRingCreate(32u, 8u, 100.0)};
    assert(test.ring);
    atomic_init(&test.done, false);
    pthread_t producer;
    assert(pthread_create(&producer, NULL, Producer, &test) == 0);
    for (uint32_t block = 0u; block < 10000u; ++block)
    {
        float output[16];
        (void)SoundockTimedTapRingReadWindow(
            test.ring, 1000u + (uint64_t)block * 800u, output, 8u);
        for (uint32_t frame = 0u; frame < 8u; ++frame)
        {
            const float expected = (float)(block * 8u + frame + 1u);
            assert(output[frame * 2u] == 0.0f || output[frame * 2u] == expected);
            assert(output[frame * 2u + 1u] == -output[frame * 2u]);
        }
        if ((block & 31u) == 0u) sched_yield();
    }
    assert(pthread_join(producer, NULL) == 0);
    assert(atomic_load_explicit(&test.done, memory_order_acquire));
    SoundockTimedTapRingDestroy(test.ring);
}

int main(void)
{
    Windows();
    ConcurrentWindows();
    puts("Timestamped tap windows, gaps, reset and SPSC concurrency passed");
    return 0;
}
