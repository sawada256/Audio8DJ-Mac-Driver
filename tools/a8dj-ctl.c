// a8dj-ctl — read and switch the hn Audio 8 DJ input controls from Terminal.
//
// Talks to the installed driver through its custom CoreAudio properties
// ('hnCT' control, 'hnST' status); the driver owns the USB interface.
//
//   a8dj-ctl status
//   a8dj-ctl get
//   a8dj-ctl raw
//   a8dj-ctl set mode=tc-vinyl|tc-cd|phono [liftVinyl=0|1] [liftCdLine=0|1] [liftPhono=0|1] [lock=0|1]
//   a8dj-ctl watch
//   a8dj-ctl midiloop      (MIDI OUT cabled to MIDI IN, no audio app needed)

#include <CoreAudio/CoreAudio.h>
#include <CoreMIDI/CoreMIDI.h>
#include <dispatch/dispatch.h>
#include <mach/mach_time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define kDeviceUID           "hnAudio8DJ:0"
#define kA8DJPropertyControl 'hnCT'
#define kA8DJPropertyStatus  'hnST'

static AudioObjectID FindDevice(void)
{
    AudioObjectPropertyAddress a = { kAudioHardwarePropertyTranslateUIDToDevice,
        kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain };
    CFStringRef uid = CFSTR(kDeviceUID);
    AudioObjectID dev = kAudioObjectUnknown;
    UInt32 size = sizeof(dev);
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, sizeof(uid), &uid, &size, &dev) != noErr)
        return kAudioObjectUnknown;
    return dev;
}

static CFDictionaryRef CopyDict(AudioObjectID dev, AudioObjectPropertySelector selector)
{
    AudioObjectPropertyAddress a = { selector, kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain };
    CFDictionaryRef d = NULL;
    UInt32 size = sizeof(d);
    if (AudioObjectGetPropertyData(dev, &a, 0, NULL, &size, &d) != noErr) return NULL;
    return d;
}

static void PrintEntry(const void *key, const void *value, void *context)
{
    (void)context;
    char k[64] = "";
    CFStringGetCString(key, k, sizeof(k), kCFStringEncodingUTF8);
    if (CFGetTypeID(value) == CFBooleanGetTypeID()) {
        printf("%-15s %d\n", k, CFBooleanGetValue(value));
    } else if (CFGetTypeID(value) == CFNumberGetTypeID()) {
        long long n = 0;
        CFNumberGetValue(value, kCFNumberLongLongType, &n);
        printf("%-15s %lld\n", k, n);
    } else if (CFGetTypeID(value) == CFDataGetTypeID()) {
        printf("%-15s", k);
        for (CFIndex i = 0; i < CFDataGetLength(value); i++) printf(" %02x", CFDataGetBytePtr(value)[i]);
        printf("\n");
    }
}

static void PrintSorted(CFDictionaryRef d)
{
    CFIndex n = CFDictionaryGetCount(d);
    const void *keys[64], *values[64];
    if (n > 64) n = 64;
    CFDictionaryGetKeysAndValues(d, keys, values);
    // Stable output for diffs between runs: sort by key.
    for (CFIndex i = 1; i < n; i++)
        for (CFIndex j = i; j > 0 && CFStringCompare(keys[j - 1], keys[j], 0) == kCFCompareGreaterThan; j--) {
            const void *tk = keys[j]; keys[j] = keys[j - 1]; keys[j - 1] = tk;
            const void *tv = values[j]; values[j] = values[j - 1]; values[j - 1] = tv;
        }
    for (CFIndex i = 0; i < n; i++) PrintEntry(keys[i], values[i], NULL);
}

