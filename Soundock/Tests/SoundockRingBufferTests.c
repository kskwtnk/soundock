#include "SoundockDriverRingEndpoint.h"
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

static void TestABILayout(void)
{
    CHECK(sizeof(SoundockRingMetadata) == 128u);
    CHECK(sizeof(SoundockRingProducerState) == 128u);
    CHECK(sizeof(SoundockRingConsumerState) == 128u);
    CHECK(sizeof(SoundockRingHeader) == 384u);
    CHECK(_Alignof(SoundockRingMetadata) == 8u);
    CHECK(_Alignof(SoundockRingProducerState) == 128u);
    CHECK(_Alignof(SoundockRingConsumerState) == 128u);
    CHECK(_Alignof(SoundockRingHeader) == 128u);
    CHECK(offsetof(SoundockRingMetadata, magic) == 0u);
    CHECK(offsetof(SoundockRingMetadata, abi_version) == 4u);
    CHECK(offsetof(SoundockRingMetadata, header_size) == 6u);
    CHECK(offsetof(SoundockRingMetadata, capacity_frames) == 8u);
    CHECK(offsetof(SoundockRingMetadata, channels) == 12u);
    CHECK(offsetof(SoundockRingMetadata, sample_format) == 14u);
    CHECK(offsetof(SoundockRingMetadata, bytes_per_frame) == 16u);
    CHECK(offsetof(SoundockRingMetadata, generation) == 24u);
    CHECK(offsetof(SoundockRingMetadata, payload_offset) == 32u);
    CHECK(offsetof(SoundockRingMetadata, mapped_size) == 40u);
    CHECK(offsetof(SoundockRingHeader, producer) == 128u);
    CHECK(offsetof(SoundockRingHeader, consumer) == 256u);
    CHECK(offsetof(SoundockRingProducerState, write_frame_index) == 0u);
    CHECK(offsetof(SoundockRingProducerState, overrun_frames) == 8u);
    CHECK(offsetof(SoundockRingConsumerState, read_frame_index) == 0u);
    CHECK(offsetof(SoundockRingConsumerState, underrun_frames) == 8u);
    CHECK(offsetof(SoundockRingConsumerState, discarded_frames) == 16u);
}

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

