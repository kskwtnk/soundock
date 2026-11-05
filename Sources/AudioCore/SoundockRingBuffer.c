#include "SoundockRingBuffer.h"

#include <limits.h>
#include <string.h>

static bool SoundockRingIsPowerOfTwo(uint32_t value)
{
    return value != 0u && (value & (value - 1u)) == 0u;
}

size_t SoundockRingRequiredSize(uint32_t capacity_frames)
{
    const size_t bytes_per_frame = SOUNDOCK_RING_CHANNELS * sizeof(float);
    if(!SoundockRingIsPowerOfTwo(capacity_frames) ||
       capacity_frames > (SIZE_MAX - sizeof(SoundockRingHeader)) / bytes_per_frame)
    {
        return 0u;
    }
    return sizeof(SoundockRingHeader) + ((size_t)capacity_frames * bytes_per_frame);
}

static SoundockRingStatus SoundockRingValidateInternal(
    const void *mapping,
    size_t mapped_size,
    uint64_t expected_generation,
    bool check_lock_free
)
{
    if(mapping == NULL)
    {
        return kSoundockRingStatusInvalidArgument;
    }
    if(mapped_size < sizeof(SoundockRingHeader))
    {
        return kSoundockRingStatusMappingTooSmall;
    }
    if(((uintptr_t)mapping % _Alignof(SoundockRingHeader)) != 0u)
    {
        return kSoundockRingStatusInvalidArgument;
    }

    const SoundockRingHeader *header = (const SoundockRingHeader *)mapping;
    const SoundockRingMetadata *metadata = &header->metadata;
    if(metadata->magic != SOUNDOCK_RING_MAGIC ||
       metadata->abi_version != SOUNDOCK_RING_ABI_VERSION ||
       metadata->header_size != sizeof(SoundockRingHeader) ||
       metadata->channels != SOUNDOCK_RING_CHANNELS ||
       metadata->sample_format != kSoundockRingSampleFormatFloat32Interleaved ||
       metadata->bytes_per_frame != SOUNDOCK_RING_CHANNELS * sizeof(float) ||
       metadata->payload_offset != sizeof(SoundockRingHeader) ||
       !SoundockRingIsPowerOfTwo(metadata->capacity_frames))
    {
        return kSoundockRingStatusABIMismatch;
    }

    const size_t required_size = SoundockRingRequiredSize(metadata->capacity_frames);
    if(required_size == 0u || metadata->mapped_size != required_size)
    {
        return kSoundockRingStatusABIMismatch;
    }
    if(mapped_size < required_size)
    {
        return kSoundockRingStatusMappingTooSmall;
    }
    if(metadata->generation != expected_generation)
    {
        return kSoundockRingStatusGenerationMismatch;
    }
    if(check_lock_free &&
       (!atomic_is_lock_free(&header->producer.write_frame_index) ||
        !atomic_is_lock_free(&header->producer.overrun_frames) ||
        !atomic_is_lock_free(&header->consumer.read_frame_index) ||
        !atomic_is_lock_free(&header->consumer.underrun_frames) ||
        !atomic_is_lock_free(&header->consumer.discarded_frames)))
    {
        return kSoundockRingStatusAtomicNotLockFree;
    }
    return kSoundockRingStatusOK;
}

SoundockRingStatus SoundockRingInitialize(
    void *mapping,
    size_t mapped_size,
    uint32_t capacity_frames,
    uint64_t generation
)
{
    const size_t required_size = SoundockRingRequiredSize(capacity_frames);
    if(mapping == NULL || generation == 0u || required_size == 0u)
    {
        return kSoundockRingStatusInvalidArgument;
    }
    if(((uintptr_t)mapping % _Alignof(SoundockRingHeader)) != 0u)
    {
        return kSoundockRingStatusInvalidArgument;
    }
    if(mapped_size < required_size)
    {
        return kSoundockRingStatusMappingTooSmall;
    }

    memset(mapping, 0, required_size);
    SoundockRingHeader *header = (SoundockRingHeader *)mapping;
    header->metadata.magic = SOUNDOCK_RING_MAGIC;
    header->metadata.abi_version = SOUNDOCK_RING_ABI_VERSION;
    header->metadata.header_size = sizeof(SoundockRingHeader);
    header->metadata.capacity_frames = capacity_frames;
    header->metadata.channels = SOUNDOCK_RING_CHANNELS;
    header->metadata.sample_format = kSoundockRingSampleFormatFloat32Interleaved;
    header->metadata.bytes_per_frame = SOUNDOCK_RING_CHANNELS * sizeof(float);
    header->metadata.generation = generation;
    header->metadata.payload_offset = sizeof(SoundockRingHeader);
    header->metadata.mapped_size = required_size;
    atomic_init(&header->producer.write_frame_index, 0u);
    atomic_init(&header->producer.overrun_frames, 0u);
    atomic_init(&header->consumer.read_frame_index, 0u);
    atomic_init(&header->consumer.underrun_frames, 0u);
    atomic_init(&header->consumer.discarded_frames, 0u);

    return SoundockRingValidate(mapping, mapped_size, generation);
}

