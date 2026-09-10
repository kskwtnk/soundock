// Manual HAL probe for client-specific input delivery. The Debug driver emits
// a stable two-channel signature derived only from inClientID; no app routing,
// process tap, helper PCM, or microphone participates in this test.
#include <AudioToolbox/AudioToolbox.h>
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
    float render_scratch[4096u * 2u];
    uint32_t capacity_frames;
    _Atomic(uint32_t) used_frames;
    AudioUnit unit;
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

static void SoundockProbeStore(
    SoundockProbeRecording *recording,
    const AudioBufferList *input)
{
    if(input == NULL || input->mNumberBuffers != 1u ||
       input->mBuffers[0].mNumberChannels != 2u || input->mBuffers[0].mData == NULL)
    {
        return;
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
}

static OSStatus SoundockProbeLegacyCapture(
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
    SoundockProbeStore(context, input);
    return noErr;
}

static OSStatus SoundockProbeAUHALCapture(
    void *context,
    AudioUnitRenderActionFlags *flags,
    const AudioTimeStamp *timestamp,
    UInt32 bus,
    UInt32 frames,
    AudioBufferList *output)
{
    (void)bus;
    (void)output;
    SoundockProbeRecording *recording = context;
    if(frames > 4096u || recording->unit == NULL)
    {
        return noErr;
    }
    AudioBufferList input = {
        .mNumberBuffers = 1u,
        .mBuffers = {{
            .mNumberChannels = 2u,
            .mDataByteSize = frames * 2u * (UInt32)sizeof(float),
            .mData = recording->render_scratch
        }}
    };
    const OSStatus status = AudioUnitRender(
        recording->unit, flags, timestamp, 1u, frames, &input);
    if(status == noErr)
    {
        SoundockProbeStore(recording, &input);
    }
    return status;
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

static void SoundockProbeRecordLegacy(
    AudioDeviceID device,
    SoundockProbeRecording *recording,
    unsigned seconds)
{
    AudioDeviceIOProcID io_proc = NULL;
    SoundockProbeCheck(
        AudioDeviceCreateIOProcID(
            device, SoundockProbeLegacyCapture, recording, &io_proc),
        "create legacy delivery probe IOProc");
    SoundockProbeCheck(AudioDeviceStart(device, io_proc), "start legacy delivery probe IOProc");
    sleep(seconds);
    SoundockProbeCheck(AudioDeviceStop(device, io_proc), "stop legacy delivery probe IOProc");
    SoundockProbeCheck(
        AudioDeviceDestroyIOProcID(device, io_proc),
        "destroy legacy delivery probe IOProc");
}

static void SoundockProbeRecordAUHAL(
    AudioDeviceID device,
    SoundockProbeRecording *recording,
    unsigned seconds)
{
    AudioComponentDescription description = {
        kAudioUnitType_Output,
        kAudioUnitSubType_HALOutput,
        kAudioUnitManufacturer_Apple,
        0u,
        0u
    };
    AudioComponent component = AudioComponentFindNext(NULL, &description);
    if(component == NULL)
    {
        fprintf(stderr, "AUHAL component is unavailable\n");
        exit(1);
    }
    SoundockProbeCheck(
        AudioComponentInstanceNew(component, &recording->unit),
        "create AUHAL delivery probe unit");
    UInt32 enabled = 1u;
    UInt32 disabled = 0u;
    SoundockProbeCheck(
        AudioUnitSetProperty(
            recording->unit, kAudioOutputUnitProperty_EnableIO,
            kAudioUnitScope_Input, 1u, &enabled, sizeof(enabled)),
        "enable AUHAL input");
    SoundockProbeCheck(
        AudioUnitSetProperty(
            recording->unit, kAudioOutputUnitProperty_EnableIO,
            kAudioUnitScope_Output, 0u, &disabled, sizeof(disabled)),
        "disable AUHAL output");
    SoundockProbeCheck(
        AudioUnitSetProperty(
            recording->unit, kAudioOutputUnitProperty_CurrentDevice,
            kAudioUnitScope_Global, 0u, &device, sizeof(device)),
        "select Soundock Dev for AUHAL");
    AudioStreamBasicDescription format = {
        SOUNDOCK_PROBE_RATE,
        kAudioFormatLinearPCM,
        kAudioFormatFlagsNativeFloatPacked,
        2u * (UInt32)sizeof(float),
        1u,
        2u * (UInt32)sizeof(float),
        2u,
        8u * (UInt32)sizeof(float),
        0u
    };
    SoundockProbeCheck(
        AudioUnitSetProperty(
            recording->unit, kAudioUnitProperty_StreamFormat,
            kAudioUnitScope_Output, 1u, &format, sizeof(format)),
        "set AUHAL client format");
    AURenderCallbackStruct callback = {
        SoundockProbeAUHALCapture,
        recording
    };
    SoundockProbeCheck(
        AudioUnitSetProperty(
            recording->unit, kAudioOutputUnitProperty_SetInputCallback,
            kAudioUnitScope_Global, 0u, &callback, sizeof(callback)),
        "set AUHAL input callback");
    SoundockProbeCheck(AudioUnitInitialize(recording->unit), "initialize AUHAL input");
    SoundockProbeCheck(AudioOutputUnitStart(recording->unit), "start AUHAL input");
    sleep(seconds);
    SoundockProbeCheck(AudioOutputUnitStop(recording->unit), "stop AUHAL input");
    SoundockProbeCheck(AudioUnitUninitialize(recording->unit), "uninitialize AUHAL input");
    SoundockProbeCheck(
        AudioComponentInstanceDispose(recording->unit),
        "dispose AUHAL input");
    recording->unit = NULL;
}

static int SoundockProbeRecord(
    const char *api,
    const char *path,
    const char *seconds_argument)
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
    fprintf(stderr, "PID %d recording %s client signature for %lu seconds\n",
        getpid(), api, seconds);
    if(strcmp(api, "legacy") == 0)
    {
        SoundockProbeRecordLegacy(device, &recording, (unsigned)seconds);
    }
    else if(strcmp(api, "auhal") == 0)
    {
        SoundockProbeRecordAUHAL(device, &recording, (unsigned)seconds);
    }
    else
    {
        fprintf(stderr, "unknown client API: %s\n", api);
        free(recording.samples);
        return 1;
    }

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
    if(argc == 5 && strcmp(argv[1], "record") == 0)
    {
        return SoundockProbeRecord(argv[2], argv[3], argv[4]);
    }
    fprintf(stderr,
        "usage: %s mode off|read-input|process-input-in-place|process-input-out-of-place\n"
        "       %s record legacy|auhal output.f32 seconds\n",
        argv[0], argv[0]);
    return 1;
}