static void TestCallbackSizes(void)
{
    static const uint32_t sizes[] = { 64u, 128u, 256u, 512u, 1024u };
    TestRing ring = TestRingCreate(2048u);
    float *input = malloc(1024u * 2u * sizeof(float));
    float *output = malloc(1024u * 2u * sizeof(float));
    if(input == NULL || output == NULL)
    {
        fprintf(stderr, "Unable to allocate callback test buffers\n");
        free(input);
        free(output);
        TestRingDestroy(ring);
        exit(2);
    }

    for(size_t index = 0u; index < sizeof(sizes) / sizeof(sizes[0]); ++index)
    {
        const uint32_t frames = sizes[index];
        FillFrames(input, frames, (uint32_t)index * 2000u);
        memset(output, 0, (size_t)frames * 2u * sizeof(float));
        SoundockRingResult write_result = SoundockRingWrite(
            ring.mapping, ring.size, TEST_GENERATION, input, frames);
        SoundockRingResult read_result = SoundockRingRead(
            ring.mapping, ring.size, TEST_GENERATION, output, frames);
        CHECK(write_result.status == kSoundockRingStatusOK && write_result.frames == frames);
        CHECK(read_result.status == kSoundockRingStatusOK && read_result.frames == frames);
        CheckFrames(output, frames, (uint32_t)index * 2000u);
        CHECK(SoundockRingFillFrames((SoundockRingHeader *)ring.mapping) == 0u);
    }

    free(input);
    free(output);
    TestRingDestroy(ring);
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

static void TestMonotonicIndexIntegerWrap(void)
{
    TestRing ring = TestRingCreate(8u);
    SoundockRingHeader *header = ring.mapping;
    const uint64_t starting_index = UINT64_MAX - 2u;
    float input[8];
    float output[8] = { 0.0f };
    FillFrames(input, 4u, 700u);
    atomic_store(&header->producer.write_frame_index, starting_index);
    atomic_store(&header->consumer.read_frame_index, starting_index);

    SoundockRingResult write = SoundockRingWrite(
        ring.mapping, ring.size, TEST_GENERATION, input, 4u);
    CHECK(write.status == kSoundockRingStatusOK && write.frames == 4u);
    CHECK(atomic_load(&header->producer.write_frame_index) == 1u);
    CHECK(SoundockRingFillFrames(header) == 4u);

    SoundockRingResult read = SoundockRingRead(
        ring.mapping, ring.size, TEST_GENERATION, output, 4u);
    CHECK(read.status == kSoundockRingStatusOK && read.frames == 4u);
    CHECK(atomic_load(&header->consumer.read_frame_index) == 1u);
    CHECK(SoundockRingFillFrames(header) == 0u);
    CheckFrames(output, 4u, 700u);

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

static void TestDriverRingEndpoint(void)
{
    TestRing ring = TestRingCreate(64u);
    SoundockDriverRingEndpoint endpoint;
    SoundockDriverRingEndpointInitialize(&endpoint);

    float input[8];
    float output[8] = { 0.0f };
    FillFrames(input, 4u, 500u);

    SoundockRingResult unpublished = SoundockDriverRingEndpointWrite(&endpoint, input, 4u);
    CHECK(unpublished.status == kSoundockRingStatusInvalidArgument && unpublished.frames == 0u);
    unpublished = SoundockDriverRingEndpointRead(&endpoint, output, 4u);
    CHECK(unpublished.status == kSoundockRingStatusInvalidArgument && unpublished.frames == 0u);

    SoundockDriverRingMapping invalid = {
        .address = ring.mapping,
        .mapped_size = ring.size,
        .generation = TEST_GENERATION + 1u
    };
    CHECK(SoundockDriverRingEndpointPublish(&endpoint, &invalid) ==
          kSoundockRingStatusGenerationMismatch);

    SoundockDriverRingMapping mapping = {
        .address = ring.mapping,
        .mapped_size = ring.size,
        .generation = TEST_GENERATION
    };
    CHECK(SoundockDriverRingEndpointPublish(&endpoint, &mapping) == kSoundockRingStatusOK);

    SoundockRingResult write = SoundockDriverRingEndpointWrite(&endpoint, input, 4u);
    CHECK(write.status == kSoundockRingStatusOK && write.frames == 4u);
    SoundockRingResult read = SoundockRingRead(
        ring.mapping, ring.size, TEST_GENERATION, output, 4u);
    CHECK(read.status == kSoundockRingStatusOK && read.frames == 4u);
    CheckFrames(output, 4u, 500u);

    CHECK(SoundockRingWrite(
        ring.mapping, ring.size, TEST_GENERATION, input, 3u).frames == 3u);
    memset(output, 0, sizeof(output));
    SoundockRingResult endpoint_read = SoundockDriverRingEndpointRead(&endpoint, output, 4u);
    CHECK(endpoint_read.status == kSoundockRingStatusInsufficientSpace &&
          endpoint_read.frames == 3u);
    CheckFrames(output, 3u, 500u);

    SoundockDriverRingEndpointUnpublish(&endpoint);
    SoundockRingResult after_unpublish = SoundockDriverRingEndpointWrite(&endpoint, input, 4u);
    CHECK(after_unpublish.status == kSoundockRingStatusInvalidArgument &&
          after_unpublish.frames == 0u);
    after_unpublish = SoundockDriverRingEndpointRead(&endpoint, output, 4u);
    CHECK(after_unpublish.status == kSoundockRingStatusInvalidArgument &&
          after_unpublish.frames == 0u);
    SoundockDriverRingEndpointWaitForQuiescence(&endpoint);

    TestRingDestroy(ring);
}

static void TestDriverReadInputSilence(void)
{
    TestRing ring = TestRingCreate(64u);
    SoundockDriverRingEndpoint endpoint;
    SoundockDriverRingEndpointInitialize(&endpoint);
    float input[6];
    float output[8];
    FillFrames(input, 3u, 1200u);
    for(size_t index = 0u; index < 8u; ++index)
    {
        output[index] = 99.0f;
    }

    SoundockRingResult result = SoundockDriverRingEndpointReadWithSilence(
        &endpoint, output, 4u);
    CHECK(result.frames == 0u);
    for(size_t index = 0u; index < 8u; ++index)
    {
        CHECK(output[index] == 0.0f);
    }

    SoundockDriverRingMapping mapping = {
        .address = ring.mapping,
        .mapped_size = ring.size,
        .generation = TEST_GENERATION
    };
    CHECK(SoundockDriverRingEndpointPublish(&endpoint, &mapping) == kSoundockRingStatusOK);
    CHECK(SoundockRingWrite(
        ring.mapping, ring.size, TEST_GENERATION, input, 3u).frames == 3u);
    result = SoundockDriverRingEndpointReadWithSilence(&endpoint, output, 4u);
    CHECK(result.frames == 3u);
    CheckFrames(output, 3u, 1200u);
    CHECK(output[6] == 0.0f && output[7] == 0.0f);

    SoundockDriverRingEndpointUnpublish(&endpoint);
    SoundockDriverRingEndpointWaitForQuiescence(&endpoint);
    TestRingDestroy(ring);
}

static void TestDriverReadInputDropsStaleBacklog(void)
{
    TestRing ring = TestRingCreate(64u);
    SoundockDriverRingEndpoint endpoint;
    SoundockDriverRingEndpointInitialize(&endpoint);
    float input[64u * 2u];
    float output[8u * 2u];
    FillFrames(input, 64u, 2000u);

    SoundockDriverRingMapping mapping = {
        .address = ring.mapping,
        .mapped_size = ring.size,
        .generation = TEST_GENERATION
    };
    CHECK(SoundockDriverRingEndpointPublish(&endpoint, &mapping) == kSoundockRingStatusOK);
    CHECK(SoundockRingWrite(
        ring.mapping, ring.size, TEST_GENERATION, input, 64u).frames == 64u);

    SoundockRingResult result = SoundockDriverRingEndpointReadWithSilenceAndTargetFill(
        &endpoint, output, 8u, 16u);
    CHECK(result.status == kSoundockRingStatusOK && result.frames == 8u);
    CheckFrames(output, 8u, 2048u);
    CHECK(SoundockRingFillFrames((const SoundockRingHeader *)ring.mapping) == 8u);
    CHECK(atomic_load_explicit(
        &((SoundockRingHeader *)ring.mapping)->consumer.discarded_frames,
        memory_order_acquire) == 48u);

    SoundockDriverRingEndpointUnpublish(&endpoint);
    SoundockDriverRingEndpointWaitForQuiescence(&endpoint);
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

static void TestDriverReadInputRecoversProducerHeadroom(void)
{
    TestRing ring = TestRingCreate(64u);
    SoundockDriverRingEndpoint endpoint;
    SoundockDriverRingEndpointInitialize(&endpoint);
    float input[64u * 2u];
    float output[8u * 2u];
    FillFrames(input, 64u, 4000u);
    SoundockDriverRingMapping mapping = {
        .address = ring.mapping,
        .mapped_size = ring.size,
        .generation = TEST_GENERATION
    };
    CHECK(SoundockDriverRingEndpointPublish(&endpoint, &mapping) == kSoundockRingStatusOK);
    CHECK(SoundockRingWrite(
        ring.mapping, ring.size, TEST_GENERATION, input, 64u).frames == 64u);

    CHECK(SoundockDriverRingEndpointReadWithSilenceAndTargetFill(
        &endpoint, output, 8u, 16u).frames == 8u);
    const uint64_t overrun_before = atomic_load_explicit(
        &((SoundockRingHeader *)ring.mapping)->producer.overrun_frames,
        memory_order_acquire);
    for(uint32_t cycle = 0u; cycle < 256u; ++cycle)
    {
        FillFrames(input, 8u, 5000u + cycle * 8u);
        CHECK(SoundockRingWrite(
            ring.mapping, ring.size, TEST_GENERATION, input, 8u).frames == 8u);
        CHECK(SoundockDriverRingEndpointReadWithSilenceAndTargetFill(
            &endpoint, output, 8u, 16u).frames == 8u);
        CHECK(SoundockRingFillFrames((const SoundockRingHeader *)ring.mapping) <= 16u);
    }
    CHECK(atomic_load_explicit(
        &((SoundockRingHeader *)ring.mapping)->producer.overrun_frames,
        memory_order_acquire) == overrun_before);

    SoundockDriverRingEndpointUnpublish(&endpoint);
    SoundockDriverRingEndpointWaitForQuiescence(&endpoint);
    TestRingDestroy(ring);
}

static void TestTapRingLifecycle(void)
{
    CHECK(SoundockTapRingCreate(3u) == NULL);
    SoundockTapRing *ring = SoundockTapRingCreate(64u);
    CHECK(ring != NULL);
    if(ring == NULL)
    {
        return;
    }

    float input[64u * 2u];
    float output[8u * 2u];
    FillFrames(input, 64u, 6000u);
    CHECK(SoundockTapRingWriteFrames(ring, input, 64u) == 64u);
    CHECK(SoundockTapRingWriteFrames(ring, input, 8u) == 0u);
    SoundockAppRingStats stats = SoundockTapRingGetStats(ring);
    CHECK(stats.generation == 1u && stats.fill_frames == 64u);
    CHECK(stats.overrun_frames == 8u);

    CHECK(SoundockTapRingReadFrames(ring, output, 8u) == 8u);
    CheckFrames(output, 8u, 6000u);
    stats = SoundockTapRingGetStats(ring);
    CHECK(stats.fill_frames == 56u);
    CHECK(stats.write_frame_index == 64u && stats.read_frame_index == 8u);

    CHECK(SoundockTapRingReset(ring));
    stats = SoundockTapRingGetStats(ring);
    CHECK(stats.generation == 2u && stats.fill_frames == 0u);
    CHECK(stats.overrun_frames == 0u && stats.underrun_frames == 0u);
    CHECK(stats.write_frame_index == 0u && stats.read_frame_index == 0u);
    CHECK(SoundockTapRingReadFrames(ring, output, 8u) == 0u);
    SoundockTapRingDestroy(ring);
}

static void TestTapRingDropsStartupBacklog(void)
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
        CHECK(SoundockTapRingReadFrames(ring, output, 512u) == 512u);
        CheckFrames(output, 512u, 7000u + capacity - 4096u);
        const SoundockAppRingStats stats = SoundockTapRingGetStats(ring);
        CHECK(stats.fill_frames == 4096u - 512u);
        CHECK(stats.discarded_frames == capacity - 4096u);
        free(input);
    }
    SoundockTapRingDestroy(ring);
}

typedef struct EndpointStressContext {
    SoundockDriverRingEndpoint *endpoint;
    _Atomic(bool) stop;
    _Atomic(uint64_t) iterations;
    float frames[128u * 2u];
} EndpointStressContext;

static void *EndpointStressWriter(void *raw_context)
{
    EndpointStressContext *context = raw_context;
    while(!atomic_load_explicit(&context->stop, memory_order_acquire))
    {
        (void)SoundockDriverRingEndpointWrite(context->endpoint, context->frames, 128u);
        (void)atomic_fetch_add_explicit(&context->iterations, 1u, memory_order_relaxed);
    }
    return NULL;
}

static void TestEndpointConcurrentRevoke(void)
{
    TestRing ring = TestRingCreate(256u);
    SoundockDriverRingEndpoint endpoint;
    SoundockDriverRingEndpointInitialize(&endpoint);
    SoundockDriverRingMapping mapping = {
        .address = ring.mapping,
        .mapped_size = ring.size,
        .generation = TEST_GENERATION
    };
    CHECK(SoundockDriverRingEndpointPublish(&endpoint, &mapping) == kSoundockRingStatusOK);

    EndpointStressContext context = { .endpoint = &endpoint };
    atomic_init(&context.stop, false);
    atomic_init(&context.iterations, 0u);
    FillFrames(context.frames, 128u, 900u);

    pthread_t writer;
    const int writer_status = pthread_create(&writer, NULL, EndpointStressWriter, &context);
    CHECK(writer_status == 0);
    if(writer_status != 0)
    {
        SoundockDriverRingEndpointUnpublish(&endpoint);
        SoundockDriverRingEndpointWaitForQuiescence(&endpoint);
        TestRingDestroy(ring);
        return;
    }
    struct timespec deadline;
    CHECK(clock_gettime(CLOCK_MONOTONIC, &deadline) == 0);
    deadline.tv_sec += 5;
    while(atomic_load_explicit(&context.iterations, memory_order_acquire) < 1000u)
    {
        struct timespec now;
        if(clock_gettime(CLOCK_MONOTONIC, &now) != 0 || now.tv_sec >= deadline.tv_sec)
        {
            CHECK(false);
            atomic_store_explicit(&context.stop, true, memory_order_release);
            CHECK(pthread_join(writer, NULL) == 0);
            SoundockDriverRingEndpointUnpublish(&endpoint);
            SoundockDriverRingEndpointWaitForQuiescence(&endpoint);
            TestRingDestroy(ring);
            return;
        }
        sched_yield();
    }

    SoundockDriverRingEndpointUnpublish(&endpoint);
    SoundockDriverRingEndpointWaitForQuiescence(&endpoint);
    TestRingDestroy(ring);

    const uint64_t target = atomic_load_explicit(
        &context.iterations,
        memory_order_acquire
    ) + 10000u;
    while(atomic_load_explicit(&context.iterations, memory_order_acquire) < target)
    {
        struct timespec now;
        if(clock_gettime(CLOCK_MONOTONIC, &now) != 0 || now.tv_sec >= deadline.tv_sec)
        {
            CHECK(false);
            break;
        }
        sched_yield();
    }
    atomic_store_explicit(&context.stop, true, memory_order_release);
    CHECK(pthread_join(writer, NULL) == 0);
}

int main(void)
{
    TestABILayout();
    TestCallbackSizes();
    TestFullEmptyAndOversize();
    TestWrapAndPartialUnderrun();
    TestMonotonicIndexIntegerWrap();
    TestConcurrentStress();
    TestABIAndGenerationRejection();
    TestInvalidInitialization();
    TestDriverRingEndpoint();
    TestDriverReadInputSilence();
    TestDriverReadInputDropsStaleBacklog();
    TestRingTrimToFillBoundaries();
    TestDriverReadInputRecoversProducerHeadroom();
    TestTapRingLifecycle();
    TestTapRingDropsStartupBacklog();
    TestEndpointConcurrentRevoke();

    if(gFailures != 0u)
    {
        fprintf(stderr, "%u ring buffer test assertion(s) failed\n", gFailures);
        return 1;
    }
    puts("Soundock ring buffer tests passed");
    return 0;
}