static int Show(AudioObjectID dev, AudioObjectPropertySelector selector, int rawOnly)
{
    CFDictionaryRef d = CopyDict(dev, selector);
    if (!d) { fprintf(stderr, "property not readable\n"); return 1; }
    if (rawOnly) {
        CFTypeRef known = CFDictionaryGetValue(d, CFSTR("known"));
        CFTypeRef raw = CFDictionaryGetValue(d, CFSTR("raw"));
        if (known) PrintEntry(CFSTR("known"), known, NULL);
        if (raw) PrintEntry(CFSTR("raw"), raw, NULL);
    } else {
        PrintSorted(d);
    }
    CFRelease(d);
    return 0;
}

static int ParseMode(const char *v)
{
    if (strcmp(v, "tc-vinyl") == 0 || strcmp(v, "0") == 0) return 0;
    if (strcmp(v, "tc-cd") == 0 || strcmp(v, "line") == 0 || strcmp(v, "1") == 0) return 1;
    if (strcmp(v, "phono") == 0 || strcmp(v, "2") == 0) return 2;
    return -1;
}

static int Set(AudioObjectID dev, int argc, char **argv)
{
    CFMutableDictionaryRef d = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks,
                                                         &kCFTypeDictionaryValueCallBacks);
    static const char *const bools[] = { "liftVinyl", "liftCdLine", "liftPhono", "lock" };
    for (int i = 0; i < argc; i++) {
        char key[32], value[32];
        if (sscanf(argv[i], "%31[^=]=%31s", key, value) != 2) {
            fprintf(stderr, "bad argument: %s\n", argv[i]);
            CFRelease(d);
            return 2;
        }
        int handled = 0;
        if (strcmp(key, "mode") == 0) {
            int m = ParseMode(value);
            if (m < 0) { fprintf(stderr, "bad mode: %s\n", value); CFRelease(d); return 2; }
            CFNumberRef n = CFNumberCreate(NULL, kCFNumberIntType, &m);
            CFDictionarySetValue(d, CFSTR("mode"), n);
            CFRelease(n);
            handled = 1;
        }
        for (size_t b = 0; b < sizeof(bools) / sizeof(bools[0]) && !handled; b++) {
            if (strcmp(key, bools[b]) != 0) continue;
            CFStringRef k = CFStringCreateWithCString(NULL, bools[b], kCFStringEncodingUTF8);
            CFDictionarySetValue(d, k, atoi(value) ? kCFBooleanTrue : kCFBooleanFalse);
            CFRelease(k);
            handled = 1;
        }
        if (!handled) { fprintf(stderr, "unknown key: %s\n", key); CFRelease(d); return 2; }
    }
    AudioObjectPropertyAddress a = { kA8DJPropertyControl, kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain };
    CFPropertyListRef plist = d;
    OSStatus e = AudioObjectSetPropertyData(dev, &a, 0, NULL, sizeof(plist), &plist);
    CFRelease(d);
    if (e != noErr) { fprintf(stderr, "set failed: %d\n", (int)e); return 1; }
    return Show(dev, kA8DJPropertyControl, 0);
}

static OSStatus Changed(AudioObjectID dev, UInt32 n, const AudioObjectPropertyAddress *a, void *ctx)
{
    (void)n; (void)a; (void)ctx;
    time_t t = time(NULL);
    char stamp[32];
    strftime(stamp, sizeof(stamp), "%H:%M:%S", localtime(&t));
    printf("--- %s\n", stamp);
    Show(dev, kA8DJPropertyControl, 0);
    fflush(stdout);
    return noErr;
}

static int Watch(AudioObjectID dev)
{
    AudioObjectPropertyAddress a = { kA8DJPropertyControl, kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain };
    if (AudioObjectAddPropertyListener(dev, &a, Changed, NULL) != noErr) {
        fprintf(stderr, "cannot listen\n");
        return 1;
    }
    Changed(dev, 1, &a, NULL);
    printf("watching; press the input mode switch on the device (Ctrl-C to stop)\n");
    fflush(stdout);
    dispatch_main();
}

static volatile int gEchoes;

