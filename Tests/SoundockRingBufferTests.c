#include "SoundockRingBuffer.h"
#include "SoundockTapRing.h"

#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define TEST_GENERATION UINT64_C(42)

static unsigned int gFailures = 0u;

#define CHECK(condition) do { \
    if(!(condition)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        ++gFailures; \
    } \
} while(0)

typedef struct TestRing {
    void *mapping;
    size_t size;
} TestRing;

static TestRing TestRingCreate(uint32_t capacity)
{
    TestRing ring = { NULL, SoundockRingRequiredSize(capacity) };
    if(ring.size == 0u || posix_memalign(&ring.mapping, _Alignof(SoundockRingHeader), ring.size) != 0)
    {
        fprintf(stderr, "Unable to allocate test ring\n");
        exit(2);
    }
    CHECK(SoundockRingInitialize(ring.mapping, ring.size, capacity, TEST_GENERATION) ==
          kSoundockRingStatusOK);
    return ring;
}

static void TestRingDestroy(TestRing ring)
{
    free(ring.mapping);
}

static void FillFrames(float *frames, uint32_t frame_count, uint32_t base)
{
    for(uint32_t frame = 0u; frame < frame_count; ++frame)
    {
        frames[(size_t)frame * 2u] = (float)(base + frame);
        frames[(size_t)frame * 2u + 1u] = -(float)(base + frame);
    }
}

static void CheckFrames(const float *frames, uint32_t frame_count, uint32_t base)
{
    for(uint32_t frame = 0u; frame < frame_count; ++frame)
    {
        CHECK(frames[(size_t)frame * 2u] == (float)(base + frame));
        CHECK(frames[(size_t)frame * 2u + 1u] == -(float)(base + frame));
    }
}

static void TestFullEmptyAndOversize(void)
{
    TestRing ring = TestRingCreate(8u);
    SoundockRingHeader *header = ring.mapping;
    float input[18];
    float output[16];
    FillFrames(input, 9u, 10u);

    SoundockRingResult empty = SoundockRingRead(
        ring.mapping, ring.size, TEST_GENERATION, output, 4u);
    CHECK(empty.status == kSoundockRingStatusInsufficientSpace && empty.frames == 0u);
    CHECK(atomic_load(&header->consumer.underrun_frames) == 0u);

    SoundockRingResult full_write = SoundockRingWrite(
        ring.mapping, ring.size, TEST_GENERATION, input, 8u);
    CHECK(full_write.status == kSoundockRingStatusOK && full_write.frames == 8u);
    CHECK(SoundockRingFillFrames(header) == 8u);

    const uint64_t read_before_drop = atomic_load(&header->consumer.read_frame_index);
    SoundockRingResult full_drop = SoundockRingWrite(
        ring.mapping, ring.size, TEST_GENERATION, input, 1u);
    CHECK(full_drop.status == kSoundockRingStatusInsufficientSpace && full_drop.frames == 0u);
    CHECK(atomic_load(&header->consumer.read_frame_index) == read_before_drop);
    CHECK(atomic_load(&header->producer.overrun_frames) == 1u);

    SoundockRingResult read = SoundockRingRead(
        ring.mapping, ring.size, TEST_GENERATION, output, 8u);
    CHECK(read.status == kSoundockRingStatusOK && read.frames == 8u);
    CheckFrames(output, 8u, 10u);

    const uint64_t write_before_oversize = atomic_load(&header->producer.write_frame_index);
    SoundockRingResult oversize = SoundockRingWrite(
        ring.mapping, ring.size, TEST_GENERATION, input, 9u);
    CHECK(oversize.status == kSoundockRingStatusInsufficientSpace && oversize.frames == 0u);
    CHECK(atomic_load(&header->producer.write_frame_index) == write_before_oversize);
    CHECK(atomic_load(&header->consumer.read_frame_index) == read_before_drop + 8u);
    CHECK(atomic_load(&header->producer.overrun_frames) == 10u);

    TestRingDestroy(ring);
}

