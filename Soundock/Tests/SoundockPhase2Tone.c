#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#define SAMPLE_RATE UINT32_C(48000)
#define CHANNELS UINT16_C(2)
#define DURATION_SECONDS UINT32_C(10)

static void WriteU16LE(FILE *file, uint16_t value)
{
    const uint8_t bytes[2] = { (uint8_t)value, (uint8_t)(value >> 8u) };
    (void)fwrite(bytes, sizeof(bytes), 1u, file);
}

static void WriteU32LE(FILE *file, uint32_t value)
{
    const uint8_t bytes[4] = {
        (uint8_t)value,
        (uint8_t)(value >> 8u),
        (uint8_t)(value >> 16u),
        (uint8_t)(value >> 24u)
    };
    (void)fwrite(bytes, sizeof(bytes), 1u, file);
}

static void WriteFloat32LE(FILE *file, float value)
{
    union {
        float sample;
        uint32_t bits;
    } encoded = { .sample = value };
    WriteU32LE(file, encoded.bits);
}

int main(int argc, char **argv)
{
    if(argc != 2)
    {
        fprintf(stderr, "Usage: %s /path/to/output.wav\n", argv[0]);
        return EXIT_FAILURE;
    }

    const uint32_t frame_count = SAMPLE_RATE * DURATION_SECONDS;
    const uint32_t bytes_per_frame = CHANNELS * (uint32_t)sizeof(float);
    const uint32_t data_size = frame_count * bytes_per_frame;
    FILE *file = fopen(argv[1], "wb");
    if(file == NULL)
    {
        perror("fopen");
        return EXIT_FAILURE;
    }

    (void)fwrite("RIFF", 4u, 1u, file);
    WriteU32LE(file, 36u + data_size);
    (void)fwrite("WAVEfmt ", 8u, 1u, file);
    WriteU32LE(file, 16u);
    WriteU16LE(file, 3u);
    WriteU16LE(file, CHANNELS);
    WriteU32LE(file, SAMPLE_RATE);
    WriteU32LE(file, SAMPLE_RATE * bytes_per_frame);
    WriteU16LE(file, (uint16_t)bytes_per_frame);
    WriteU16LE(file, 32u);
    (void)fwrite("data", 4u, 1u, file);
    WriteU32LE(file, data_size);

    const double two_pi = 6.28318530717958647692;
    for(uint32_t frame = 0u; frame < frame_count; ++frame)
    {
        const double time = (double)frame / (double)SAMPLE_RATE;
        const float left = frame < SAMPLE_RATE || frame >= 2u * SAMPLE_RATE
            ? (float)(0.2 * sin(two_pi * 440.0 * time)) : 0.0f;
        const float right = frame >= SAMPLE_RATE
            ? (float)(0.2 * sin(two_pi * 660.0 * time)) : 0.0f;
        WriteFloat32LE(file, left);
        WriteFloat32LE(file, right);
    }

    if(fclose(file) != 0)
    {
        perror("fclose");
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
