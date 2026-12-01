/**
 * @file a8dj-midid.c
 * @brief Per-user CoreMIDI agent. The HAL plug-in owns USB; FIFOs carry MIDI bytes.
 *
 * Publishes the virtual source "<device name> MIDI In" (bytes read from
 * FIFO_TO_HOST, reassembled into whole messages by midi_parser_inc.h) and the
 * virtual destination "<device name> MIDI Out" (packets queued and written to
 * FIFO_TO_DEV). The device name is the CoreAudio name of the driver's device,
 * checked every few seconds; the ports keep fixed unique IDs (midi_ports.h).
 *
 *   a8dj-midid [-v]        (-v logs every message in both directions)
 *
 * Runs until SIGINT or SIGTERM, or until a FIFO fails.
 */

#include <CoreAudio/CoreAudio.h>
#include <CoreMIDI/CoreMIDI.h>
#include <stdatomic.h>
#include "midi_fifo.h"
#include "midi_queue.h"
#include "midi_ports.h"
#include "device_name_inc.h"
#include <CoreFoundation/CoreFoundation.h>
#include <errno.h>
#include <mach/mach_time.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define FIFO_TO_HOST "/tmp/a8dj-midi-tohost"
#define FIFO_TO_DEV  "/tmp/a8dj-midi-todev"
#define kDeviceUID   "hnAudio8DJ:0"           ///< CoreAudio UID of the driver's device
#define NAME_CHECK_SECONDS 2                  ///< how often the device name is compared

static MIDIClientRef   gClient;
static MIDIEndpointRef gSource;      // device -> host
static MIDIEndpointRef gDest;        // host -> device
static int             gToHostFd = -1;
static int             gToDevFd  = -1;
static int             gVerbose;
/** Bytes read from FIFO_TO_HOST. */
static unsigned long gInBytes;
/** Bytes written to FIFO_TO_DEV. */
static _Atomic unsigned long gOutBytes;
/** Host packets dropped because the output queue was full. */
static _Atomic unsigned long gDroppedPackets;
/** Packets from CoreMIDI clients waiting to be written to FIFO_TO_DEV. */
static A8DJ_MidiQueue gOutputQueue = { .mutex = PTHREAD_MUTEX_INITIALIZER };
/** Host time at which the bytes being parsed were read from the FIFO. */
static MIDITimeStamp gStamp;
/** Self-pipe that wakes the main loop's poll() when output was queued. */
static int gWake[2] = {-1, -1};

/**
 * Parser output: delivers one complete MIDI message to the virtual source.
 *
 * Used as EMIT_FN by midi_parser_inc.h. Does nothing before the source exists
 * or for an empty message.
 *
 * @param bytes Message bytes.
 * @param n     Number of bytes.
 */
static void Emit(const uint8_t *bytes, int n)
{
    if (!gSource || n <= 0) return;
    union { max_align_t alignment; Byte bytes[4096 + 64]; } storage;
    MIDIPacketList *list = (MIDIPacketList *)storage.bytes;
    MIDIPacket *pkt = MIDIPacketListInit(list);
    // A real host time, never 0. MIDISend treats 0 as "now", but a source's
    // MIDIReceived passes the value through to every client untouched, and
    // DAWs place a recorded event by it: Cubase put every note of a take at
    // the same instant (the start), and notes still held at stop became long
    // notes up to the stop point.
    pkt = MIDIPacketListAdd(list, sizeof(storage), pkt, gStamp ? gStamp : mach_absolute_time(),
                            (ByteCount)n, bytes);
    if (pkt) MIDIReceived(gSource, list);
    if (gVerbose) {
        printf("  -> host :");
        for (int i = 0; i < n && i < 16; i++) printf(" %02X", bytes[i]);
        printf("%s\n", n > 16 ? " ..." : "");
        fflush(stdout);
    }
}

#define EMIT_FN Emit
#include "midi_parser_inc.h"

/**
 * CoreMIDI read proc of the virtual destination: queues host packets for the device.
 *
 * Runs on a CoreMIDI thread, so it only pushes whole packets onto
 * gOutputQueue and wakes the main loop; the FIFO write happens there. A packet
 * that does not fit is counted in gDroppedPackets.
 *
 * @param pktlist Packets sent by a client.
 * @param a       Endpoint reference context (unused).
 * @param b       Source connection context (unused).
 */