static void TestWrapAndPartialUnderrun(void)
{
    TestRing ring = TestRingCreate(8u);
    SoundockRingHeader *header = ring.mapping;
    float first[12];
    float second[12];
    float output[16];
    FillFrames(first, 6u, 100u);
    FillFrames(second, 6u, 200u);

    CHECK(SoundockRingWrite(ring.mapping, ring.size, TEST_GENERATION, first, 6u).frames == 6u);
    CHECK(SoundockRingRead(ring.mapping, ring.size, TEST_GENERATION, output, 4u).frames == 4u);
    CheckFrames(output, 4u, 100u);
    CHECK(SoundockRingWrite(ring.mapping, ring.size, TEST_GENERATION, second, 6u).frames == 6u);

    SoundockRingResult wrapped_read = SoundockRingRead(
        ring.mapping, ring.size, TEST_GENERATION, output, 8u);
    CHECK(wrapped_read.status == kSoundockRingStatusOK && wrapped_read.frames == 8u);
    CheckFrames(output, 2u, 104u);
    CheckFrames(output + 4u, 6u, 200u);

    FillFrames(first, 3u, 300u);
    CHECK(SoundockRingWrite(ring.mapping, ring.size, TEST_GENERATION, first, 3u).frames == 3u);
    memset(output, 0, sizeof(output));
    SoundockRingResult partial = SoundockRingRead(
        ring.mapping, ring.size, TEST_GENERATION, output, 5u);
    CHECK(partial.status == kSoundockRingStatusInsufficientSpace && partial.frames == 3u);
    CheckFrames(output, 3u, 300u);
    CHECK(atomic_load(&header->consumer.underrun_frames) == 2u);

    TestRingDestroy(ring);
}

#define STRESS_FRAME_COUNT UINT32_C(200000)
#define STRESS_TIMEOUT_SECONDS 10.0

typedef struct StressContext {
    TestRing ring;
    _Atomic(bool) failed;
    struct timespec deadline;
} StressContext;

static bool StressTimedOut(const StressContext *context)
{
    struct timespec now;
    if(clock_gettime(CLOCK_MONOTONIC, &now) != 0)
    {
        return true;
    }
    if(now.tv_sec != context->deadline.tv_sec)
    {
        return now.tv_sec > context->deadline.tv_sec;
    }
    return now.tv_nsec >= context->deadline.tv_nsec;
}

static void *StressProducer(void *argument)
{
    StressContext *context = argument;
    for(uint32_t sequence = 0u; sequence < STRESS_FRAME_COUNT;)
    {
        if(atomic_load_explicit(&context->failed, memory_order_acquire) || StressTimedOut(context))
        {
            atomic_store_explicit(&context->failed, true, memory_order_release);
            return NULL;
        }
        const float frame[2] = { (float)sequence, -(float)sequence };
        const SoundockRingResult result = SoundockRingWrite(
            context->ring.mapping, context->ring.size, TEST_GENERATION, frame, 1u);
        if(result.status == kSoundockRingStatusOK)
        {
            ++sequence;
        }
        else if(result.status != kSoundockRingStatusInsufficientSpace)
        {
            atomic_store_explicit(&context->failed, true, memory_order_release);
            return NULL;
        }
    }
    return NULL;
}

static void *StressConsumer(void *argument)
{
    StressContext *context = argument;
    for(uint32_t expected = 0u; expected < STRESS_FRAME_COUNT;)
    {
        if(atomic_load_explicit(&context->failed, memory_order_acquire) || StressTimedOut(context))
        {
            atomic_store_explicit(&context->failed, true, memory_order_release);
            return NULL;
        }
        float frame[2] = { 0.0f, 0.0f };
        const SoundockRingResult result = SoundockRingRead(
            context->ring.mapping, context->ring.size, TEST_GENERATION, frame, 1u);
        if(result.frames == 1u)
        {
            if(frame[0] != (float)expected || frame[1] != -(float)expected)
            {
                atomic_store_explicit(&context->failed, true, memory_order_release);
                return NULL;
            }
            ++expected;
        }
        else if(result.status != kSoundockRingStatusInsufficientSpace)
        {
            atomic_store_explicit(&context->failed, true, memory_order_release);
            return NULL;
        }
    }
    return NULL;
}