static void MidiRead(const MIDIPacketList *list, void *ref, void *src)
{
    (void)ref; (void)src;
    const MIDIPacket *p = &list->packet[0];
    for (UInt32 i = 0; i < list->numPackets; i++, p = MIDIPacketNext(p))
        for (UInt16 b = 0; b + 2 < p->length; b++)
            if (p->data[b] == 0x90 && p->data[b + 1] == 0x3c) gEchoes++;
}

static MIDIEndpointRef FindEndpoint(int source, const char *name)
{
    ItemCount n = source ? MIDIGetNumberOfSources() : MIDIGetNumberOfDestinations();
    for (ItemCount i = 0; i < n; i++) {
        MIDIEndpointRef e = source ? MIDIGetSource(i) : MIDIGetDestination(i);
        CFStringRef s = NULL;
        char buf[128] = "";
        if (MIDIObjectGetStringProperty(e, kMIDIPropertyName, &s) == noErr && s) {
            CFStringGetCString(s, buf, sizeof(buf), kCFStringEncodingUTF8);
            CFRelease(s);
        }
        if (strcmp(buf, name) == 0) return e;
    }
    return 0;
}

// Ten note-ons out, counts how many come back through the cable.
static int MidiLoop(void)
{
    MIDIEndpointRef in = FindEndpoint(1, "hn Audio 8 DJ MIDI In");
    MIDIEndpointRef out = FindEndpoint(0, "hn Audio 8 DJ MIDI Out");
    if (!in || !out) { fprintf(stderr, "MIDI ports not found (is a8dj-midid running?)\n"); return 1; }
    MIDIClientRef client;
    MIDIPortRef inPort, outPort;
    MIDIClientCreate(CFSTR("a8dj-ctl"), NULL, NULL, &client);
    MIDIInputPortCreate(client, CFSTR("in"), MidiRead, NULL, &inPort);
    MIDIOutputPortCreate(client, CFSTR("out"), &outPort);
    MIDIPortConnectSource(inPort, in, NULL);
    for (int i = 0; i < 10; i++) {
        Byte buffer[64];
        MIDIPacketList *list = (MIDIPacketList *)buffer;
        MIDIPacket *p = MIDIPacketListInit(list);
        const Byte note[3] = { 0x90, 0x3c, (Byte)(10 + i) };
        MIDIPacketListAdd(list, sizeof(buffer), p, 0, sizeof(note), note);
        MIDISend(outPort, out, list);
        usleep(50 * 1000);
    }
    usleep(300 * 1000);
    printf("midiloop: %d/10 notes came back\n", gEchoes);
    return gEchoes == 10 ? 0 : 1;
}

static int Usage(void)
{
    fprintf(stderr,
        "usage: a8dj-ctl status | get | raw | watch | midiloop\n"
        "       a8dj-ctl set mode=tc-vinyl|tc-cd|phono [liftVinyl=0|1] [liftCdLine=0|1] [liftPhono=0|1] [lock=0|1]\n");
    return 2;
}

int main(int argc, char **argv)
{
    if (argc < 2) return Usage();
    if (strcmp(argv[1], "midiloop") == 0) return MidiLoop();
    AudioObjectID dev = FindDevice();
    if (dev == kAudioObjectUnknown) {
        fprintf(stderr, "%s not found in CoreAudio (driver installed? device connected?)\n", kDeviceUID);
        return 1;
    }
    if (strcmp(argv[1], "status") == 0) return Show(dev, kA8DJPropertyStatus, 0);
    if (strcmp(argv[1], "get") == 0) return Show(dev, kA8DJPropertyControl, 0);
    if (strcmp(argv[1], "raw") == 0) return Show(dev, kA8DJPropertyControl, 1);
    if (strcmp(argv[1], "watch") == 0) return Watch(dev);
    if (strcmp(argv[1], "set") == 0 && argc > 2) return Set(dev, argc - 2, argv + 2);
    return Usage();
}
