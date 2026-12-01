/**
 * @file a8dj-audio.c
 * @brief Inspect the Audio 8 DJ CoreAudio device from outside coreaudiod.
 *
 * The device name is cached by CoreAudio, so it cannot be used to report live
 * state. This queries the properties that actually matter for getting the ring
 * buffer phase right: stream counts, latency, safety offset and running state.
 *
 * Build: scripts/build.sh
 */

#include <CoreAudio/CoreAudio.h>
#include <stdio.h>
#include <string.h>

/**
 * Finds a CoreAudio device by UID by walking the system's device list.
 *
 * Only the first 64 devices are checked.
 *
 * @param uidWanted Device UID to match, e.g. "hnAudio8DJ:0".
 * @return The device's AudioObjectID, or kAudioObjectUnknown if not found.
 */
static AudioObjectID FindDevice(const char *uidWanted)
{
    AudioObjectPropertyAddress addr = {
        kAudioHardwarePropertyDevices,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain,
    };
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &addr, 0, NULL, &size) != noErr)
        return kAudioObjectUnknown;

    UInt32 count = size / sizeof(AudioObjectID);
    AudioObjectID ids[64];
    if (count > 64) count = 64;
    size = count * sizeof(AudioObjectID);
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &addr, 0, NULL, &size, ids) != noErr)
        return kAudioObjectUnknown;

    for (UInt32 i = 0; i < count; i++) {
        CFStringRef uid = NULL;
        UInt32 s = sizeof(uid);
        AudioObjectPropertyAddress ua = { kAudioDevicePropertyDeviceUID,
                                          kAudioObjectPropertyScopeGlobal,
                                          kAudioObjectPropertyElementMain };
        if (AudioObjectGetPropertyData(ids[i], &ua, 0, NULL, &s, &uid) != noErr || !uid) continue;
        char buf[256];
        CFStringGetCString(uid, buf, sizeof(buf), kCFStringEncodingUTF8);
        CFRelease(uid);
        if (strcmp(buf, uidWanted) == 0) return ids[i];
    }
    return kAudioObjectUnknown;
}

/**
 * Reads a UInt32 device property on element main.
 *
 * @param dev   Device to query.
 * @param sel   Property selector.
 * @param scope Property scope (global, input or output).
 * @return The value, or (UInt32)-1 if the read fails (printed as 4294967295).
 */
static UInt32 U32(AudioObjectID dev, AudioObjectPropertySelector sel, AudioObjectPropertyScope scope)
{
    UInt32 v = 0, s = sizeof(v);
    AudioObjectPropertyAddress a = { sel, scope, kAudioObjectPropertyElementMain };
    if (AudioObjectGetPropertyData(dev, &a, 0, NULL, &s, &v) != noErr) return (UInt32)-1;
    return v;
}

/**
 * Prints the total channel and buffer count of the stream configuration in one scope.
 *
 * @param dev   Device to query.
 * @param scope kAudioObjectPropertyScopeInput or kAudioObjectPropertyScopeOutput.
 * @param label Row label printed in front of the counts.
 */
static void ReportChannels(AudioObjectID dev, AudioObjectPropertyScope scope, const char *label)
{
    AudioObjectPropertyAddress a = { kAudioDevicePropertyStreamConfiguration, scope,
                                     kAudioObjectPropertyElementMain };
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(dev, &a, 0, NULL, &size) != noErr || size == 0) {
        printf("  %-8s : (unavailable)\n", label);
        return;
    }
    unsigned char storage[4096];
    if (size > sizeof(storage)) size = sizeof(storage);
    if (AudioObjectGetPropertyData(dev, &a, 0, NULL, &size, storage) != noErr) {
        printf("  %-8s : (read failed)\n", label);
        return;
    }
    AudioBufferList *bl = (AudioBufferList *)storage;
    UInt32 ch = 0;
    for (UInt32 i = 0; i < bl->mNumberBuffers; i++) ch += bl->mBuffers[i].mNumberChannels;
    printf("  %-8s : %u ch (%u buffers)\n", label, ch, bl->mNumberBuffers);
}

/**
 * Prints name, sample rate, running state, channels and timing of "hnAudio8DJ:0".
 *
 * @return 0 on success, 2 if the device is not found.
 */
int main(void)
{
    AudioObjectID dev = FindDevice("hnAudio8DJ:0");
    if (dev == kAudioObjectUnknown) {
        fprintf(stderr, "hnAudio8DJ:0 not found in CoreAudio.\n");
        return 2;
    }
    printf("AudioObjectID : %u\n", dev);

    CFStringRef name = NULL;
    UInt32 s = sizeof(name);
    AudioObjectPropertyAddress na = { kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal,
                                      kAudioObjectPropertyElementMain };
    if (AudioObjectGetPropertyData(dev, &na, 0, NULL, &s, &name) == noErr && name) {
        char buf[256];
        CFStringGetCString(name, buf, sizeof(buf), kCFStringEncodingUTF8);
        CFRelease(name);
        printf("name          : %s\n", buf);
    }

    Float64 rate = 0; s = sizeof(rate);
    AudioObjectPropertyAddress ra = { kAudioDevicePropertyNominalSampleRate,
                                      kAudioObjectPropertyScopeGlobal,
                                      kAudioObjectPropertyElementMain };
    AudioObjectGetPropertyData(dev, &ra, 0, NULL, &s, &rate);
    printf("sample rate   : %.0f Hz\n", rate);
    printf("running       : %u\n", U32(dev, kAudioDevicePropertyDeviceIsRunning,
                                       kAudioObjectPropertyScopeGlobal));

    printf("\nchannels:\n");
    ReportChannels(dev, kAudioObjectPropertyScopeInput,  "input");
    ReportChannels(dev, kAudioObjectPropertyScopeOutput, "output");

    printf("\ntiming (frames):\n");
    printf("  input latency      : %u\n", U32(dev, kAudioDevicePropertyLatency,
                                             kAudioObjectPropertyScopeInput));
    printf("  output latency     : %u\n", U32(dev, kAudioDevicePropertyLatency,
                                             kAudioObjectPropertyScopeOutput));
    printf("  input safetyOffset : %u\n", U32(dev, kAudioDevicePropertySafetyOffset,
                                             kAudioObjectPropertyScopeInput));
    printf("  output safetyOffset: %u\n", U32(dev, kAudioDevicePropertySafetyOffset,
                                             kAudioObjectPropertyScopeOutput));
    printf("  buffer frames      : %u\n", U32(dev, kAudioDevicePropertyBufferFrameSize,
                                             kAudioObjectPropertyScopeGlobal));
    return 0;
}