static void TestConcurrentStress(void)
{
    StressContext context = {
        .ring = TestRingCreate(1024u),
        .failed = false,
        .deadline = { 0, 0 }
    };
    CHECK(clock_gettime(CLOCK_MONOTONIC, &context.deadline) == 0);
    context.deadline.tv_sec += (time_t)STRESS_TIMEOUT_SECONDS;

    pthread_t producer;
    pthread_t consumer;
    const int producer_status = pthread_create(&producer, NULL, StressProducer, &context);
    const int consumer_status = pthread_create(&consumer, NULL, StressConsumer, &context);
    CHECK(producer_status == 0);
    CHECK(consumer_status == 0);

    if(producer_status != 0 || consumer_status != 0)
    {
        atomic_store_explicit(&context.failed, true, memory_order_release);
    }
    if(producer_status == 0)
    {
        CHECK(pthread_join(producer, NULL) == 0);
    }
    if(consumer_status == 0)
    {
        CHECK(pthread_join(consumer, NULL) == 0);
    }
    CHECK(!atomic_load_explicit(&context.failed, memory_order_acquire));
    CHECK(SoundockRingFillFrames((SoundockRingHeader *)context.ring.mapping) == 0u);
    TestRingDestroy(context.ring);
}

static void TestABIAndGenerationRejection(void)
{
    TestRing ring = TestRingCreate(64u);
    SoundockRingHeader *header = ring.mapping;
    float frames[4] = { 1.0f, -1.0f, 2.0f, -2.0f };

    CHECK(SoundockRingValidate(ring.mapping, ring.size, TEST_GENERATION + 1u) ==
          kSoundockRingStatusGenerationMismatch);
    SoundockRingResult stale = SoundockRingWrite(
        ring.mapping, ring.size, TEST_GENERATION + 1u, frames, 2u);
    CHECK(stale.status == kSoundockRingStatusGenerationMismatch && stale.frames == 0u);
    CHECK(atomic_load(&header->producer.write_frame_index) == 0u);

    const uint16_t original_version = header->metadata.abi_version;
    header->metadata.abi_version = original_version + 1u;
    CHECK(SoundockRingValidate(ring.mapping, ring.size, TEST_GENERATION) ==
          kSoundockRingStatusABIMismatch);
    SoundockRingResult bad_abi = SoundockRingRead(
        ring.mapping, ring.size, TEST_GENERATION, frames, 2u);
    CHECK(bad_abi.status == kSoundockRingStatusABIMismatch && bad_abi.frames == 0u);
    header->metadata.abi_version = original_version;

    CHECK(SoundockRingValidate(ring.mapping, sizeof(SoundockRingHeader), TEST_GENERATION) ==
          kSoundockRingStatusMappingTooSmall);

    atomic_store(&header->producer.write_frame_index, 65u);
    atomic_store(&header->consumer.read_frame_index, 0u);
    SoundockRingResult corrupt = SoundockRingRead(
        ring.mapping, ring.size, TEST_GENERATION, frames, 2u);
    CHECK(corrupt.status == kSoundockRingStatusCorruptIndices && corrupt.frames == 0u);

    TestRingDestroy(ring);
}

static void TestInvalidInitialization(void)
{
    CHECK(SoundockRingRequiredSize(0u) == 0u);
    CHECK(SoundockRingRequiredSize(7u) == 0u);
    TestRing ring = TestRingCreate(8u);
    CHECK(SoundockRingInitialize(ring.mapping, ring.size, 8u, 0u) ==
          kSoundockRingStatusInvalidArgument);
    CHECK(SoundockRingInitialize((uint8_t *)ring.mapping + 1u, ring.size - 1u, 8u, 1u) ==
          kSoundockRingStatusInvalidArgument);
    TestRingDestroy(ring);
}