static void DestReadProc(const MIDIPacketList *pktlist, void *a, void *b)
{
    (void)a; (void)b;
    if (!pktlist) return;
    const MIDIPacket *pkt = &pktlist->packet[0];
    for (unsigned i = 0; i < pktlist->numPackets; i++) {
        if (gToDevFd >= 0 && pkt->length) {
            if (A8DJ_MidiQueuePush(&gOutputQueue, pkt->data, pkt->length)) {
                uint8_t wake = 1;
                // A full wake pipe is already readable; no additional wake is needed.
                (void)write(gWake[1], &wake, 1);
            } else gDroppedPackets++;
            if (gVerbose) {
                printf("  <- host :");
                for (unsigned k = 0; k < pkt->length && k < 16; k++)
                    printf(" %02X", pkt->data[k]);
                printf("%s\n", pkt->length > 16 ? " ..." : "");
                fflush(stdout);
            }
        }
        pkt = MIDIPacketNext(pkt);
    }
}

/**
 * Creates (if needed) and opens a MIDI FIFO, logging the error on failure.
 *
 * @param path FIFO path.
 * @return File descriptor (non-blocking), or -1 on error.
 */
static int OpenFifo(const char *path)
{
    int fd = A8DJ_OpenMidiFifo(path);
    if (fd < 0) fprintf(stderr, "open FIFO %s: %s\n", path, strerror(errno));
    return fd;
}

/** Set by OnSignal() to end the main loop. */
static volatile sig_atomic_t gStop;

/**
 * Reads the CoreAudio name of the driver's device.
 *
 * @param out  Receives the name; left unchanged if the device is not published.
 * @param size Size of out.
 */
static void ReadDeviceName(char *out, size_t size)
{
    AudioObjectPropertyAddress a = { kAudioHardwarePropertyTranslateUIDToDevice,
        kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain };
    CFStringRef uid = CFSTR(kDeviceUID);
    AudioObjectID dev = kAudioObjectUnknown;
    UInt32 sz = sizeof(dev);
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, sizeof(uid), &uid, &sz, &dev) != noErr ||
        dev == kAudioObjectUnknown) return;
    a.mSelector = kAudioObjectPropertyName;
    CFStringRef name = NULL;
    sz = sizeof(name);
    if (AudioObjectGetPropertyData(dev, &a, 0, NULL, &sz, &name) != noErr || !name) return;
    char buf[A8DJ_NAME_MAX];
    if (CFStringGetCString(name, buf, sizeof(buf), kCFStringEncodingUTF8) && buf[0])
        snprintf(out, size, "%s", buf);
    CFRelease(name);
}

/**
 * Names an endpoint "<device> <suffix>".
 *
 * @param endpoint Port to rename; ignored if 0.
 * @param device   Device name.
 * @param suffix   "MIDI In" or "MIDI Out".
 */
static void NamePort(MIDIEndpointRef endpoint, const char *device, const char *suffix)
{
    if (!endpoint) return;
    CFStringRef name = CFStringCreateWithFormat(NULL, NULL, CFSTR("%s %s"), device, suffix);
    if (!name) return;
    MIDIObjectSetStringProperty(endpoint, kMIDIPropertyName, name);
    CFRelease(name);
}

/**
 * Renames both ports if the device name changed since the last call.
 *
 * @param current Name the ports have now; updated.
 * @param size    Size of current.
 */
static void SyncPortNames(char *current, size_t size)
{
    char name[A8DJ_NAME_MAX];
    snprintf(name, sizeof(name), "%s", current);
    ReadDeviceName(name, sizeof(name));
    if (!strcmp(name, current)) return;
    snprintf(current, size, "%s", name);
    NamePort(gSource, current, "MIDI In");
    NamePort(gDest, current, "MIDI Out");
    printf("  virtual ports : %s MIDI In / %s MIDI Out\n", current, current);
    fflush(stdout);
}

/**
 * SIGINT/SIGTERM handler: requests a clean shutdown.
 *
 * @param s Signal number (unused).
 */
static void OnSignal(int s) { (void)s; gStop = 1; }

/**
 * Opens both FIFOs, creates the virtual MIDI ports and pumps bytes until stopped.
 *
 * @param argc Argument count.
 * @param argv "-v" enables verbose logging; other arguments are ignored.
 * @return 0 after a normal shutdown or a FIFO error inside the loop, 1 if
 *         setup fails (FIFOs, wake pipe, MIDI client, or neither port created).
 */
