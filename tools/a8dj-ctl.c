/**
 * @file a8dj-ctl.c
 * @brief Read and switch the hn Audio 8 DJ input controls from Terminal.
 *
 * Talks to the installed driver through its custom CoreAudio properties
 * ('hnCT' control, 'hnST' status); the driver owns the USB interface.
 *
 *   a8dj-ctl status
 *   a8dj-ctl get
 *   a8dj-ctl raw
 *   a8dj-ctl set mode=tc-vinyl|tc-cd|phono [liftVinyl=0|1] [liftCdLine=0|1] [liftPhono=0|1] [lock=0|1]
 *   a8dj-ctl watch
 *   a8dj-ctl midiloop      (MIDI OUT cabled to MIDI IN, no audio app needed)
 *   a8dj-ctl usb           (interfaces/endpoints per alt setting; read-only, no open)
 *   a8dj-ctl name                     (show the device name and serial number)
 *   a8dj-ctl name "A8 Live"           (name the connected device, by serial number)
 *   a8dj-ctl name --default "Studio"  (name for devices without their own name)
 *   An empty name removes the line. The config file is A8DJ_CONF if set (tests).
 *
 * Exit codes: 0 success, 1 runtime failure (device, property or USB access),
 * 2 usage error.
 */

#include <CoreAudio/CoreAudio.h>
#include <CoreMIDI/CoreMIDI.h>
#include <IOKit/IOCFPlugIn.h>
#include <IOKit/usb/IOUSBLib.h>
#include <dispatch/dispatch.h>
#include <errno.h>
#include <limits.h>
#include <fcntl.h>
#include <libgen.h>
#include <sys/stat.h>
#include <mach/mach_time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "midi_ports.h"
#include "device_name_inc.h"

#define kDeviceUID           "hnAudio8DJ:0"
#define kA8DJPropertyControl 'hnCT'
#define kA8DJPropertyStatus  'hnST'

/**
 * Looks up the driver's CoreAudio device by its UID (kDeviceUID).
 *
 * @return The device's AudioObjectID, or kAudioObjectUnknown if the UID is
 *         not published or the lookup fails.
 */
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

/**
 * Reads a dictionary-valued global property from the device.
 *
 * @param dev      Device to query.
 * @param selector Property selector, e.g. kA8DJPropertyControl or kA8DJPropertyStatus.
 * @return The dictionary (caller releases it), or NULL if the property cannot be read.
 */
static CFDictionaryRef CopyDict(AudioObjectID dev, AudioObjectPropertySelector selector)
{
    AudioObjectPropertyAddress a = { selector, kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain };
    CFDictionaryRef d = NULL;
    UInt32 size = sizeof(d);
    if (AudioObjectGetPropertyData(dev, &a, 0, NULL, &size, &d) != noErr) return NULL;
    return d;
}

/**
 * Prints one dictionary entry as "key value" on stdout.
 *
 * Handles CFBoolean and CFNumber (as integers), CFData (hex bytes) and
 * CFString; a string ending in a newline is printed as a block below the key.
 * Other value types are skipped silently.
 *
 * @param key     Entry key (CFStringRef).
 * @param value   Entry value.
 * @param context Unused; matches the CFDictionaryApplierFunction signature.
 */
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
    } else if (CFGetTypeID(value) == CFStringGetTypeID()) {
        char s[1024] = "";
        CFStringGetCString(value, s, sizeof(s), kCFStringEncodingUTF8);
        size_t n = strlen(s);
        if (n && s[n - 1] == '\n') printf("%-15s\n%s", k, s);   // multi-line block
        else printf("%-15s %s\n", k, s);
    }
}

/**
 * Prints all entries of a dictionary sorted by key.
 *
 * Only the first 64 entries are printed.
 *
 * @param d Dictionary with CFString keys.
 */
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

/**
 * Reads a driver property dictionary and prints it.
 *
 * @param dev      Device to query.
 * @param selector kA8DJPropertyControl or kA8DJPropertyStatus.
 * @param rawOnly  Non-zero prints only the "known" and "raw" entries;
 *                 zero prints every entry sorted by key.
 * @return 0 on success, 1 if the property is not readable.
 */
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

/**
 * Maps an input mode name or number to the driver's mode value.
 *
 * @param v "tc-vinyl" or "0", "tc-cd", "line" or "1", "phono" or "2".
 * @return 0, 1 or 2, or -1 for an unknown name.
 */