static void TestRingTrimToFillBoundaries(void)
{
    TestRing ring = TestRingCreate(64u);
    float input[32u * 2u];
    float output[8u * 2u];
    FillFrames(input, 32u, 3000u);
    CHECK(SoundockRingWrite(
        ring.mapping, ring.size, TEST_GENERATION, input, 32u).frames == 32u);

    SoundockRingResult trim = SoundockRingTrimToFill(
        ring.mapping, ring.size, TEST_GENERATION, 32u);
    CHECK(trim.status == kSoundockRingStatusOK && trim.frames == 0u);
    SoundockRingResult read = SoundockRingRead(
        ring.mapping, ring.size, TEST_GENERATION, output, 8u);
    CHECK(read.status == kSoundockRingStatusOK && read.frames == 8u);
    CheckFrames(output, 8u, 3000u);

    const uint64_t read_before_invalid = atomic_load_explicit(
        &((SoundockRingHeader *)ring.mapping)->consumer.read_frame_index,
        memory_order_acquire);
    trim = SoundockRingTrimToFill(
        ring.mapping, ring.size, TEST_GENERATION, 65u);
    CHECK(trim.status == kSoundockRingStatusInvalidArgument && trim.frames == 0u);
    CHECK(atomic_load_explicit(
        &((SoundockRingHeader *)ring.mapping)->consumer.read_frame_index,
        memory_order_acquire) == read_before_invalid);

    trim = SoundockRingTrimToFill(
        ring.mapping, ring.size, TEST_GENERATION + 1u, 8u);
    CHECK(trim.status == kSoundockRingStatusGenerationMismatch && trim.frames == 0u);
    CHECK(atomic_load_explicit(
        &((SoundockRingHeader *)ring.mapping)->consumer.read_frame_index,
        memory_order_acquire) == read_before_invalid);

    trim = SoundockRingTrimToFill(
        ring.mapping, ring.size, TEST_GENERATION, 8u);
    CHECK(trim.status == kSoundockRingStatusOK && trim.frames == 16u);
    CHECK(SoundockRingFillFrames((const SoundockRingHeader *)ring.mapping) == 8u);
    TestRingDestroy(ring);
}

static void TestTapRingLifecycle(void)
{
    const uint32_t capacity = 16384u;
    SoundockTapRing *ring = SoundockTapRingCreate(capacity);
    CHECK(ring != NULL);
    if(ring == NULL)
    {
        return;
    }
    float *input = malloc((size_t)capacity * 2u * sizeof(float));
    float output[512u * 2u];
    CHECK(input != NULL);
    if(input != NULL)
    {
        FillFrames(input, capacity, 7000u);
        CHECK(SoundockTapRingWriteFrames(ring, input, capacity) == capacity);
        CHECK(SoundockTapRingWriteFrames(ring, input, 8u) == 0u);
        CHECK(SoundockTapRingReadFrames(ring, output, 512u) == 512u);
        CheckFrames(output, 512u, 7000u + capacity - 4096u);
        const SoundockAppRingStats before = SoundockTapRingGetStats(ring);
        CHECK(before.fill_frames == 4096u - 512u);
        CHECK(before.discarded_frames == capacity - 4096u);
        CHECK(before.overrun_frames == 8u);

        CHECK(SoundockTapRingReset(ring));
        const SoundockAppRingStats after = SoundockTapRingGetStats(ring);
        CHECK(after.generation != before.generation && after.fill_frames == 0u);
        CHECK(after.overrun_frames == 0u && after.underrun_frames == 0u &&
              after.discarded_frames == 0u);
        CHECK(SoundockTapRingReadFrames(ring, output, 512u) == 0u);
        free(input);
    }
    SoundockTapRingDestroy(ring);
}

int main(void)
{
    TestFullEmptyAndOversize();
    TestWrapAndPartialUnderrun();
    TestConcurrentStress();
    TestABIAndGenerationRejection();
    TestInvalidInitialization();
    TestRingTrimToFillBoundaries();
    TestTapRingLifecycle();

    if(gFailures != 0u)
    {
        fprintf(stderr, "%u ring buffer test assertion(s) failed\n", gFailures);
        return 1;
    }
    puts("Soundock ring buffer tests passed");
    return 0;
}