int main(int argc, char **argv)
{
    for (int i = 1; i < argc; i++)
        if (!strcmp(argv[i], "-v")) gVerbose = 1;

    signal(SIGINT,  OnSignal);
    signal(SIGTERM, OnSignal);
    signal(SIGPIPE, SIG_IGN);

    gToHostFd = OpenFifo(FIFO_TO_HOST);
    gToDevFd  = OpenFifo(FIFO_TO_DEV);
    if (gToHostFd < 0 || gToDevFd < 0) return 1;

    if (pipe(gWake) != 0) { perror("MIDI wake pipe"); return 1; }
    for (int i = 0; i < 2; i++) {
        if (fcntl(gWake[i], F_SETFL, O_NONBLOCK) < 0 ||
            fcntl(gWake[i], F_SETFD, FD_CLOEXEC) < 0) return 1;
    }

    OSStatus e = MIDIClientCreate(CFSTR("hn Audio 8 DJ"), NULL, NULL, &gClient);
    if (e != noErr) {
        fprintf(stderr, "MIDIClientCreate failed: %d\n", (int)e);
        return 1;
    }
    char portName[A8DJ_NAME_MAX] = A8DJ_DEFAULT_NAME;
    ReadDeviceName(portName, sizeof(portName));
    CFStringRef inName = CFStringCreateWithFormat(NULL, NULL, CFSTR("%s MIDI In"), portName);
    CFStringRef outName = CFStringCreateWithFormat(NULL, NULL, CFSTR("%s MIDI Out"), portName);
    e = MIDISourceCreate(gClient, inName, &gSource);
    if (e != noErr) fprintf(stderr, "MIDISourceCreate failed: %d\n", (int)e);
    e = MIDIDestinationCreate(gClient, outName,
                              DestReadProc, NULL, &gDest);
    if (e != noErr) fprintf(stderr, "MIDIDestinationCreate failed: %d\n", (int)e);
    CFRelease(inName);
    CFRelease(outName);
    if (!gSource && !gDest) return 1;
    // Fixed IDs: tools find the ports by them, hosts keep their routing
    // when the device is renamed.
    if (gSource) MIDIObjectSetIntegerProperty(gSource, kMIDIPropertyUniqueID, A8DJ_MIDI_IN_UNIQUE_ID);
    if (gDest) MIDIObjectSetIntegerProperty(gDest, kMIDIPropertyUniqueID, A8DJ_MIDI_OUT_UNIQUE_ID);

    ParserReset();
    printf("hn Audio 8 DJ MIDI agent started\n");
    printf("  virtual ports : %s MIDI In / %s MIDI Out\n", portName, portName);
    printf("  FIFO          : %s (receive) / %s (send)\n", FIFO_TO_HOST, FIFO_TO_DEV);
    fflush(stdout);

    // CoreMIDI callbacks enqueue whole packets. This ordinary thread retries
    // FIFO backpressure/partial writes instead of silently dropping a suffix.
    uint64_t nextNameCheck = 0;
    mach_timebase_info_data_t timebase;
    mach_timebase_info(&timebase);
    const uint64_t nameCheckTicks = NAME_CHECK_SECONDS * 1000000000ull * timebase.denom / timebase.numer;
    while (!gStop) {
        uint64_t now = mach_absolute_time();
        if (now >= nextNameCheck) {
            SyncPortNames(portName, sizeof(portName));
            nextNameCheck = now + nameCheckTicks;
        }
        struct pollfd fds[3] = {
            { .fd = gToHostFd, .events = POLLIN },
            { .fd = gWake[0], .events = POLLIN },
            { .fd = gToDevFd, .events = A8DJ_MidiQueueSize(&gOutputQueue) ? POLLOUT : 0 },
        };
        int r = poll(fds, 3, 500);
        if (r < 0) { if (errno == EINTR) continue; break; }
        if (fds[1].revents & POLLIN) {
            uint8_t wake[256];
            while (read(gWake[0], wake, sizeof(wake)) > 0) {}
        }
        uint8_t outgoing[512];
        size_t count = A8DJ_MidiQueuePeek(&gOutputQueue, outgoing, sizeof(outgoing));
        if (count) {
            ssize_t written = write(gToDevFd, outgoing, count);
            if (written > 0) {
                A8DJ_MidiQueueConsume(&gOutputQueue, (size_t)written);
                gOutBytes += (unsigned long)written;
            } else if (written < 0 && errno != EAGAIN && errno != EINTR) break;
        }
        if (fds[0].revents & (POLLERR | POLLNVAL)) break;
        if (!(fds[0].revents & POLLIN)) continue;
        uint8_t buf[512];
        ssize_t n = read(gToHostFd, buf, sizeof(buf));
        if (n > 0) {
            gInBytes += (unsigned long)n;
            gStamp = mach_absolute_time();
            ParseBytes(buf, (int)n);
        } else if (n < 0 && errno != EAGAIN && errno != EINTR) break;
    }

    printf("\nexit (received %lu bytes / sent %lu bytes / send drops %lu packets)\n",
           gInBytes, (unsigned long)gOutBytes, (unsigned long)gDroppedPackets);
    if (gSource) MIDIEndpointDispose(gSource);
    if (gDest)   MIDIEndpointDispose(gDest);
    if (gClient) MIDIClientDispose(gClient);
    close(gWake[0]); close(gWake[1]);
    close(gToHostFd); close(gToDevFd);
    return 0;
}