static int ParseMode(const char *v)
{
    if (strcmp(v, "tc-vinyl") == 0 || strcmp(v, "0") == 0) return 0;
    if (strcmp(v, "tc-cd") == 0 || strcmp(v, "line") == 0 || strcmp(v, "1") == 0) return 1;
    if (strcmp(v, "phono") == 0 || strcmp(v, "2") == 0) return 2;
    return -1;
}

/**
 * Writes control settings given as key=value arguments, then prints the result.
 *
 * Accepted keys are "mode" (see ParseMode()) and the booleans liftVinyl,
 * liftCdLine, liftPhono and lock (any non-zero integer is true). Only the
 * given keys are sent to the driver in one dictionary.
 *
 * @param dev  Device to write to.
 * @param argc Number of key=value arguments.
 * @param argv The key=value arguments.
 * @return 0 on success, 1 if the driver rejects the write or the read-back
 *         fails, 2 for a malformed argument, bad mode or unknown key.
 */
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

/**
 * Property listener: prints a timestamp line and the current control dictionary.
 *
 * @param dev Device whose property changed.
 * @param n   Number of addresses (unused).
 * @param a   Changed addresses (unused).
 * @param ctx Listener context (unused).
 * @return Always noErr.
 */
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

/**
 * Prints the control dictionary now and again on every change until killed.
 *
 * @param dev Device to watch.
 * @return 1 if the listener cannot be installed; otherwise does not return
 *         (dispatch_main()).
 */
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

/** Number of note-on C4 (90 3C) messages received back by MidiLoop(). */
static volatile int gEchoes;

/**
 * CoreMIDI read callback for MidiLoop(): counts every "90 3C" note-on.
 *
 * @param list Received packets.
 * @param ref  Port reference context (unused).
 * @param src  Source connection context (unused).
 */
static void MidiRead(const MIDIPacketList *list, void *ref, void *src)
{
    (void)ref; (void)src;
    const MIDIPacket *p = &list->packet[0];
    for (UInt32 i = 0; i < list->numPackets; i++, p = MIDIPacketNext(p))
        for (UInt16 b = 0; b + 2 < p->length; b++)
            if (p->data[b] == 0x90 && p->data[b + 1] == 0x3c) gEchoes++;
}

/**
 * Finds a port of a8dj-midid by its fixed unique ID (midi_ports.h), so the
 * lookup works whatever the device is named.
 *
 * @param uniqueID A8DJ_MIDI_IN_UNIQUE_ID or A8DJ_MIDI_OUT_UNIQUE_ID.
 * @return The endpoint, or 0 if no such port exists.
 */
static MIDIEndpointRef FindEndpoint(MIDIUniqueID uniqueID)
{
    MIDIObjectRef object = 0;
    MIDIObjectType type;
    if (MIDIObjectFindByUniqueID(uniqueID, &object, &type) != noErr) return 0;
    return (MIDIEndpointRef)object;
}

/**
 * MIDI loopback test: ten note-ons out, counts how many come back through the cable.
 *
 * Sends through the "MIDI Out" port of a8dj-midid 50 ms apart, then waits
 * 300 ms for stragglers on its "MIDI In" port.
 *
 * @return 0 if all ten notes came back, 1 otherwise or if the ports are missing.
 */