SoundockRingStatus SoundockRingValidate(
    const void *mapping,
    size_t mapped_size,
    uint64_t expected_generation
)
{
    return SoundockRingValidateInternal(mapping, mapped_size, expected_generation, true);
}

static void SoundockRingCopyIntoPayload(
    SoundockRingHeader *header,
    uint64_t write_index,
    const float *source,
    uint32_t frame_count
)
{
    const uint32_t capacity = header->metadata.capacity_frames;
    const uint32_t physical_frame = (uint32_t)(write_index & (capacity - 1u));
    const uint32_t first_frames = frame_count < (capacity - physical_frame)
        ? frame_count
        : (capacity - physical_frame);
    const size_t bytes_per_frame = header->metadata.bytes_per_frame;
    uint8_t *payload = (uint8_t *)header + header->metadata.payload_offset;
    memcpy(payload + ((size_t)physical_frame * bytes_per_frame), source,
           (size_t)first_frames * bytes_per_frame);
    if(first_frames < frame_count)
    {
        memcpy(payload, source + ((size_t)first_frames * SOUNDOCK_RING_CHANNELS),
               (size_t)(frame_count - first_frames) * bytes_per_frame);
    }
}

SoundockRingResult SoundockRingWrite(
    void *mapping,
    size_t mapped_size,
    uint64_t expected_generation,
    const float *interleaved_frames,
    uint32_t frame_count
)
{
    SoundockRingResult result = { kSoundockRingStatusOK, 0u };
    if(frame_count > 0u && interleaved_frames == NULL)
    {
        result.status = kSoundockRingStatusInvalidArgument;
        return result;
    }
    result.status = SoundockRingValidateInternal(mapping, mapped_size, expected_generation, false);
    if(result.status != kSoundockRingStatusOK || frame_count == 0u)
    {
        return result;
    }

    SoundockRingHeader *header = (SoundockRingHeader *)mapping;
    const uint64_t write_index = atomic_load_explicit(
        &header->producer.write_frame_index, memory_order_relaxed);
    const uint64_t read_index = atomic_load_explicit(
        &header->consumer.read_frame_index, memory_order_acquire);
    const uint64_t fill_frames = write_index - read_index;
    if(fill_frames > header->metadata.capacity_frames)
    {
        result.status = kSoundockRingStatusCorruptIndices;
        return result;
    }

    const uint64_t available_frames = header->metadata.capacity_frames - fill_frames;
    if(frame_count > available_frames)
    {
        atomic_fetch_add_explicit(
            &header->producer.overrun_frames, frame_count, memory_order_relaxed);
        result.status = kSoundockRingStatusInsufficientSpace;
        return result;
    }

    SoundockRingCopyIntoPayload(header, write_index, interleaved_frames, frame_count);
    atomic_store_explicit(
        &header->producer.write_frame_index, write_index + frame_count, memory_order_release);
    result.frames = frame_count;
    return result;
}

static void SoundockRingCopyFromPayload(
    const SoundockRingHeader *header,
    uint64_t read_index,
    float *destination,
    uint32_t frame_count
)
{
    const uint32_t capacity = header->metadata.capacity_frames;
    const uint32_t physical_frame = (uint32_t)(read_index & (capacity - 1u));
    const uint32_t first_frames = frame_count < (capacity - physical_frame)
        ? frame_count
        : (capacity - physical_frame);
    const size_t bytes_per_frame = header->metadata.bytes_per_frame;
    const uint8_t *payload = (const uint8_t *)header + header->metadata.payload_offset;
    memcpy(destination, payload + ((size_t)physical_frame * bytes_per_frame),
           (size_t)first_frames * bytes_per_frame);
    if(first_frames < frame_count)
    {
        memcpy(destination + ((size_t)first_frames * SOUNDOCK_RING_CHANNELS), payload,
               (size_t)(frame_count - first_frames) * bytes_per_frame);
    }
}

