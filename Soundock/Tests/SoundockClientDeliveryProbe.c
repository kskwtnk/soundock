// Manual HAL probe for client-specific input delivery. The Debug driver emits
// a stable two-channel signature derived only from inClientID; no app routing,
// process tap, helper PCM, or microphone participates in this test.
#include <CoreAudio/CoreAudio.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../Shared/SoundockClientDeliveryProbe.h"

#define SOUNDOCK_PROBE_RATE 48000u

typedef struct SoundockProbeRecording
{
    float *samples;
    uint32_t capacity_frames;
    _Atomic(uint32_t) used_frames;
} SoundockProbeRecording;

static void SoundockProbeCheck(OSStatus status, const char *operation)
{
    if(status != noErr)
    {
        fprintf(stderr, "%s failed: OSStatus %d\n", operation, (int)status);
        exit(1);
    }
}

static AudioDeviceID SoundockProbeDevice(void)
{
    CFStringRef uid = CFSTR("com.kskwtnk.soundock.device.dev");
    AudioDeviceID device = kAudioObjectUnknown;
    AudioObjectPropertyAddress address = {
        kAudioHardwarePropertyTranslateUIDToDevice,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain
    };
    UInt32 size = sizeof(device);
    SoundockProbeCheck(
        AudioObjectGetPropertyData(
            kAudioObjectSystemObject, &address, sizeof(uid), &uid, &size, &device),
        "translate Soundock Dev UID");
    if(device == kAudioObjectUnknown)
    {
        fprintf(stderr, "Soundock Dev Virtual Device is not installed.\n");
        exit(1);
    }
    return device;
}

static OSStatus SoundockProbeCapture(
    AudioDeviceID device,
    const AudioTimeStamp *now,
    const AudioBufferList *input,
    const AudioTimeStamp *input_time,
    AudioBufferList *output,
    const AudioTimeStamp *output_time,
    void *context)
{
    (void)device;
    (void)now;
    (void)input_time;
    (void)output;
    (void)output_time;
    SoundockProbeRecording *recording = context;
    if(input == NULL || input->mNumberBuffers != 1u ||
       input->mBuffers[0].mNumberChannels != 2u || input->mBuffers[0].mData == NULL)
    {
        return noErr;
    }
    uint32_t used = atomic_load_explicit(
        &recording->used_frames, memory_order_relaxed);
    uint32_t frames = input->mBuffers[0].mDataByteSize /
        (2u * (uint32_t)sizeof(float));
    if(frames > recording->capacity_frames - used)
    {
        frames = recording->capacity_frames - used;
    }
    memcpy(
        recording->samples + (size_t)used * 2u,
        input->mBuffers[0].mData,
        (size_t)frames * 2u * sizeof(float));
    atomic_store_explicit(
        &recording->used_frames, used + frames, memory_order_release);
    return noErr;
}

static int SoundockProbeSetMode(const char *argument)
{
	if(strcmp(argument, "read-input") != 0 &&
	   strcmp(argument, "process-input-in-place") != 0 &&
	   strcmp(argument, "process-input-out-of-place") != 0 &&
	   strcmp(argument, "off") != 0)
	{
		fprintf(stderr, "unknown mode: %s\n", argument);
		return 1;
	}
	CFStringRef mode = CFStringCreateWithCString(
		NULL, argument, kCFStringEncodingUTF8);
	if(mode == NULL)
	{
		return 1;
	}
    AudioObjectPropertyAddress address = {
        SOUNDOCK_CLIENT_DELIVERY_PROBE_PROPERTY,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain
	};
	AudioDeviceID device = SoundockProbeDevice();
	if(!AudioObjectHasProperty(device, &address))
	{
		fprintf(stderr,
			"Soundock Dev driver does not publish the client delivery probe property.\n");
		CFRelease(mode);
		return 1;
	}
	SoundockProbeCheck(
		AudioObjectSetPropertyData(
			device, &address, 0u, NULL, sizeof(CFStringRef), &mode),
		"set client delivery probe mode");
	CFStringRef observed = NULL;
	UInt32 size = sizeof(observed);
    SoundockProbeCheck(
        AudioObjectGetPropertyData(
            device, &address, 0u, NULL, &size, &observed),
        "read client delivery probe mode");
	if(observed == NULL || CFStringCompare(observed, mode, 0) != kCFCompareEqualTo)
	{
		fprintf(stderr, "probe mode mismatch after setting %s\n", argument);
		if(observed != NULL)
		{
			CFRelease(observed);
		}
		CFRelease(mode);
		return 1;
	}
	CFRelease(observed);
	CFRelease(mode);
	printf("mode: %s\n", argument);
    return 0;
}

static int SoundockProbeRecord(const char *path, const char *seconds_argument)
{
    char *end = NULL;
    unsigned long seconds = strtoul(seconds_argument, &end, 10);
    if(end == seconds_argument || *end != '\0' || seconds < 3u || seconds > 30u)
    {
        fprintf(stderr, "seconds must be between 3 and 30\n");
        return 1;
    }
    SoundockProbeRecording recording = { 0 };
    recording.capacity_frames = (uint32_t)seconds * SOUNDOCK_PROBE_RATE;
    recording.samples = calloc(
        (size_t)recording.capacity_frames * 2u, sizeof(float));
    if(recording.samples == NULL)
    {
        return 1;
    }
    atomic_init(&recording.used_frames, 0u);

    AudioDeviceID device = SoundockProbeDevice();
    AudioDeviceIOProcID io_proc = NULL;
    SoundockProbeCheck(
        AudioDeviceCreateIOProcID(
            device, SoundockProbeCapture, &recording, &io_proc),
        "create delivery probe IOProc");
    SoundockProbeCheck(AudioDeviceStart(device, io_proc), "start delivery probe IOProc");
    fprintf(stderr, "PID %d recording client signature for %lu seconds\n", getpid(), seconds);
    sleep((unsigned)seconds);
    SoundockProbeCheck(AudioDeviceStop(device, io_proc), "stop delivery probe IOProc");
    SoundockProbeCheck(
        AudioDeviceDestroyIOProcID(device, io_proc),
        "destroy delivery probe IOProc");

    FILE *file = fopen(path, "wb");
    if(file == NULL)
    {
        perror(path);
        free(recording.samples);
        return 1;
    }
    const uint32_t frames = atomic_load_explicit(
        &recording.used_frames, memory_order_acquire);
    const size_t written = fwrite(
        recording.samples, 2u * sizeof(float), frames, file);
    fclose(file);
    free(recording.samples);
    if(written != frames)
    {
        fprintf(stderr, "short write: %zu of %u frames\n", written, frames);
        return 1;
    }
    fprintf(stderr, "%s: %u stereo frames\n", path, frames);
    return 0;
}

int main(int argc, char **argv)
{
    if(argc == 3 && strcmp(argv[1], "mode") == 0)
    {
        return SoundockProbeSetMode(argv[2]);
    }
    if(argc == 4 && strcmp(argv[1], "record") == 0)
    {
        return SoundockProbeRecord(argv[2], argv[3]);
    }
    fprintf(stderr,
        "usage: %s mode off|read-input|process-input-in-place|process-input-out-of-place\n"
        "       %s record output.f32 seconds\n",
        argv[0], argv[0]);
    return 1;
}