static int MidiLoop(void)
{
    MIDIEndpointRef in = FindEndpoint(A8DJ_MIDI_IN_UNIQUE_ID);
    MIDIEndpointRef out = FindEndpoint(A8DJ_MIDI_OUT_UNIQUE_ID);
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

/**
 * Lists every alternate setting with its endpoints from the configuration descriptor.
 *
 * Reading the descriptor does not open the device, so this works while the
 * driver owns it. Answers whether EP1 (MIDI/control) exists on alt setting 0,
 * which would let the idle link avoid reserving isochronous bandwidth.
 *
 * @return 0 on success, 1 if the device (17cc:1978) is not on the bus or its
 *         descriptor cannot be read.
 */
static int UsbDescriptors(void)
{
    CFMutableDictionaryRef match = IOServiceMatching(kIOUSBDeviceClassName);
    int vid = 0x17CC, pid = 0x1978;
    CFNumberRef v = CFNumberCreate(NULL, kCFNumberIntType, &vid);
    CFNumberRef p = CFNumberCreate(NULL, kCFNumberIntType, &pid);
    CFDictionarySetValue(match, CFSTR(kUSBVendorID), v);
    CFDictionarySetValue(match, CFSTR(kUSBProductID), p);
    CFRelease(v); CFRelease(p);
    io_service_t svc = IOServiceGetMatchingService(MACH_PORT_NULL, match);
    if (!svc) { fprintf(stderr, "Audio 8 DJ (17cc:1978) not on the bus (firmware not loaded yet?)\n"); return 1; }
    IOCFPlugInInterface **plug = NULL;
    SInt32 score = 0;
    IOUSBDeviceInterface **dev = NULL;
    kern_return_t kr = IOCreatePlugInInterfaceForService(svc, kIOUSBDeviceUserClientTypeID,
                                                         kIOCFPlugInInterfaceID, &plug, &score);
    IOObjectRelease(svc);
    if (kr != KERN_SUCCESS || !plug) { fprintf(stderr, "no device plug-in (%d)\n", kr); return 1; }
    (*plug)->QueryInterface(plug, CFUUIDGetUUIDBytes(kIOUSBDeviceInterfaceID), (LPVOID *)&dev);
    (*plug)->Release(plug);
    if (!dev) { fprintf(stderr, "no device interface\n"); return 1; }

    IOUSBConfigurationDescriptorPtr cfg = NULL;
    if ((*dev)->GetConfigurationDescriptorPtr(dev, 0, &cfg) != kIOReturnSuccess || !cfg) {
        fprintf(stderr, "no configuration descriptor\n");
        (*dev)->Release(dev);
        return 1;
    }
    static const char *const kinds[] = { "control", "isochronous", "bulk", "interrupt" };
    const uint8_t *d = (const uint8_t *)cfg, *end = d + USBToHostWord(cfg->wTotalLength);
    int alt = -1, ep1InOnAlt0 = 0, ep1OutOnAlt0 = 0;
    while (d + 2 <= end && d[0] >= 2 && d + d[0] <= end) {
        if (d[1] == kUSBInterfaceDesc && d[0] >= 9) {
            alt = d[3];
            printf("interface %u alt %u: %u endpoints\n", d[2], d[3], d[4]);
        } else if (d[1] == kUSBEndpointDesc && d[0] >= 7) {
            unsigned addr = d[2], kind = d[3] & 3, size = (unsigned)(d[4] | d[5] << 8) & 0x7FF;
            printf("  ep 0x%02x %-3s %-11s max %u\n", addr, (addr & 0x80) ? "in" : "out", kinds[kind], size);
            if (alt == 0 && addr == 0x81) ep1InOnAlt0 = 1;
            if (alt == 0 && addr == 0x01) ep1OutOnAlt0 = 1;
        }
        d += d[0];
    }
    (*dev)->Release(dev);
    printf("EP1 (MIDI/control) on alt 0: %s\n", ep1InOnAlt0 && ep1OutOnAlt0 ? "yes" : "no");
    return 0;
}

/**
 * The config file the driver reads: the first existing of its two paths
 * (usb_engine.c kConfigPaths), else the editable one. A8DJ_CONF overrides it.
 *
 * @return File path.
 */
static const char *ConfigPath(void)
{
    const char *path = getenv("A8DJ_CONF");
    if (path && path[0]) return path;
    struct stat info;
    if (stat("/Users/Shared/audio8dj.conf", &info) != 0 &&
        stat("/Library/Preferences/com.sawada.audio8dj.conf", &info) == 0)
        return "/Library/Preferences/com.sawada.audio8dj.conf";
    return "/Users/Shared/audio8dj.conf";
}

/**
 * Sets one name line in the config file, keeping all other lines and the
 * file mode. Writes a temporary file next to it and renames it over, so the
 * driver never reads a half-written file.
 *
 * @param key  "name" or "name.<serial>".
 * @param name New name, "" to remove the line.
 * @return 0 on success, 1 on a file error.
 */
static int WriteName(const char *key, const char *name)
{
    const char *path = ConfigPath();
    static char text[16384], out[sizeof(text) + 256];
    mode_t mode = 0644;
    FILE *f = fopen(path, "r");
    if (f) {
        struct stat info;
        if (fstat(fileno(f), &info) == 0) mode = info.st_mode & 07777;
        size_t n = fread(text, 1, sizeof(text) - 1, f);
        int full = !feof(f);
        text[n] = 0;
        fclose(f);
        if (full) { fprintf(stderr, "%s: too large\n", path); return 1; }
    } else if (errno != ENOENT) {
        perror(path);
        return 1;
    }
    if (A8DJ_RenderName(text, key, name, out, sizeof(out)) != 0) {
        fprintf(stderr, "%s: too large\n", path);
        return 1;
    }
    char dir[PATH_MAX], tmp[PATH_MAX];
    snprintf(dir, sizeof(dir), "%s", path);
    snprintf(tmp, sizeof(tmp), "%s/.audio8dj.conf.XXXXXX", dirname(dir));
    int fd = mkstemp(tmp);
    if (fd < 0) { perror(tmp); return 1; }
    size_t len = strlen(out);
    int ok = fchmod(fd, mode) == 0 && write(fd, out, len) == (ssize_t)len;
    ok = close(fd) == 0 && ok;
    if (!ok || rename(tmp, path) != 0) {
        perror(path);
        unlink(tmp);
        return 1;
    }
    return 0;
}

/**
 * Copies a string entry of a dictionary.
 *
 * @param d    Dictionary.
 * @param key  Entry key.
 * @param buf  Receives the string, "" if missing.
 * @param size Size of buf.
 */
static void DictString(CFDictionaryRef d, CFStringRef key, char *buf, size_t size)
{
    CFTypeRef v = d ? CFDictionaryGetValue(d, key) : NULL;
    buf[0] = 0;
    if (v && CFGetTypeID(v) == CFStringGetTypeID())
        CFStringGetCString(v, buf, (CFIndex)size, kCFStringEncodingUTF8);
}

static int Usage(void);

/**
 * "name" subcommand: shows or sets the device name.
 *
 * @param argc Arguments after "name".
 * @param argv Nothing, a name, or "--default" and a name.
 * @return 0 on success, 1 on a device or file error, 2 for a usage error.
 */
static int Name(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[0], "--default") == 0) {
        if (WriteName("name", argv[1])) return 1;
        printf("default name %s\n", argv[1][0] ? argv[1] : "removed");
        return 0;
    }
    if (argc > 1 || (argc == 1 && strncmp(argv[0], "--", 2) == 0)) return Usage();
    AudioObjectID dev = FindDevice();
    CFDictionaryRef status = dev == kAudioObjectUnknown ? NULL : CopyDict(dev, kA8DJPropertyStatus);
    if (!status) {
        fprintf(stderr, "%s not found in CoreAudio (driver installed?)\n", kDeviceUID);
        return 1;
    }
    char name[A8DJ_NAME_MAX], serial[64];
    DictString(status, CFSTR("name"), name, sizeof(name));
    DictString(status, CFSTR("serial"), serial, sizeof(serial));
    CFBooleanRef connected = CFDictionaryGetValue(status, CFSTR("connected"));
    int present = connected && CFGetTypeID(connected) == CFBooleanGetTypeID() && CFBooleanGetValue(connected);
    CFRelease(status);
    if (argc == 0) {
        printf("name    %s\nserial  %s\n", name, serial[0] ? serial : "-");
        return 0;
    }
    if (!present || !serial[0]) {
        fprintf(stderr, "no device connected: connect it, or use name --default\n");
        return 1;
    }
    char key[96];
    snprintf(key, sizeof(key), "name.%s", serial);
    if (WriteName(key, argv[0])) return 1;
    printf("%s: name %s (applies when no app uses the device)\n", serial, argv[0][0] ? argv[0] : "removed");
    return 0;
}

/**
 * Prints the usage text to stderr.
 *
 * @return Always 2 (usage error exit code).
 */
static int Usage(void)
{
    fprintf(stderr,
        "usage: a8dj-ctl status | get | raw | watch | midiloop | usb\n"
        "       a8dj-ctl name [NAME] | name --default NAME\n"
        "       a8dj-ctl set mode=tc-vinyl|tc-cd|phono [liftVinyl=0|1] [liftCdLine=0|1] [liftPhono=0|1] [lock=0|1]\n");
    return 2;
}

/**
 * Dispatches the subcommand.
 *
 * "midiloop", "usb" and "name" look up what they need themselves; all other
 * commands need the CoreAudio device.
 *
 * @param argc Argument count.
 * @param argv Subcommand and its arguments.
 * @return The subcommand's exit code; 1 if the device is not found, 2 for a
 *         missing or unknown subcommand.
 */
int main(int argc, char **argv)
{
    if (argc < 2) return Usage();
    if (strcmp(argv[1], "midiloop") == 0) return MidiLoop();
    if (strcmp(argv[1], "usb") == 0) return UsbDescriptors();
    if (strcmp(argv[1], "name") == 0) return Name(argc - 2, argv + 2);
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