SoundockRingResult SoundockRingRead(
    void *mapping,
    size_t mapped_size,
    uint64_t expected_generation,
    float *interleaved_frames,
    uint32_t requested_frames
)
{
    SoundockRingResult result = { kSoundockRingStatusOK, 0u };
    if(requested_frames > 0u && interleaved_frames == NULL)
    {
        result.status = kSoundockRingStatusInvalidArgument;
        return result;
    }
    result.status = SoundockRingValidateInternal(mapping, mapped_size, expected_generation, false);
    if(result.status != kSoundockRingStatusOK || requested_frames == 0u)
    {
        return result;
    }

    SoundockRingHeader *header = (SoundockRingHeader *)mapping;
    const uint64_t read_index = atomic_load_explicit(
        &header->consumer.read_frame_index, memory_order_relaxed);
    const uint64_t write_index = atomic_load_explicit(
        &header->producer.write_frame_index, memory_order_acquire);
    const uint64_t available_frames = write_index - read_index;
    if(available_frames > header->metadata.capacity_frames)
    {
        result.status = kSoundockRingStatusCorruptIndices;
        return result;
    }

    const uint32_t frames_to_read = available_frames < requested_frames
        ? (uint32_t)available_frames
        : requested_frames;
    if(frames_to_read > 0u)
    {
        SoundockRingCopyFromPayload(header, read_index, interleaved_frames, frames_to_read);
        atomic_store_explicit(
            &header->consumer.read_frame_index, read_index + frames_to_read, memory_order_release);
    }
    // A completely empty ring is expected while the producer is idle. Count
    // only partial callbacks as underruns so an always-running AUHAL consumer
    // does not turn idle silence into millions of false XRUN frames.
    if(frames_to_read < requested_frames)
    {
        if(frames_to_read > 0u)
        {
            atomic_fetch_add_explicit(
                &header->consumer.underrun_frames,
                requested_frames - frames_to_read,
                memory_order_relaxed);
        }
        result.status = kSoundockRingStatusInsufficientSpace;
    }
    result.frames = frames_to_read;
    return result;
}

SoundockRingResult SoundockRingTrimToFill(
    void *mapping,
    size_t mapped_size,
    uint64_t expected_generation,
    uint32_t max_fill_frames
)
{
    SoundockRingResult result = { kSoundockRingStatusOK, 0u };
    result.status = SoundockRingValidateInternal(
        mapping, mapped_size, expected_generation, false);
    if(result.status != kSoundockRingStatusOK)
    {
        return result;
    }

    SoundockRingHeader *header = (SoundockRingHeader *)mapping;
    if(max_fill_frames > header->metadata.capacity_frames)
    {
        result.status = kSoundockRingStatusInvalidArgument;
        return result;
    }
    const uint64_t read_index = atomic_load_explicit(
        &header->consumer.read_frame_index, memory_order_relaxed);
    const uint64_t write_index = atomic_load_explicit(
        &header->producer.write_frame_index, memory_order_acquire);
    const uint64_t available_frames = write_index - read_index;
    if(available_frames > header->metadata.capacity_frames)
    {
        result.status = kSoundockRingStatusCorruptIndices;
        return result;
    }
    if(available_frames > max_fill_frames)
    {
        const uint64_t frames_to_discard = available_frames - max_fill_frames;
        atomic_store_explicit(
            &header->consumer.read_frame_index,
            read_index + frames_to_discard,
            memory_order_release);
        atomic_fetch_add_explicit(
            &header->consumer.discarded_frames,
            frames_to_discard,
            memory_order_relaxed);
        result.frames = (uint32_t)frames_to_discard;
    }
    return result;
}

uint64_t SoundockRingFillFrames(const SoundockRingHeader *header)
{
    if(header == NULL)
    {
        return 0u;
    }
    const uint64_t write_index = atomic_load_explicit(
        &header->producer.write_frame_index, memory_order_acquire);
    const uint64_t read_index = atomic_load_explicit(
        &header->consumer.read_frame_index, memory_order_acquire);
    const uint64_t fill_frames = write_index - read_index;
    return fill_frames <= header->metadata.capacity_frames ? fill_frames : 0u;
}
