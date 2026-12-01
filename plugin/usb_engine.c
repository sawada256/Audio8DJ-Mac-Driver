/**
 * @file usb_engine.c
 * @brief Isochronous streaming for the Audio 8 DJ, run inside coreaudiod.
 *
 * USB side of the CoreAudio HAL plug-in. Responsibilities:
 * - Firmware: a device still on its EEPROM image (bcdDevice 0x000E) gets the
 *   bundled FX2 image uploaded on a background thread (PrepThread).
 * - Presence: registry-only polling for firmware-ready hardware and for other
 *   programs holding the device (A8DJ_UsbPollDevice).
 * - Open and configure: device and interface, alt setting, pipes, the EP1
 *   handshake and AUDIO_PARAMS (OpenInterface, OpenAndConfigure).
 * - Streaming: a time-constraint thread keeps NBUF_IN isochronous IN and NBUF
 *   isochronous OUT transfers queued, resynchronises transfers whose bus frame
 *   has gone by, re-arms the whole chain as a last resort and keeps both
 *   timelines aligned across the gaps (QueueWithResync, XferComplete).
 * - Clock: the IN stream is the device clock. A delay-locked loop turns
 *   (frames received, bus time) into the anchor published to CoreAudio
 *   (ClockObserve, PublishClock); a drift loop lengthens or shortens OUT
 *   microframes to follow it (DriftAdjust).
 * - Rings: float32 capture and playback rings shared with the HAL IO thread,
 *   indexed by absolute frame position and tagged per session.
 * - EP1 command channel: synchronous commands during setup, an always-posted
 *   asynchronous reader for MIDI input and READ_IO replies, MIDI output.
 * - Latency configuration: the config file sets the transfer geometry, the
 *   safety offsets and the reported latency (LoadConfig).
 * - Diagnostics: status string, status file (/tmp/a8dj-status.txt) and an
 *   event log fed from the streaming thread through a lock-free ring.
 *
 * The idle device link (EP1 without streaming), the input controls and
 * A8DJ_UsbGetStats live in device_link_inc.h, included at the end of this
 * file because it shares the private state.
 *
 * Wire format:
 *   32 bytes = one sample frame = two 16-byte blocks
 *   block = [4 check bytes][3 byte-planes of 4 streams each]
 *   stream s has its sample at [4+s], [8+s], [12+s], most significant first
 *   check(s, blk)   = (s << 1) | (~blk & 1)
 *   channel(s, blk) = s * 2 + (~blk & 1)
 */

#include "usb_engine.h"
#include "midi.h"
#include "audio_ring.h"
#include "status_file.h"
#include "sample_convert.h"
#ifndef A8DJ_STATUS_OPEN
#define A8DJ_STATUS_OPEN A8DJ_OpenStatusFile
#endif
#ifndef A8DJ_LOG_OPEN
#define A8DJ_LOG_OPEN A8DJ_OpenLogFile
#endif
#define A8DJ_EVENT_LOG "/tmp/a8dj-events.log"  ///< Event log written by the monitor thread
#include <time.h>
#include <math.h>
#include <limits.h>

#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/IOCFPlugIn.h>
#include <IOKit/usb/IOUSBLib.h>
#include <mach/mach_time.h>
#include <mach/thread_act.h>
#include <mach/thread_policy.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stdatomic.h>
#include <sys/stat.h>

#include "../firmware/audio8dj_firmware.h"

#define NI_VID          0x17CC  ///< Native Instruments USB vendor ID
#define PID_RUN         0x1978  ///< Audio 8 DJ product ID
#define BCD_UPLOADED    0x0018  ///< bcdDevice once the bundled firmware runs (EEPROM image: 0x000E)
#define FX2_CPUCS       0xE600  ///< FX2 CPU control/status register; 1 holds the 8051 in reset
#define FX2_REQ_FWLOAD  0xA0  ///< FX2 vendor request that writes internal memory

#define EP1_BULK_OUT    0x01  ///< EP1 bulk OUT: commands and MIDI output
#define EP1_BULK_IN     0x81  ///< EP1 bulk IN: command replies and MIDI input
#define EP_ISO_IN       0x82  ///< Isochronous capture endpoint (alt setting 1 only)
#define EP_ISO_OUT      0x06  ///< Isochronous playback endpoint (alt setting 1 only)

/** EP1 command bytes: first byte of a command packet and of its reply. */
#define EP1_CMD_GET_DEVICE_INFO  1
#define EP1_CMD_READ_IO          4   // reply: the six control bytes (a8dj_control.h)
#define EP1_CMD_WRITE_IO         5
#define EP1_CMD_MIDI_READ        6
#define EP1_CMD_MIDI_WRITE       7
#define EP1_CMD_AUDIO_PARAMS     9
#define EP1_CMD_AUTO_MSG        11   // {1,0,0}: device pushes READ_IO replies and MIDI input
#define DEPTH_24                 2  ///< AUDIO_PARAMS sample depth code for 24 bit

#define WIRE_FRAME_BYTES  32  ///< Bytes per sample frame on the wire
#define WIRE_STREAMS       4  ///< Streams per 16-byte block
#define WIRE_BLOCKS        2  ///< Blocks per sample frame

#define ISO_MAXPKT     512  ///< Largest isochronous packet; IN packets sit at this stride
// The queue depth is the dominant term in output latency: the engine reads the
// playback ring NBUF transfers ahead of what the device is playing.
//
// Queue depth is configurable through LoadConfig; see docs/development.md.
#define XFER_UFRAMES_MAX 32  ///< Largest uframes value; sizes the DMA buffers
#define NBUF_MAX          8            // buffers allocated per direction
#define NBUF_OUT_MAX      4            // OUT depth is the output lead; keep it short

static int gUframes = 16;              // microframes per transfer
static int gNbuf    = 4;               // OUT transfers in flight
static int gNbufIn  = 4;               // IN transfers in flight (in_nbuf; default = nbuf)

/** Configured geometry; XFER_FRAMES is one transfer in 1 ms bus frames. */
#define XFER_UFRAMES    gUframes
#define XFER_FRAMES     (gUframes / 8)
#define NBUF            gNbuf
#define NBUF_IN         gNbufIn

// Most sample frames that can land in one microframe, at the highest rate the
// device offers (96 kHz -> 12, plus one for the fractional carry, plus one for
// a lengthened microframe from the drift loop). SubmitOut builds a stack array
// of this many frames, so raising the advertised rates without raising this
// would overflow it -- 192 kHz alone needs 26.
#define OUT_MAX_UFRAME_FRAMES 16
#define A8DJ_MAX_RATE (8000 * (OUT_MAX_UFRAME_FRAMES - 2))  ///< Highest accepted rate, Hz (112000)

// Power of two so ring indexing is a mask. 32768 frames is ~0.68 s at 48 kHz.
#define RING_FRAMES   32768
#define RING_MASK     (RING_FRAMES - 1)

#define NCHUNKS (sizeof(audio8dj_firmware) / sizeof(audio8dj_firmware[0]))  ///< Chunks in the bundled firmware image

/** IOKit device and interface handles. */
typedef IOUSBDeviceInterface       **DevIf;
typedef IOUSBInterfaceInterface182 **IfIf;

/** Per-buffer context, passed as refcon to each isochronous transfer. */
typedef struct {
    int idx;  ///< Buffer index into inBuf/outBuf and the frame lists
    int isInput;  ///< 1 for the IN (capture) chain, 0 for OUT
    int pending; // owned by the USB run-loop thread
    UInt64   busFrame;    // first bus frame (1 ms) the transfer was queued for
    unsigned gapUframes;  // IN: microframes skipped just before this transfer
} XferRef;

/** Engine state; one device per plug-in. */
static struct {
    DevIf   dev;  ///< Device handle, opened by OpenInterface
    IfIf    intf;  ///< Interface handle; retired under ep1Mutex
    UInt8   pipeIsoIn, pipeIsoOut, pipeBulkOut, pipeBulkIn;  ///< Pipe indices from FindPipe, 0 if absent

    pthread_t     thread;  ///< Streaming thread (StreamThread)
    int           threadValid;  // thread was created and not yet joined
    CFRunLoopRef  runLoop;  ///< Streaming thread's run loop, retained
    _Atomic int   running;  ///< Session is live; cleared to stop it
    _Atomic int   started;      // set once the thread has finished setting up
    _Atomic int   startPending; // streaming, but no device frame has arrived yet
    int           cancelStart; // protected by startMutex
    int           startResult;  ///< Result passed to SignalStart
    pthread_mutex_t startMutex;  ///< Guards the start handshake (also used by the link thread)
    pthread_cond_t  startCond;  ///< Signalled by SignalStart and the link thread

    pthread_t     monThread;    // publishes the status file off the RT thread
    int           monValid;  ///< monThread created and not yet joined

    uint8_t         midiRx[512];   // must be at least the pipe's maxPacketSize
    _Atomic int     midiPosted;  ///< The asynchronous EP1 IN read is outstanding
    pthread_mutex_t ep1Mutex;      // EP1 OUT is shared with AUDIO_PARAMS
    _Atomic unsigned midiIn, midiOut;  ///< MIDI bytes received / sent
    _Atomic unsigned midiPkts, midiAcks;   // EP1 IN completions / MIDI_WRITE ACKs
    // Device -> host staging. Written by the EP1 completion on the streaming
    // thread (on the link thread while idle), drained by the MIDI thread.
    // Single producer, single consumer.
    uint8_t         midiRing[4096];
    _Atomic unsigned midiHead, midiTail;  ///< Producer / consumer cursors, free-running
    _Atomic unsigned midiLost;  ///< Bytes dropped because the ring was full
    _Atomic unsigned midiSendFails;              // MIDI_WRITE attempts that failed
    _Atomic int      midiSendLastErr;            // their last IOReturn / reason

    // Device link: interface and EP1 kept open while no stream runs, so MIDI
    // and the input controls work without audio (device_link_inc.h).
    _Atomic int      linkUp;  ///< Idle link is running (or being set up)
    pthread_t        linkThread;
    int              linkValid;      // linkThread created and not yet joined
    CFRunLoopRef     linkRunLoop;  ///< Link thread's run loop, retained
    uint16_t         fwVersion;      // from GET_DEVICE_INFO, 0 if unknown
    _Atomic uint64_t ctlPacked;      // last control bytes, packed LE; written on EP1 completion
    _Atomic int      ctlKnown;  ///< ctlPacked holds a READ_IO reply from this connection
    _Atomic unsigned ctlGen;         // bumps when the control state changes
    unsigned         ctlSeenGen;     // presence-thread side
    int              ctlRestorePending;  ///< Restore the saved state on the next control change
    uint64_t         presentID;      // registry ID of the ready device (PollDevice)
    uint64_t         ctlRestoredFor; // connection the saved state was restored for
    _Atomic int      linkReady;      // link thread has posted (or failed to post) the reader
    double           linkRetryAt;    // LinkUp backoff after a failed open
    double           linkBackoff;  ///< Current backoff in seconds (2 to 30)
    int              linkAlt;        // alt setting the idle link runs on
    _Atomic int      ep1LastCmd;     // diagnostics: command byte of the last EP1 IN packet
    _Atomic int      ep1LastResult;  // diagnostics: IOReturn of the last EP1 IN completion
    int              ctlHaveSaved;  ///< ctlSaved holds a valid state
    int              ctlSavedLoaded;  ///< The state file has been read once
    A8DJ_Control     ctlSaved;  ///< Last saved control state

    int           buffersQuarantined; // undrained DMA buffers must never be reused
    int           inited;       // one-time setup done
    pthread_t     prepThread;   // uploads the firmware ahead of first use
    int           prepValid;    // prepThread created and not yet joined
    _Atomic int   prepBusy;     // prepThread still running
    _Atomic int   prepDone;     // a prepare pass has completed

    _Atomic int rate;  ///< Sample rate of the current session, Hz
    uint64_t uframeCursor;  ///< OUT microframe counter driving SamplesInUframe

    uint8_t        *inBuf[NBUF_MAX],  *outBuf[NBUF_MAX];  ///< DMA buffers, XFER_UFRAMES_MAX * ISO_MAXPKT bytes each
    IOUSBIsocFrame *inList[NBUF_MAX], *outList[NBUF_MAX];  ///< Per-microframe descriptors
    XferRef         inRef[NBUF_MAX],   outRef[NBUF_MAX];  ///< Transfer contexts (refcon)
    UInt64          nextIn, nextOut;  ///< Bus frame (1 ms) each chain continues at
    _Atomic int     inflight;  ///< Transfers queued and not yet completed

    Float32 *capture;    // device -> host
    Float32 *playback;   // host -> device
    A8DJ_RingSlot *captureSlots, *playbackSlots;  ///< Per-frame tags for the rings (audio_ring.h)
    int buffersReady;  ///< All long-lived buffers were allocated

    _Atomic uint64_t  clockSequence; // even = coherent clock publication
    _Atomic uint64_t  clockSeed;         // bumped per session; CoreAudio uses it
                                         // to notice the timeline restarted
    _Atomic uint64_t  deviceFrames;      // frames clocked in from the device
    _Atomic uint64_t  deviceHostTime;    // mach_absolute_time at that count
    _Atomic uint64_t  outFrames;         // frames handed to the OUT pipe
    uint64_t          outBytePos;        // position in the continuous block stream

    // Instrumentation: peaks tell us whether we are reading the part of the
    // playback ring CoreAudio actually wrote.
    _Atomic float lastOutPeak, lastInPeak;
    uint32_t leadFrames;                 // how far ahead of the device we read
    _Atomic unsigned resyncs;                    // transfers rescheduled after falling behind
    _Atomic unsigned submitFails;                // transfers that could not be rescheduled
    _Atomic unsigned rearms;                     // whole-chain restarts
    _Atomic long lastDriftErr;
    double   driftAvg;                   // smoothed outFrames - deviceFrames - lead
    int      driftPrimed;  ///< driftAvg has been seeded
    _Atomic unsigned driftFix;                   // microframes lengthened or shortened
    _Atomic uint64_t lastWriteFrame;             // where CoreAudio last wrote
    _Atomic uint64_t lastWriteEnd;               // one past the last frame it wrote
    _Atomic uint32_t lastWriteFrames;            // size of its last write (its buffer)

    // Pop-noise accounting. A click has exactly three possible origins and
    // these separate them:
    //   xferErr/frErr/shortIn  the bus or the device did not deliver
    //   outStarve/outMargin    we sent the device ring contents CoreAudio had
    //                          not written yet, i.e. our own scheduling
    //   all zero               the glitch is analog, downstream of the data
    _Atomic unsigned xferErrIn, xferErrOut;      // completions that failed outright
    _Atomic unsigned frErrIn, frErrOut;          // microframes with a non-zero frStatus
    _Atomic unsigned shortIn;                    // microframes the device left empty
    _Atomic unsigned outStarve;                  // output read ahead of CoreAudio
    _Atomic unsigned outIdleEvents;              // times CoreAudio stopped writing output
    int      outIdle;                            // streaming thread only
    uint64_t outIdleStart;                       // frame where writes stopped
    unsigned starveRun;                          // short microframes not yet classified
    long     starveRunMin;  ///< Smallest margin within starveRun
    _Atomic unsigned startStarve;                // same, but in the first second
    _Atomic long outMarginMin;               // closest approach, in frames
    _Atomic unsigned inStarve;                   // capture read ahead of the device
    _Atomic long inMarginMin;                // closest approach, in frames
    _Atomic unsigned inGap;                      // capture frames never filled
    _Atomic unsigned inLostFrames;               // capture frames counted as silence
    unsigned publishTick;  ///< Reset per session, otherwise unused

    // Microframes the bus skipped because a transfer had to be rescheduled.
    // The device kept converting through them, so the timelines must too.
    unsigned pendingInGapUframes, pendingOutGapUframes;
    double   inLossCarry;                        // fractional frames of lost IN time

    // Clock filter: a delay-locked loop over (frames received, bus time).
    // Run on the streaming thread only; the result goes out via PublishClock.
    int      dllPrimed;  ///< Filter has its first observation
    uint64_t dllPos;  ///< Frame position of the last update
    double   dllTime, dllTicksPerFrame, dllNominal;  ///< Filtered time at dllPos, period estimate, nominal period (mach ticks)
    double   dllB, dllC;  ///< Unused
    _Atomic long     clockErrMaxUs;              // worst raw-vs-filtered disagreement
    _Atomic unsigned clockResets;                // filter restarts after a jump

    // Diagnostics, to tell apart what a single cumulative counter cannot:
    // which direction fell behind, how late the callbacks were running, and
    // whether clock error is constant or only appears around those events.
    _Atomic unsigned resyncsIn, resyncsOut;
    _Atomic long     clockErrWinUs;              // max since the monitor last looked
    _Atomic int      cbLateWinMs, cbLateMaxMs;   // IN completion delay past its last bus frame
    _Atomic long     inMarginWin, outMarginWin;  // closest approach since last look
    uint64_t         sessionHost;                // mach time streaming started
    uint64_t         lastSpikeHost;              // rate-limits clock-spike events
    // Events from the streaming thread (single producer) to the monitor
    // thread (single consumer). Overwrites when full; the consumer notices.
    struct {
        uint64_t host;  ///< mach time of the event
        int      kind, a, b, c;  ///< EV_* code and its values (see MonitorTick)
    } events[64];
    _Atomic unsigned evHead;  ///< Producer cursor (streaming thread), free-running
    unsigned evTail;  ///< Consumer cursor (monitor thread)

    char status[64];  ///< Short state string, guarded by gStatusMutex
} g;

/** Event kinds pushed to g.events and written to the event log by MonitorTick. */
enum { EV_RESYNC_IN = 1, EV_RESYNC_OUT, EV_REARM, EV_CLOCK_RESET, EV_CLOCK_SPIKE,
       EV_OUT_IDLE, EV_OUT_RESUME, EV_SUBMIT_FAIL };
#define EVENT_RING 64u  ///< Capacity of g.events

/**
 * Appends one event to the event ring for the monitor thread.
 *
 * Streaming thread only. No locks, no IO.
 *
 * Overwrites the oldest entry when the ring is full; MonitorTick notices and
 * reports the loss.
 *
 * @param kind EV_* code.
 * @param a    First event value (meaning per kind, see MonitorTick).
 * @param b    Second event value.
 * @param c    Third event value.
 * @param host mach time of the event, 0 for now.
 */
static void PushEventCode(int kind, int a, int b, int c, uint64_t host)
{
    unsigned head = atomic_load_explicit(&g.evHead, memory_order_relaxed);
    unsigned i = head % EVENT_RING;
    g.events[i].host = host ? host : mach_absolute_time();
    g.events[i].kind = kind;
    g.events[i].a = a;
    g.events[i].b = b;
    g.events[i].c = c;
    atomic_store_explicit(&g.evHead, head + 1, memory_order_release);
}

/**
 * Appends an event with c = 0. Streaming thread only.
 *
 * @param kind EV_* code.
 * @param a    First event value.
 * @param b    Second event value.
 * @param host mach time of the event, 0 for now.
 */
static void PushEvent(int kind, int a, int b, uint64_t host)
{
    PushEventCode(kind, a, b, 0, host);
}

/**
 * Raises *v to x if x is larger (lock-free CAS loop).
 *
 * @param v Value to update.
 * @param x Candidate.
 */
static inline void AtomicMaxLong(_Atomic long *v, long x)
{
    long cur = atomic_load_explicit(v, memory_order_relaxed);
    while (x > cur && !atomic_compare_exchange_weak(v, &cur, x)) {}
}

/**
 * Lowers *v to x if x is smaller (lock-free CAS loop).
 *
 * @param v Value to update.
 * @param x Candidate.
 */
static inline void AtomicMinLong(_Atomic long *v, long x)
{
    long cur = atomic_load_explicit(v, memory_order_relaxed);
    while (x < cur && !atomic_compare_exchange_weak(v, &cur, x)) {}
}

/**
 * Raises *v to x if x is larger (lock-free CAS loop).
 *
 * @param v Value to update.
 * @param x Candidate.
 */
static inline void AtomicMaxInt(_Atomic int *v, int x)
{
    int cur = atomic_load_explicit(v, memory_order_relaxed);
    while (x > cur && !atomic_compare_exchange_weak(v, &cur, x)) {}
}

/**
 * Publishes the clock anchor read by A8DJ_UsbGetClock.
 *
 * Seqlock writer: clockSequence is odd while the pair is written, so readers
 * retry instead of seeing half an update. Written by the streaming thread, or
 * by session setup and reset while no transfer runs.
 *
 * @param frames     Device frames received.
 * @param hostTime   mach host time at which they were complete.
 * @param newSession Nonzero bumps clockSeed so CoreAudio sees a new timeline.
 */
static void PublishClock(uint64_t frames, uint64_t hostTime, int newSession)
{
    atomic_fetch_add(&g.clockSequence, 1);
    if (newSession) atomic_fetch_add(&g.clockSeed, 1);
    atomic_store(&g.deviceFrames, frames);
    atomic_store(&g.deviceHostTime, hostTime);
    atomic_fetch_add(&g.clockSequence, 1);
}

static pthread_mutex_t gStatusMutex = PTHREAD_MUTEX_INITIALIZER;      ///< Guards g.status
static pthread_mutex_t gStatusFileMutex = PTHREAD_MUTEX_INITIALIZER;  ///< Serialises status file writes

/**
 * Sets the short status string (printf style, truncated to 63 characters).
 *
 * Takes gStatusMutex, so not for the completion callbacks.
 *
 * @param fmt printf format.
 * @param ... Format arguments.
 */
static void SetStatus(const char *fmt, ...)
{
    char value[sizeof(g.status)] = {0};
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(value, sizeof(value), fmt, ap);
    va_end(ap);
    pthread_mutex_lock(&gStatusMutex);
    memcpy(g.status, value, sizeof(value));
    pthread_mutex_unlock(&gStatusMutex);
}

/**
 * Returns a copy of the status string.
 *
 * The copy is thread-local and stays valid until the same thread calls again.
 *
 * @return The status, or "idle" if none was set.
 */
const char *A8DJ_UsbStatus(void)
{
    static _Thread_local char value[sizeof(g.status)];
    pthread_mutex_lock(&gStatusMutex);
    memcpy(value, g.status, sizeof(value));
    pthread_mutex_unlock(&gStatusMutex);
    return value[0] ? value : "idle";
}

/**
 * Sample frames covered by one transfer, truncated.
 *
 * One transfer covers XFER_UFRAMES microframes; NBUF of them are always queued,
 * so the OUT read pointer runs that far ahead of what the device has played.
 *
 * @param inRate Sample rate in Hz.
 * @return Frames per transfer.
 */
uint32_t A8DJ_UsbTransferFrames(double inRate)
{
    return (uint32_t)(XFER_UFRAMES * (inRate / 8000.0));
}

/**
 * How far ahead of the device's play position the engine reads the playback
 * ring: NBUF transfers.
 *
 * @param inRate Sample rate in Hz.
 * @return Lead in frames.
 */
uint32_t A8DJ_UsbOutputLeadFrames(double inRate)
{
    return NBUF * A8DJ_UsbTransferFrames(inRate);
}

// Tuning read from the config file, in microseconds so one value holds at
// every rate. See LoadConfig.
static int gInMarginUs     = -1;   // -1: one transfer
static int gOutMarginUs    = 0;
static int gHwLatencyInUs  = 0;
static int gHwLatencyOutUs = 0;
static int gInNbufKey  = -1;   // in_nbuf from the file, -1 if absent
static int gLinkAltKey = -1;   // link_alt from the file: force the idle alt setting

/**
 * Converts microseconds to frames, rounded to nearest.
 *
 * @param us     Time in microseconds.
 * @param inRate Sample rate in Hz.
 * @return Frames, 0 for us <= 0 or an invalid rate.
 */
static uint32_t UsToFrames(int us, double inRate)
{
    if (us <= 0 || !(inRate > 0)) return 0;
    return (uint32_t)llround((double)us * inRate / 1.0e6);
}

/**
 * Safety offset reported to CoreAudio (kAudioDevicePropertySafetyOffset).
 *
 * How far from "now" CoreAudio must stay.
 *
 * Output: the engine reads the ring when it queues a transfer, NBUF transfers
 * ahead of the bus, and that transfer spans one more. Anything less and
 * CoreAudio writes frames the engine has already sent.
 *
 * Input: frames arrive a whole transfer at a time, so the newest transfer's
 * worth is never readable yet; the margin on top covers completion latency
 * and the device's uneven packet sizes.
 *
 * @param inRate  Sample rate in Hz.
 * @param isInput Nonzero for the input side.
 * @return Offset in frames.
 */
uint32_t A8DJ_UsbSafetyOffsetFrames(double inRate, int isInput)
{
    uint32_t xfer = A8DJ_UsbTransferFrames(inRate);
    if (isInput)
        return xfer + (gInMarginUs < 0 ? xfer : UsToFrames(gInMarginUs, inRate));
    return A8DJ_UsbOutputLeadFrames(inRate) + xfer + UsToFrames(gOutMarginUs, inRate);
}

/**
 * Latency reported to CoreAudio (kAudioDevicePropertyLatency), from
 * hw_latency_in_us / hw_latency_out_us.
 *
 * What lies outside the published timeline: converters and the device's own
 * buffering. The queue lead is already in the safety offset; reporting it
 * here as well counted it twice in every app's latency compensation.
 *
 * @param inRate  Sample rate in Hz.
 * @param isInput Nonzero for the input side.
 * @return Latency in frames.
 */
uint32_t A8DJ_UsbDeviceLatencyFrames(double inRate, int isInput)
{
    return UsToFrames(isInput ? gHwLatencyInUs : gHwLatencyOutUs, inRate);
}

/**
 * Signed distance a - b between two frame positions, saturated to +-INT64_MAX.
 *
 * @param a Frame position.
 * @param b Frame position.
 * @return a - b.
 */
static int64_t FrameDistance(uint64_t a, uint64_t b)
{
    if (a >= b) return a - b > INT64_MAX ? INT64_MAX : (int64_t)(a - b);
    return b - a > INT64_MAX ? -INT64_MAX : -(int64_t)(b - a);
}

// Per-second view, kept by the monitor thread and shown in the status file.
static _Atomic long gSecClockErrUs;
static _Atomic long gSecInMargin = 1L << 30, gSecOutMargin = 1L << 30;
static _Atomic int  gSecCbLateMs;

/**
 * Formats a margin for the status file; values >= 2^30 (nothing measured yet)
 * print as "-".
 *
 * @param buf Output buffer.
 * @param cap Size of buf.
 * @param v   Margin in frames.
 */
static void FormatMargin(char *buf, size_t cap, long v)
{
    if (v >= (1L << 30)) snprintf(buf, cap, "-");
    else snprintf(buf, cap, "%ld", v);
}

/**
 * Rewrites /tmp/a8dj-status.txt with the counters and the MIDI state.
 *
 * The device name is cached by CoreAudio, so it cannot report live state.
 *
 * Does file IO under gStatusFileMutex: never call it from a completion callback.
 */
static void PublishStatus(void)
{
    char secIn[24], secOut[24];
    FormatMargin(secIn, sizeof(secIn), gSecInMargin);
    FormatMargin(secOut, sizeof(secOut), gSecOutMargin);
    pthread_mutex_lock(&gStatusFileMutex);
    FILE *f = A8DJ_STATUS_OPEN("/tmp/a8dj-status.txt");
    if (!f) { pthread_mutex_unlock(&gStatusFileMutex); return; }
    fprintf(f,
            "%s rate=%d\n"
            "deviceFrames = %llu   (isoc IN frames received = published clock)\n"
            "outFrames    = %llu   (OUT read position)\n"
            "lastWrite    = %llu   (last position CoreAudio wrote)\n"
            "out-read - device = %lld frames\n"
            "CoreAudio write - out-read = %lld frames\n"
            "capture peak = %.4f\n"
            "playback peak (as read) = %.4f\n"
            "drift correction error = %ld frames\n"
            "resync=%u submitFail=%u rearm=%u\n"
            "USB: transfer errors in=%u out=%u  uframe errors in=%u out=%u  empty in=%u  short in=%u\n"
            "output starve=%u (at start %u)  min margin=%ld frames  clock corrections=%u\n"
            "output idle=%u%s (not counted as starve while CoreAudio writes no output)\n"
            "capture starve=%u  min margin=%ld frames  gaps filled with silence=%u frames\n"
            "clock: max error=%ld us  filter restarts=%u\n"
            "resync split: IN=%u OUT=%u  max completion delay=%d ms\n"
            "last second: max clock error=%ld us  max completion delay=%d ms  min capture margin=%s  min output margin=%s\n"
            "event log: " A8DJ_EVENT_LOG "\n"
            "MIDI in=%u bytes out=%u bytes  EP1 packets=%u (ACK %u) reader %s  lost %u\n"
            "MIDI send failures=%u (last 0x%08x, retried)\n"
            "MIDI ports: %s\n",
            A8DJ_UsbStatus(), g.rate,
            (unsigned long long)g.deviceFrames,
            (unsigned long long)g.outFrames,
            (unsigned long long)g.lastWriteFrame,
            (long long)FrameDistance(g.outFrames, g.deviceFrames),
            (long long)FrameDistance(g.lastWriteFrame, g.outFrames),
            g.lastInPeak, g.lastOutPeak, g.lastDriftErr,
            g.resyncs, g.submitFails, g.rearms,
            g.xferErrIn, g.xferErrOut, g.frErrIn, g.frErrOut, g.shortIn, g.inGap,
            g.outStarve, g.startStarve, g.outMarginMin, g.driftFix,
            g.outIdleEvents, g.outIdle ? " (idle now)" : "",
            g.inStarve, g.inMarginMin, g.inLostFrames,
            g.clockErrMaxUs, g.clockResets,
            g.resyncsIn, g.resyncsOut, g.cbLateMaxMs,
            (long)gSecClockErrUs, (int)gSecCbLateMs, secIn, secOut,
            g.midiIn, g.midiOut,
            g.midiPkts, g.midiAcks, g.midiPosted ? "posted" : "none", g.midiLost,
            g.midiSendFails, (unsigned)g.midiSendLastErr, A8DJ_MidiStatus());
    fclose(f);
    pthread_mutex_unlock(&gStatusFileMutex);
}

#pragma mark - Wire helpers

/**
 * Maps a wire stream and block to its channel.
 *
 * @param stream Stream 0..3 within the block.
 * @param blk    Block index; only its parity matters.
 * @return Channel 0..7.
 */
static inline int     WireChannel(int stream, int blk) { return stream * 2 + (~blk & 1); }

#pragma mark - Device discovery and firmware

/**
 * Builds an IOKit matching dictionary for NI_VID / PID_RUN.
 *
 * @return New dictionary (IOServiceGetMatchingServices consumes it), or NULL.
 */
static CFMutableDictionaryRef DeviceMatching(void)
{
    CFMutableDictionaryRef match = IOServiceMatching(kIOUSBDeviceClassName);
    if (!match) return NULL;
    int vendor = NI_VID, product = PID_RUN;
    CFNumberRef vid = CFNumberCreate(NULL, kCFNumberIntType, &vendor);
    CFNumberRef pid = CFNumberCreate(NULL, kCFNumberIntType, &product);
    if (!vid || !pid) {
        if (vid) CFRelease(vid);
        if (pid) CFRelease(pid);
        CFRelease(match);
        return NULL;
    }
    CFDictionarySetValue(match, CFSTR("idVendor"), vid);
    CFDictionarySetValue(match, CFSTR("idProduct"), pid);
    CFRelease(vid); CFRelease(pid);
    return match;
}

/**
 * Finds the first Audio 8 DJ and returns its device interface, not opened.
 *
 * MACH_PORT_NULL selects the default main port; kIOMainPortDefault needs macOS 12.
 *
 * @param outPid Receives the product ID; may be NULL.
 * @param outRel Receives bcdDevice; may be NULL.
 * @return Device interface the caller must Release, or NULL.
 */
static DevIf FindDevice(uint16_t *outPid, uint16_t *outRel)
{
    CFMutableDictionaryRef match = DeviceMatching();
    if (!match) return NULL;

    io_iterator_t iter = IO_OBJECT_NULL;
    if (IOServiceGetMatchingServices(MACH_PORT_NULL, match, &iter) != KERN_SUCCESS)
        return NULL;

    DevIf found = NULL;
    io_service_t svc;
    while ((svc = IOIteratorNext(iter))) {
        IOCFPlugInInterface **plug = NULL;
        SInt32 score = 0;
        kern_return_t kr = IOCreatePlugInInterfaceForService(
            svc, kIOUSBDeviceUserClientTypeID, kIOCFPlugInInterfaceID, &plug, &score);
        IOObjectRelease(svc);
        if (kr != KERN_SUCCESS || !plug) continue;

        DevIf dev = NULL;
        (*plug)->QueryInterface(plug, CFUUIDGetUUIDBytes(kIOUSBDeviceInterfaceID), (LPVOID *)&dev);
        (*plug)->Release(plug);
        if (!dev) continue;

        UInt16 vid = 0, pid = 0, rel = 0;
        (*dev)->GetDeviceVendor(dev, &vid);
        (*dev)->GetDeviceProduct(dev, &pid);
        (*dev)->GetDeviceReleaseNumber(dev, &rel);
        if (vid == NI_VID && pid == PID_RUN) {
            if (outPid) *outPid = pid;
            if (outRel) *outRel = rel;
            found = dev;
            break;
        }
        (*dev)->Release(dev);
    }
    IOObjectRelease(iter);
    return found;
}

// Other programs holding the device. Their requests delay our isochronous
// transfers (measured: Chrome and UA Connect cause resyncs and dropouts).
static pthread_mutex_t gForeignMutex = PTHREAD_MUTEX_INITIALIZER;
static char gForeign[128];

/**
 * Parses an IOUserClientCreator string ("pid N, name").
 *
 * @param creator Property value.
 * @param selfPid Our own pid; its clients are not foreign.
 * @param name    Receives the process name.
 * @param cap     Size of name.
 * @return Nonzero if it parsed, belongs to another process and has a name.
 */
static int ForeignClientName(const char *creator, int selfPid, char *name, size_t cap)
{
    int pid = 0, at = 0;
    if (sscanf(creator, "pid %d, %n", &pid, &at) != 1 || at == 0 || pid == selfPid) return 0;
    snprintf(name, cap, "%s", creator + at);
    return name[0] != 0;
}

/**
 * Appends name to a ", "-separated list unless it is already there.
 *
 * @param list List to extend.
 * @param cap  Size of list.
 * @param name Name to add.
 */
static void ForeignAdd(char *list, size_t cap, const char *name)
{
    size_t n = strlen(name);
    for (const char *p = list; (p = strstr(p, name)); p += n)
        if ((p == list || (p >= list + 2 && p[-2] == ',' && p[-1] == ' ')) && (p[n] == 0 || p[n] == ',')) return;
    size_t used = strlen(list);
    snprintf(list + used, cap - used, "%s%s", used ? ", " : "", name);
}

/**
 * Stores the foreign client list under gForeignMutex.
 *
 * @param list ", "-separated process names.
 */
static void SetForeignClients(const char *list)
{
    pthread_mutex_lock(&gForeignMutex);
    snprintf(gForeign, sizeof(gForeign), "%s", list);
    pthread_mutex_unlock(&gForeignMutex);
}

/**
 * Collects the creators of all user clients below the device, except ours.
 *
 * @param device Registry entry of the Audio 8 DJ.
 */
static void ScanForeignClients(io_service_t device)
{
    char list[sizeof(gForeign)] = "";
    io_iterator_t it = IO_OBJECT_NULL;
    if (IORegistryEntryCreateIterator(device, kIOServicePlane, kIORegistryIterateRecursively, &it) == KERN_SUCCESS) {
        io_registry_entry_t e;
        while ((e = IOIteratorNext(it))) {
            CFTypeRef v = IORegistryEntryCreateCFProperty(e, CFSTR("IOUserClientCreator"), NULL, 0);
            char creator[96], name[64];
            if (v && CFGetTypeID(v) == CFStringGetTypeID() &&
                CFStringGetCString(v, creator, sizeof(creator), kCFStringEncodingUTF8) &&
                ForeignClientName(creator, getpid(), name, sizeof(name)))
                ForeignAdd(list, sizeof(list), name);
            if (v) CFRelease(v);
            IOObjectRelease(e);
        }
        IOObjectRelease(it);
    }
    SetForeignClients(list);
}

// USB serial number of the last ready device; kept after a disconnect so the
// device keeps its configured name (see device_name_inc.h).
static pthread_mutex_t gSerialMutex = PTHREAD_MUTEX_INITIALIZER;
static char gSerial[32];

/**
 * Stores the serial number under gSerialMutex, without trailing spaces (the
 * device pads it: "SN-KT9FS65MTQ   ").
 *
 * @param raw Serial number as the device reports it.
 */
static void SetSerial(const char *raw)
{
    pthread_mutex_lock(&gSerialMutex);
    snprintf(gSerial, sizeof(gSerial), "%s", raw);
    for (size_t n = strlen(gSerial); n && gSerial[n - 1] == ' '; n--) gSerial[n - 1] = 0;
    pthread_mutex_unlock(&gSerialMutex);
}

/**
 * Reads the "USB Serial Number" property of the device.
 *
 * @param device Registry entry of the Audio 8 DJ.
 */
static void ReadSerial(io_service_t device)
{
    char serial[sizeof(gSerial)] = "";
    CFTypeRef v = IORegistryEntryCreateCFProperty(device, CFSTR(kUSBSerialNumberString), NULL, 0);
    if (v && CFGetTypeID(v) == CFStringGetTypeID())
        CFStringGetCString(v, serial, sizeof(serial), kCFStringEncodingUTF8);
    if (v) CFRelease(v);
    if (serial[0]) SetSerial(serial);
}

/**
 * Looks up the firmware-ready Audio 8 DJ in the IORegistry.
 *
 * Registry-only discovery: do not open unrelated USB devices or claim the
 * audio interface while checking presence. The registry ID changes on replug.
 * Also refreshes the foreign client list for that device.
 *
 * @param needsFirmware Set to 1 if a device on its EEPROM image (bcdDevice
 *                      0x000E) was seen, else 0.
 * @return Registry entry ID of the device running the bundled firmware, 0 if none.
 */
static uint64_t ReadyDeviceID(int *needsFirmware)
{
    *needsFirmware = 0;
    CFMutableDictionaryRef match = DeviceMatching();
    if (!match) return 0;
    io_iterator_t iter = IO_OBJECT_NULL;
    if (IOServiceGetMatchingServices(MACH_PORT_NULL, match, &iter) != KERN_SUCCESS)
        return 0;
    uint64_t identity = 0;
    io_service_t svc;
    while ((svc = IOIteratorNext(iter))) {
        CFTypeRef value = IORegistryEntryCreateCFProperty(svc, CFSTR("bcdDevice"), NULL, 0);
        int release = 0;
        if (value && CFGetTypeID(value) == CFNumberGetTypeID())
            CFNumberGetValue(value, kCFNumberIntType, &release);
        if (value) CFRelease(value);
        if (release == BCD_UPLOADED) {
            IORegistryEntryGetRegistryEntryID(svc, &identity);
            ScanForeignClients(svc);
            ReadSerial(svc);
        }
        else if (release == 0x000e)
            *needsFirmware = 1;
        IOObjectRelease(svc);
        if (identity) break;
    }
    IOObjectRelease(iter);
    return identity;
}

/**
 * Records which device connection is present (0 = none). A new connection
 * forgets the old control state here, before the link sends its first READ_IO:
 * the device answers only that one, so its reply must never be discarded.
 *
 * @param identity Registry ID from ReadyDeviceID, 0 for none.
 */
static void SetPresent(uint64_t identity)
{
    if (identity != g.presentID) g.ctlKnown = 0;
    g.presentID = identity;
}

/**
 * Presence check for the HAL.
 *
 * Called by the HAL presence worker, serialized with Start/Stop. Firmware
 * preparation stays on its own thread and is retried after every cold replug.
 *
 * Reports nothing while the long-lived buffers are missing or quarantined,
 * while a started session is no longer running, or while firmware preparation
 * runs. Starts a prepare pass at most every 2 s while a device on its EEPROM
 * image is present and no streaming thread exists.
 *
 * @return Registry ID of the firmware-ready device, 0 if none or not known now.
 */
uint64_t A8DJ_UsbPollDevice(void)
{
    if (g.buffersQuarantined || !g.buffersReady ||
        (g.threadValid && g.started && !g.running)) return 0;
    int needsFirmware = 0;
    uint64_t identity = ReadyDeviceID(&needsFirmware);
    if (g.prepBusy) return 0;
    SetPresent(identity);
    static CFAbsoluteTime nextPrepare = 0;
    CFAbsoluteTime now = CFAbsoluteTimeGetCurrent();
    if (!identity && needsFirmware && !g.threadValid && now >= nextPrepare) {
        nextPrepare = now + 2.0;
        g.prepDone = 0;
        A8DJ_UsbPrepare();
    }
    return identity;
}

/**
 * Uploads the bundled firmware image with FX2 vendor requests.
 *
 * The device boots from EEPROM at bcdDevice 0x000E; the bundled image reports
 * 0x0018. Uploading it makes the device drop off the bus and come back.
 *
 * Holds the 8051 in reset through CPUCS, writes every chunk except CPUCS, then
 * releases the reset. Opens and closes the device itself.
 *
 * @param dev Device interface, not open.
 * @return 0 on success, -1 on failure.
 */
static int UploadFirmware(DevIf dev)
{
    IOUSBDevRequest req = {
        .bmRequestType = USBmakebmRequestType(kUSBOut, kUSBVendor, kUSBDevice),
        .bRequest      = FX2_REQ_FWLOAD,
        .wIndex        = 0,
    };
    uint8_t hold = 1, go = 0;

    if ((*dev)->USBDeviceOpen(dev) != KERN_SUCCESS) return -1;

    req.wValue = FX2_CPUCS; req.wLength = 1; req.pData = &hold;
    if ((*dev)->DeviceRequest(dev, &req) != KERN_SUCCESS) goto fail;

    for (size_t i = 0; i < NCHUNKS; i++) {
        const FirmwareChunk *c = &audio8dj_firmware[i];
        if (c->address == FX2_CPUCS) continue;
        req.wValue  = c->address;
        req.wLength = c->length;
        req.pData   = (void *)c->data;
        if ((*dev)->DeviceRequest(dev, &req) != KERN_SUCCESS) goto fail;
    }

    req.wValue = FX2_CPUCS; req.wLength = 1; req.pData = &go;
    if ((*dev)->DeviceRequest(dev, &req) != KERN_SUCCESS) goto fail;

    (*dev)->USBDeviceClose(dev);
    return 0;

fail:
    (*dev)->USBDeviceClose(dev);
    return -1;
}

/**
 * Finds the pipe of an endpoint on the interface's current alt setting.
 *
 * @param intf      Open interface.
 * @param epAddress Endpoint address, bit 7 set for IN.
 * @return Pipe index (1-based), 0 if the endpoint is not present.
 */
static UInt8 FindPipe(IfIf intf, uint8_t epAddress)
{
    UInt8 n = 0;
    (*intf)->GetNumEndpoints(intf, &n);
    const UInt8 wantNum = epAddress & 0x0F;
    const UInt8 wantDir = (epAddress & 0x80) ? kUSBIn : kUSBOut;

    for (UInt8 i = 1; i <= n; i++) {
        UInt8 dir = 0, num = 0, tt = 0, interval = 0;
        UInt16 mps = 0;
        if ((*intf)->GetPipeProperties(intf, i, &dir, &num, &tt, &mps, &interval) != KERN_SUCCESS)
            continue;
        if (num == wantNum && dir == wantDir) return i;
    }
    return 0;
}

/**
 * Sends one EP1 command synchronously: the command byte and up to 63 payload bytes.
 *
 * Timeouts: 200 ms without data, 500 ms in total. Does not take ep1Mutex.
 *
 * @param cmd     EP1_CMD_* byte.
 * @param payload Payload; may be NULL when len is 0.
 * @param len     Payload length, 0..63.
 * @return 0 on success, -1 on invalid arguments or a failed write.
 */
static int Ep1Send(uint8_t cmd, const uint8_t *payload, int len)
{
    if (len < 0 || len > 63 || (len && !payload)) return -1;
    uint8_t buf[64];
    memset(buf, 0, sizeof(buf));
    buf[0] = cmd;
    if (payload && len > 0) memcpy(buf + 1, payload, (size_t)len);
    return (*g.intf)->WritePipeTO(g.intf, g.pipeBulkOut, buf, (UInt32)(1 + len), 200, 500)
           == KERN_SUCCESS ? 0 : -1;
}

/**
 * Reads one EP1 IN packet synchronously.
 *
 * Timeouts: 200 ms without data, 800 ms in total.
 *
 * @param buf    Receive buffer.
 * @param cap    Size of buf.
 * @param outLen Receives the packet length; may be NULL.
 * @return 0 on success, -1 on failure or timeout.
 */
static int Ep1Recv(uint8_t *buf, UInt32 cap, UInt32 *outLen)
{
    UInt32 got = cap;
    if ((*g.intf)->ReadPipeTO(g.intf, g.pipeBulkIn, buf, &got, 200, 800) != KERN_SUCCESS)
        return -1;
    if (outLen) *outLen = got;
    return 0;
}

/**
 * Discards stale EP1 IN packets (at most 16, 20/40 ms timeouts).
 *
 * EP1 IN carries two unrelated things: the reply to whatever command we last
 * wrote, and MIDI the device pushes on its own. A packet left over from the
 * previous session desynchronises every exchange after it -- the reply to
 * GET_DEVICE_INFO is read as the reply to AUDIO_PARAMS, which is exactly the
 * "audio-params-no-ack" this used to fail with once MIDI IN started working.
 * So empty the pipe before talking to the device.
 */
static void Ep1Drain(void)
{
    uint8_t scratch[512];
    for (int i = 0; i < 16; i++) {
        UInt32 got = sizeof(scratch);
        if ((*g.intf)->ReadPipeTO(g.intf, g.pipeBulkIn, scratch, &got, 20, 40) != KERN_SUCCESS)
            return;                              // timed out: nothing left
        if (got == 0) return;
    }
}

/**
 * Sends an EP1 command and waits for its reply, up to 3 attempts.
 *
 * One command and its reply, with the pipe drained first and the command byte
 * checked, so a stray packet costs one retry instead of the whole session.
 *
 * @param cmd     EP1_CMD_* byte.
 * @param payload Payload; may be NULL when len is 0.
 * @param len     Payload length, 0..63.
 * @param reply   Receives the reply packet (reply[0] == cmd).
 * @param cap     Size of reply.
 * @param outLen  Receives the reply length; may be NULL.
 * @return 0 when a reply with the matching command byte arrived, -1 otherwise.
 */
static int Ep1Cmd(uint8_t cmd, const uint8_t *payload, int len,
                  uint8_t *reply, UInt32 cap, UInt32 *outLen)
{
    for (int attempt = 0; attempt < 3; attempt++) {
        Ep1Drain();
        if (Ep1Send(cmd, payload, len) != 0) continue;
        UInt32 got = 0;
        if (Ep1Recv(reply, cap, &got) != 0) continue;
        if (got >= 1 && reply[0] == cmd) {
            if (outLen) *outLen = got;
            return 0;
        }
    }
    return -1;
}

/**
 * Maps a sample rate to its AUDIO_PARAMS rate code.
 *
 * Rates above A8DJ_MAX_RATE are refused first, so 192000 currently maps to -1
 * although it has a code.
 *
 * @param rate Sample rate in Hz.
 * @return Code 0..4, -1 if unsupported.
 */
static int RateCode(int rate)
{
    // The packet builder has a fixed-size stack array; refuse anything it
    // cannot hold rather than overflow it.
    if (rate > A8DJ_MAX_RATE) return -1;
    switch (rate) {
    case 44100:  return 0;
    case 48000:  return 1;
    case 96000:  return 2;
    case 192000: return 3;
    case 88200:  return 4;
    default:     return -1;
    }
}

#pragma mark - Sample conversion

/**
 * Decodes received wire frames into the capture ring.
 *
 * Each frame goes to its absolute position, tagged with the current clockSeed.
 * Streaming thread.
 *
 * @param src        Packet data, WIRE_FRAME_BYTES per frame.
 * @param nFrames    Frames in src.
 * @param startFrame Absolute position of the first frame.
 * @return Peak absolute sample value.
 */
static float DecodeFrames(const uint8_t *src, int nFrames, uint64_t startFrame)
{
    float peak = 0;
    uint64_t generation = g.clockSeed;
    for (int f = 0; f < nFrames; f++) {
        const uint8_t *fr  = src + (size_t)f * WIRE_FRAME_BYTES;
        Float32 dst[A8DJ_CHANNELS];
        uint64_t frame = startFrame + (uint64_t)f;
        size_t slot = (size_t)(frame & RING_MASK);

        for (int blk = 0; blk < WIRE_BLOCKS; blk++) {
            const uint8_t *b = fr + blk * 16;
            for (int s = 0; s < WIRE_STREAMS; s++) {
                int32_t v = (b[4 + s] << 16) | (b[8 + s] << 8) | b[12 + s];
                if (v & 0x800000) v -= 0x1000000;
                float sample = A8DJ_S24ToFloat(v);
                dst[WireChannel(s, blk)] = sample;
                if (fabsf(sample) > peak) peak = fabsf(sample);
            }
        }
        A8DJ_RingWrite(g.capture + slot * A8DJ_CHANNELS, &g.captureSlots[slot],
                       frame, generation, dst, A8DJ_CHANNELS);
    }
    return peak;
}

// The Windows driver never starts a packet on a block boundary: check bytes
// land at packet offsets 8 and 24, and packet lengths are all multiples of 16
// so that phase holds for the whole stream. Generating from one continuous
// byte position reproduces that exactly.
#define OUT_START_PHASE 24

/**
 * Encodes one OUT packet of the continuous wire byte stream.
 *
 * src holds the sample frames this packet spans, in order; entry j is the frame
 * the block pair at wire index j carries.
 *
 * @param dst     Output bytes.
 * @param nBytes  Packet length in bytes.
 * @param bytePos Position of dst[0] in the continuous block stream.
 * @param src     Source frames; at most OUT_MAX_UFRAME_FRAMES + 1 are used.
 */
static void EncodeStream(uint8_t *dst, int nBytes, uint64_t bytePos,
                         const Float32 (*src)[A8DJ_CHANNELS])
{
    if (nBytes <= 0) return;
    uint64_t blk0 = (bytePos / 16) / 2;
    uint64_t blkN = ((bytePos + (uint64_t)nBytes - 1) / 16) / 2;

    // Convert each sample once; the byte loop below needs it three times.
    int32_t v[OUT_MAX_UFRAME_FRAMES + 1][A8DJ_CHANNELS];
    int nFrames = (int)(blkN - blk0) + 1;
    if (nFrames > OUT_MAX_UFRAME_FRAMES + 1) nFrames = OUT_MAX_UFRAME_FRAMES + 1;
    for (int j = 0; j < nFrames; j++)
        for (int c = 0; c < A8DJ_CHANNELS; c++)
            v[j][c] = A8DJ_FloatToS24(src[j][c]);

    for (int i = 0; i < nBytes; i++) {
        uint64_t gp  = bytePos + (uint64_t)i;
        uint64_t blk = gp / 16;
        int      off = (int)(gp % 16);
        int      par = (int)(~blk & 1);

        if (off < 4) { dst[i] = (uint8_t)((off << 1) | par); continue; }

        int plane = (off - 4) / 4;
        int strm  = (off - 4) % 4;
        int ch    = strm * 2 + par;
        int j     = (int)(blk / 2 - blk0);
        if (j >= nFrames) { dst[i] = 0; continue; }

        dst[i] = (uint8_t)(v[j][ch] >> (16 - 8 * plane));
    }
}

/**
 * Sample frames carried by microframe n at the session rate.
 *
 * g.rate / 8000 frames per microframe with the remainder spread evenly; the
 * pattern repeats every 8000 microframes (1 s).
 *
 * @param n Microframe counter.
 * @return Frames in that microframe.
 */
static int SamplesInUframe(uint64_t n)
{
    n %= 8000; // pattern repeats; multiplication cannot overflow on long runs
    uint64_t end = ((n + 1) * (uint64_t)g.rate) / 8000;
    uint64_t beg = (n * (uint64_t)g.rate) / 8000;
    return (int)(end - beg);
}

#pragma mark - MIDI over EP1

// EP 0x81 has to have a read outstanding at all times. The device pushes MIDI
// IN bytes whether or not anything has opened a MIDI port, and when there is
// no traffic the read simply never completes -- that is the normal state, not
// an error.
static void MidiRxComplete(void *refcon, IOReturn result, void *arg0);
static void LinkOnReadIo(const uint8_t *payload, size_t len);
static void DebounceFix(void);

/**
 * Producer side of the device-to-host MIDI ring.
 *
 * Called from the EP1 completion, i.e. the time-constraint streaming thread.
 * Nothing here may block or touch the filesystem.
 *
 * While no stream runs, the EP1 completion runs on the link thread instead.
 * Bytes that do not fit are dropped and counted in midiLost.
 *
 * @param bytes MIDI bytes.
 * @param count Number of bytes.
 */
static void MidiRingPut(const uint8_t *bytes, int count)
{
    if (!bytes || count <= 0) return;
    unsigned head = atomic_load_explicit(&g.midiHead, memory_order_relaxed);
    unsigned tail = atomic_load_explicit(&g.midiTail, memory_order_acquire);
    unsigned free = (unsigned)sizeof(g.midiRing) - 1 - ((head - tail) & (unsigned)(sizeof(g.midiRing) - 1));
    if ((unsigned)count > free) { g.midiLost += (unsigned)count - free; count = (int)free; }
    for (int i = 0; i < count; i++)
        g.midiRing[(head + (unsigned)i) & (sizeof(g.midiRing) - 1)] = bytes[i];
    atomic_store_explicit(&g.midiHead, head + (unsigned)count, memory_order_release);
}

/**
 * Consumer side of the MIDI ring: copies up to cap received bytes.
 *
 * Single consumer, the MIDI thread.
 *
 * @param buf Output buffer.
 * @param cap Size of buf.
 * @return Bytes copied, 0 if none.
 */
int A8DJ_UsbMidiReceive(uint8_t *buf, int cap)
{
    if (!buf || cap <= 0) return 0;
    unsigned head = atomic_load_explicit(&g.midiHead, memory_order_acquire);
    unsigned tail = atomic_load_explicit(&g.midiTail, memory_order_relaxed);
    unsigned avail = (head - tail) & (unsigned)(sizeof(g.midiRing) - 1);
    if ((unsigned)cap < avail) avail = (unsigned)cap;
    for (unsigned i = 0; i < avail; i++)
        buf[i] = g.midiRing[(tail + i) & (sizeof(g.midiRing) - 1)];
    atomic_store_explicit(&g.midiTail, tail + avail, memory_order_release);
    return (int)avail;
}

/**
 * Reports whether a streaming session runs; the MIDI thread then polls the
 * ring every 2 ms instead of every 200 ms.
 *
 * g.running only: midiPosted drops for a moment inside every EP1 completion,
 * exactly when bytes have just landed in the ring, and sampling it there
 * would put the MIDI thread on its long idle timeout.
 *
 * @return Nonzero while streaming.
 */
int A8DJ_UsbMidiActive(void)
{
    return g.running;
}

/**
 * Posts the asynchronous EP1 IN read unless one is outstanding.
 *
 * Only while streaming or while the link is up. Called on the streaming thread
 * or the link thread.
 */
static void MidiRxPost(void)
{
    if (g.midiPosted || !(g.running || g.linkUp) || !g.intf || !g.pipeBulkIn) return;
    IOReturn r = (*g.intf)->ReadPipeAsync(g.intf, g.pipeBulkIn, g.midiRx,
                                          sizeof(g.midiRx), MidiRxComplete, NULL);
    g.midiPosted = (r == kIOReturnSuccess);
}

/**
 * Completion of the EP1 IN read: MIDI input, MIDI_WRITE ACKs, READ_IO replies.
 *
 * Runs on the streaming thread or, while idle, on the link thread. Reposts the
 * read, and stops the run loop once nothing runs and no transfer or read is
 * outstanding.
 *
 * @param refcon Unused.
 * @param result IOReturn of the read.
 * @param arg0   Number of bytes received.
 */
static void MidiRxComplete(void *refcon, IOReturn result, void *arg0)
{
    (void)refcon;
    size_t n = (size_t)(uintptr_t)arg0;
    g.midiPosted = 0;
    g.ep1LastResult = (int)result;
    if (result == kIOReturnSuccess && n >= 1 && n <= sizeof(g.midiRx)) g.ep1LastCmd = g.midiRx[0];

    int live = g.running || g.linkUp;
    if (live && result == kIOReturnSuccess && n >= 3 && n <= sizeof(g.midiRx)) {
        uint8_t cmd = g.midiRx[0], len = g.midiRx[2];
        g.midiPkts++;
        if (cmd == EP1_CMD_MIDI_READ) {
            if ((size_t)(3 + len) > n) len = (uint8_t)(n - 3);
            g.midiIn += len;
            MidiRingPut(g.midiRx + 3, len);
            // Off the streaming thread, nothing polls fast: wake the MIDI thread.
            if (!g.running) A8DJ_MidiWake();
        } else if (cmd == EP1_CMD_MIDI_WRITE) {
            g.midiAcks++;   // the ACK for a MIDI_WRITE; carries no data
        } else if (cmd == EP1_CMD_READ_IO) {
            LinkOnReadIo(g.midiRx + 1, n - 1);
        }
    }
    // A failing read on the link would spin; the presence poll reposts it.
    if (g.running || result == kIOReturnSuccess) MidiRxPost();
    if (!g.running && g.linkUp) DebounceFix();   // idle link thread: fix the switch at once
    if (!g.running && !g.linkUp && g.inflight == 0 && !g.midiPosted)
        CFRunLoopStop(CFRunLoopGetCurrent());
}

/**
 * Sends MIDI bytes to the device with one synchronous MIDI_WRITE.
 *
 * Holds ep1Mutex during the write, so Stop cannot retire the interface under it.
 *
 * @param bytes Raw MIDI bytes.
 * @param count Number of bytes, 1..250.
 * @return 0 on success, -1 on invalid arguments or without stream/link, -2 if
 *         the EP1 reader is momentarily not posted or the write failed (retry).
 */
int A8DJ_UsbMidiSend(const uint8_t *bytes, int count)
{
    if (!bytes || count < 1 || count > 250 || !g.inited) return -1;
    // Test readiness under the same mutex Stop uses to retire the interface.
    // A pre-lock check allowed a blocked sender to dereference a freed g.intf.
    pthread_mutex_lock(&g.ep1Mutex);
    if (!(g.running || g.linkUp) || !g.intf || !g.pipeBulkOut) {
        pthread_mutex_unlock(&g.ep1Mutex);
        return -1;
    }
    // The EP1 IN read is reposted from inside its own completion, so it is
    // briefly absent after every packet the device sends -- a busy MIDI IN
    // stream (or a loopback echo) hits that window. Not fatal: the caller
    // retries.
    if (!g.midiPosted) {
        pthread_mutex_unlock(&g.ep1Mutex);
        g.midiSendFails++;
        g.midiSendLastErr = -2;
        return -2;
    }

    uint8_t buf[256];
    buf[0] = EP1_CMD_MIDI_WRITE;
    buf[1] = 0;
    buf[2] = (uint8_t)count;
    memcpy(buf + 3, bytes, (size_t)count);

    IOReturn r = (*g.intf)->WritePipeTO(g.intf, g.pipeBulkOut, buf,
                                        (UInt32)(3 + count), 200, 500);
    pthread_mutex_unlock(&g.ep1Mutex);
    if (r == kIOReturnSuccess) { g.midiOut += (unsigned)count; return 0; }
    g.midiSendFails++;
    g.midiSendLastErr = (int)r;
    return -2;
}

#pragma mark - Isochronous transfer chain

static void XferComplete(void *refcon, IOReturn result, void *arg0);
static void SignalStart(int result);

/**
 * Puts the calling thread under a time-constraint policy.
 *
 * Isochronous callbacks have to be serviced within the queue's slack, or the
 * frame number the next transfer asked for has already gone by
 * (kIOReturnIsoTooOld). Measured with a plain thread: the run loop stalls
 * 8-15 ms several times a minute, more than any sane queue depth covers, and
 * both directions fail on the same bus frame. A time-constraint policy -- the
 * same kind CoreAudio gives its own IO threads -- removes them.
 *
 * Computation is 25 % and the constraint 60 % of the period.
 *
 * @param periodMs Period in ms (one transfer).
 */
static void SetRealtimeThread(double periodMs)
{
    mach_timebase_info_data_t tb;
    mach_timebase_info(&tb);
    double ticksPerMs = 1.0e6 * (double)tb.denom / (double)tb.numer;

    thread_time_constraint_policy_data_t p;
    p.period      = (uint32_t)(periodMs * ticksPerMs);
    p.computation = (uint32_t)(periodMs * 0.25 * ticksPerMs);
    p.constraint  = (uint32_t)(periodMs * 0.60 * ticksPerMs);
    p.preemptible = 0;
    thread_policy_set(pthread_mach_thread_np(pthread_self()),
                      THREAD_TIME_CONSTRAINT_POLICY, (thread_policy_t)&p,
                      THREAD_TIME_CONSTRAINT_POLICY_COUNT);
}

// How far ahead of the current bus frame a resynchronised transfer is placed.
// This is the size of the gap the device sees when a callback runs late, so
// keep it small. Measured in the event log: most failed submissions asked for
// a frame that was still one frame *ahead* of the bus (the controller wants
// isochronous work queued a little in advance), and a fixed now+4 turned each
// of them into a 3 ms hole. Try the nearest frame first and back off; the
// last attempt is the old fixed distance, so the worst case is unchanged.
#define RESYNC_MIN_FRAMES 2
#define RESYNC_FRAMES     4
// A planned frame this far past now+RESYNC_FRAMES is a broken timeline, not
// a queue that is merely full.
#define RESYNC_FAR_FRAMES 32

/**
 * Current USB bus frame number (1 ms frames).
 *
 * @return Frame number, 0 if it cannot be read.
 */
static UInt64 BusFrameNow(void)
{
    UInt64 f = 0;
    AbsoluteTime at;
    if (!g.intf || !(*g.intf)->GetBusFrameNumber) return 0;
    if ((*g.intf)->GetBusFrameNumber(g.intf, &f, &at) != KERN_SUCCESS) return 0;
    return f;
}

/**
 * mach_absolute_time ticks per second.
 *
 * Called several times per completion on the streaming thread; the timebase
 * never changes, so compute it once. A racing first call stores the same value.
 *
 * @return Ticks per second.
 */
static double TicksPerSecond(void)
{
    static _Atomic double cached;
    double v = atomic_load_explicit(&cached, memory_order_relaxed);
    if (v > 0) return v;
    mach_timebase_info_data_t tb;
    mach_timebase_info(&tb);
    v = 1.0e9 * (double)tb.denom / (double)tb.numer;
    atomic_store_explicit(&cached, v, memory_order_relaxed);
    return v;
}

/**
 * Host time at which bus frame `frame` began. The bus frame counter runs off
 * the host controller's clock, so this does not move when our callback is
 * late -- unlike mach_absolute_time() taken inside the callback, which carried
 * every bit of scheduling jitter straight into the published clock.
 *
 * Also records how late this completion ran (ms) in cbLateWinMs/cbLateMaxMs.
 * Falls back to mach_absolute_time() when the bus frame cannot be read, lies
 * in the future or is 1000 frames or more back.
 *
 * @param frame Bus frame number.
 * @return Host time in mach ticks.
 */
static double BusFrameHostTime(UInt64 frame)
{
    UInt64 f = 0;
    AbsoluteTime at;
    if (g.intf && (*g.intf)->GetBusFrameNumber &&
        (*g.intf)->GetBusFrameNumber(g.intf, &f, &at) == KERN_SUCCESS &&
        f >= frame && f - frame < 1000) {
        // How long after its last bus frame this completion ran. It is the
        // slack the queue has to absorb; a resync means it ran out.
        int late = (int)(f - frame);
        AtomicMaxInt(&g.cbLateWinMs, late);
        AtomicMaxInt(&g.cbLateMaxMs, late);
        uint64_t t = ((uint64_t)at.hi << 32) | at.lo;
        return (double)t - (double)(f - frame) * (TicksPerSecond() / 1000.0);
    }
    return (double)mach_absolute_time();
}

/**
 * Delay-locked loop (Adriaensen, "Using a DLL to filter time") over the pairs
 * (frames received, time they were complete). Arrival times jitter by up to a
 * microframe from the device's uneven packet sizes, and by more when the
 * bus-frame read itself is late; the loop keeps the line through them, which
 * is what CoreAudio extrapolates from between zero timestamps.
 *
 * Restarts on errors above 20 ms, clips single errors to 1 ms, uses a 4 Hz
 * bandwidth for the first second and 1 Hz after it, and keeps the period within
 * 0.1 % of nominal. Streaming thread only.
 *
 * @param pos Frames received so far.
 * @param t   Host time (mach ticks) at which they were complete.
 * @return Filtered host time (mach ticks) for pos.
 */
static uint64_t ClockObserve(uint64_t pos, double t)
{
    if (!g.dllPrimed) {
        g.dllNominal = g.rate > 0 ? TicksPerSecond() / (double)g.rate : 0;
        g.dllTicksPerFrame = g.dllNominal;
        g.dllPos = pos;
        g.dllTime = t;
        g.dllPrimed = 1;
        return (uint64_t)llround(t);
    }
    if (pos <= g.dllPos || g.dllNominal <= 0) return (uint64_t)llround(g.dllTime);

    double frames = (double)(pos - g.dllPos);
    double pred = g.dllTime + frames * g.dllTicksPerFrame;
    double e = t - pred;
    double ticksPerUs = g.dllNominal * (double)g.rate / 1.0e6;
    double errUs = fabs(e) / ticksPerUs;

    // A jump this large is not jitter: the stream stalled or was rescheduled.
    // Start over from the new observation rather than slew for seconds.
    if (errUs > 20000.0) {
        g.clockResets++;
        PushEvent(EV_CLOCK_RESET, (int)(e / ticksPerUs / 1000.0), 0, 0);
        g.dllPos = pos;
        g.dllTime = t;
        return (uint64_t)llround(t);
    }
    if (pos > (uint64_t)g.rate) {
        if (errUs > (double)g.clockErrMaxUs) g.clockErrMaxUs = (long)errUs;
        AtomicMaxLong(&g.clockErrWinUs, (long)errUs);
        // Signed: positive means the frames completed later than the line.
        uint64_t now = mach_absolute_time();
        // The bus frame read is quantized to 1 ms (measured: the microframe
        // call returns frame * 8 on this controller), so up to ~1 ms of
        // scatter is normal. Only report what goes beyond it.
        if (errUs > 1500.0 && now - g.lastSpikeHost > (uint64_t)(TicksPerSecond() / 10)) {
            g.lastSpikeHost = now;
            PushEvent(EV_CLOCK_SPIKE, (int)(e / ticksPerUs), (int)(pos % 1000000000), now);
        }
    }

    // One late reading must not drag the line: clip what the loop sees.
    double clip = 1000.0 * ticksPerUs;
    if (e >  clip) e =  clip;
    if (e < -clip) e = -clip;

    // Wide for the first second to lock quickly, then narrow.
    double bandwidth = pos < (uint64_t)g.rate ? 4.0 : 1.0;
    double w = 2.0 * M_PI * bandwidth * frames / (double)g.rate;
    g.dllTime = pred + M_SQRT2 * w * e;
    g.dllTicksPerFrame += w * w * e / frames;
    double lo = g.dllNominal * 0.999, hi = g.dllNominal * 1.001;
    if (g.dllTicksPerFrame < lo) g.dllTicksPerFrame = lo;
    if (g.dllTicksPerFrame > hi) g.dllTicksPerFrame = hi;
    g.dllPos = pos;
    return (uint64_t)llround(g.dllTime);
}

/**
 * Converts lost microframes to frames, carrying the fraction across calls.
 *
 * The device kept converting through microframes we never read, so the
 * timeline advances by the time they covered and the ring keeps silence there.
 * Otherwise the clock falls permanently behind real time, and the drift loop
 * "corrects" that by starving the device's output FIFO.
 *
 * @param uframes Microframes lost.
 * @return Whole frames to advance the timeline by (also counted in inLostFrames).
 */
static uint64_t LostInFrames(unsigned uframes)
{
    g.inLossCarry += (double)uframes * (double)g.rate / 8000.0;
    uint64_t n = (uint64_t)g.inLossCarry;
    g.inLossCarry -= (double)n;
    g.inLostFrames += (unsigned)n;
    return n;
}

/**
 * Microframes between where a direction was scheduled to continue and where
 * it actually restarts. Capped so a garbage frame number cannot run away.
 *
 * @param planned Bus frame (ms) the direction was planned to continue at.
 * @param restart Bus frame (ms) it restarts at.
 * @return Gap in microframes; 0 if restart <= planned, 80000 beyond 10000 ms.
 */
static unsigned GapUframes(UInt64 planned, UInt64 restart)
{
    if (restart <= planned) return 0;
    UInt64 ms = restart - planned;
    return ms > 10000 ? 80000u : (unsigned)(ms * 8);
}

/**
 * The OUT side of the same thing: skip the frames that would have played in
 * the gap, so what follows stays aligned with the device and the IN clock.
 *
 * @param uframes Microframes to skip.
 */
static void SkipOutUframes(unsigned uframes)
{
    while (uframes--) g.outFrames += (uint64_t)SamplesInUframe(g.uframeCursor++);
}

/**
 * Submits one buffer at exactly the given bus frame, without retry.
 *
 * QueueWithResync handles a frame that has gone by.
 *
 * @param isInput 1 for the IN chain, 0 for OUT.
 * @param idx     Buffer index.
 * @param frame   Bus frame (ms) of the first microframe.
 * @return IOReturn of the submission.
 */
static IOReturn IsochQueue(int isInput, int idx, UInt64 frame)
{
    if (isInput)
        return (*g.intf)->ReadIsochPipeAsync(g.intf, g.pipeIsoIn, g.inBuf[idx], frame,
                                             XFER_UFRAMES, g.inList[idx],
                                             XferComplete, &g.inRef[idx]);
    return (*g.intf)->WriteIsochPipeAsync(g.intf, g.pipeIsoOut, g.outBuf[idx], frame,
                                          XFER_UFRAMES, g.outList[idx],
                                          XferComplete, &g.outRef[idx]);
}

/**
 * Queues buffer idx at the direction's planned frame, or at the nearest bus
 * frame that still accepts it. Returns 1 once queued; *next then holds the
 * frame used, and the skipped microframes are added to the pending gap.
 *
 * Events: a = how far the bus had already passed the planned frame (ms,
 * negative when it had not reached it yet), b = the gap the device sees in
 * microframes, c = the IOReturn of the first, failed attempt.
 *
 * Background: this schedules one transfer, resynchronising to the current bus
 * frame if the one it asked for has already gone by (kIOReturnIsoTooOld).
 * Without the retry a single late callback retired that buffer permanently;
 * once all of them had gone the stream was silently dead -- output went quiet
 * and the capture ring stopped being refilled, so input read the same stale
 * contents round and round. The old 32 ms queue hid this; a 6 ms one does not.
 *
 * Streaming thread.
 *
 * @param isInput 1 for the IN chain, 0 for OUT.
 * @param idx     Buffer index.
 * @return 1 if queued, 0 if every attempt failed (counted in submitFails,
 *         logged as EV_SUBMIT_FAIL).
 */
static int QueueWithResync(int isInput, int idx)
{
    UInt64 *next = isInput ? &g.nextIn : &g.nextOut;
    IOReturn first = IsochQueue(isInput, idx, *next);
    if (first == kIOReturnSuccess) return 1;

    UInt64 now = BusFrameNow();
    UInt64 planned = *next;
    IOReturn last = first;
    int tried = 0;
    for (UInt64 lead = RESYNC_MIN_FRAMES; now && lead <= RESYNC_FRAMES + 1; lead++) {
        UInt64 restart = now + lead;
        if (lead > RESYNC_FRAMES) {
            // Every candidate lay before the planned frame. Slightly ahead,
            // that is the transfer queued before this one still owning those
            // frames: retire and let the next completion retry. Far ahead,
            // the bus counter and our timeline have parted (seen: -1738 ms
            // after a stall), and waiting would leave this direction dead
            // while the other keeps inflight above zero; restart from the
            // bus as the old code always did.
            if (tried || planned <= now + RESYNC_FRAMES + RESYNC_FAR_FRAMES) break;
            restart = now + RESYNC_FRAMES;
        } else if (restart < planned) {
            // Never move a transfer earlier than planned: those frames belong
            // to the transfer queued before it.
            continue;
        }
        tried = 1;
        last = IsochQueue(isInput, idx, restart);
        if (last != kIOReturnSuccess) continue;
        unsigned gap = GapUframes(planned, restart);
        if (isInput) { g.pendingInGapUframes += gap; g.resyncsIn++; }
        else         { g.pendingOutGapUframes += gap; g.resyncsOut++; }
        g.resyncs++;
        PushEventCode(isInput ? EV_RESYNC_IN : EV_RESYNC_OUT,
                      (int)((int64_t)now - (int64_t)planned), (int)gap, (int)first, 0);
        *next = restart;
        return 1;
    }
    g.submitFails++;
    PushEventCode(EV_SUBMIT_FAIL, isInput, now ? (int)((int64_t)now - (int64_t)planned) : INT_MIN,
                  (int)last, 0);
    return 0;
}

/**
 * Re-queues IN buffer idx at the next planned frame.
 *
 * Resets the frame list to full ISO_MAXPKT requests, attaches the pending gap to
 * this transfer and advances nextIn by one transfer. Streaming thread.
 *
 * @param idx Buffer index.
 * @return 1 if queued, 0 if not running, already pending or queueing failed.
 */
static int SubmitIn(int idx)
{
    if (!g.running || g.inRef[idx].pending) return 0;
    for (int f = 0; f < XFER_UFRAMES; f++) {
        g.inList[idx][f].frReqCount = ISO_MAXPKT;
        g.inList[idx][f].frActCount = 0;
        g.inList[idx][f].frStatus   = 0;
    }
    if (!QueueWithResync(1, idx)) return 0;
    // Completions arrive in bus order, so the gap is accounted just before
    // the first frames that came after it.
    g.inRef[idx].busFrame = g.nextIn;
    g.inRef[idx].gapUframes = g.pendingInGapUframes;
    g.pendingInGapUframes = 0;
    g.nextIn += XFER_FRAMES;
    g.inRef[idx].pending = 1;
    g.inflight++;
    return 1;
}

// How far the smoothed drift may wander before a microframe is lengthened or
// shortened by one sample frame. Small enough that the device's own FIFO never
// accumulates a whole microframe, large enough not to chase the sawtooth that
// comes from IN arriving a transfer at a time.
#define DRIFT_SLACK 2.0

/**
 * Drift loop: decides whether this OUT transfer gets one frame more or less.
 *
 * Returns -1, 0 or +1: how many sample frames to add to this transfer.
 *
 * The microframe pattern in SamplesInUframe() is a function of the microframe
 * counter, so the output rate is locked to the host's USB SOF clock. The device
 * converts on its own crystal. Measured on this hardware the two differ by
 * about 46 ppm: out-read minus device grew from 192 to 247 frames over 25 s.
 * The device has to take every frame we send -- isochronous has no flow control
 * -- so its output FIFO fills until it sheds a whole microframe, 6 frames at
 * 48 kHz, roughly every 2.6 s. That is the periodic pop, and no amount of bus
 * power changes it.
 *
 * The IN stream is the device's own clock made visible, so steer by it: hold
 * (outFrames - deviceFrames) at the lead we publish. Only the packet boundaries
 * move; every sample CoreAudio wrote is still sent, in order, so the correction
 * itself is inaudible.
 *
 * @return -1, 0 or +1.
 */
static int DriftAdjust(void)
{
    // Wait for the input stream to be a meaningful rate reference.
    if (g.deviceFrames < (uint64_t)(g.rate / 4)) return 0;

    long err = (long)FrameDistance(g.outFrames, g.deviceFrames + g.leadFrames);
    if (!g.driftPrimed) { g.driftAvg = (double)err; g.driftPrimed = 1; }
    g.driftAvg += ((double)err - g.driftAvg) * 0.002;   // per OUT transfer: ~0.5 s at 1 ms transfers, ~1 s at 2 ms
    g.lastDriftErr = (long)g.driftAvg;

    int adjust = 0;
    if (g.driftAvg >  DRIFT_SLACK) adjust = -1;
    else if (g.driftAvg < -DRIFT_SLACK) adjust = +1;
    if (adjust) {
        // Account for the correction now, or the slow average would keep
        // asking for it long after it has been applied.
        g.driftAvg += adjust;
        g.driftFix++;
    }
    return adjust;
}

/**
 * Classifies one OUT microframe's margin as normal, starve or idle output.
 *
 * Output starvation and "nobody is writing output" look the same from here:
 * the ring is behind. IO keeps running for input-only clients, and then every
 * microframe used to count as a starve (33,000 in an hour, margins of minus
 * four seconds). So a run of short microframes is held back: if CoreAudio
 * writes again it was a real starve and is counted; if it falls further behind
 * than a writer ever would, the output is idle and the run is discarded.
 *
 * Streaming thread.
 *
 * @param margin Frames by which CoreAudio's last write end lies beyond the frames
 *               about to be sent; negative when it is behind.
 * @param ready  Nonzero if those frames have been written.
 */
static void CountOutputMargin(long margin, int ready)
{
    if (ready) {
        if (g.outIdle) {
            g.outIdle = 0;
            uint64_t idleFrames = g.outFrames - g.outIdleStart;
            PushEvent(EV_OUT_RESUME, (int)(idleFrames * 1000 / (uint64_t)g.rate), 0, 0);
        }
        if (g.starveRun) {
            g.outStarve += g.starveRun;
            if (g.starveRunMin < g.outMarginMin) g.outMarginMin = g.starveRunMin;
            AtomicMinLong(&g.outMarginWin, g.starveRunMin);
            g.starveRun = 0;
        }
        if (margin < g.outMarginMin) g.outMarginMin = margin;
        AtomicMinLong(&g.outMarginWin, margin);
        return;
    }
    if (g.outIdle) return;
    // A live writer stays ahead of us by its safety offset plus a buffer.
    // Two of its buffers plus 10 ms behind means it has stopped writing.
    long idleAfter = 2L * (long)g.lastWriteFrames + g.rate / 100;
    if (-margin > idleAfter) {
        g.outIdle = 1;
        g.outIdleEvents++;
        g.outIdleStart = g.lastWriteEnd;
        PushEvent(EV_OUT_IDLE, (int)g.starveRun, 0, 0);
        g.starveRun = 0;
        return;
    }
    if (!g.starveRun || margin < g.starveRunMin) g.starveRunMin = margin;
    g.starveRun++;
}

/**
 * Builds and queues OUT buffer idx.
 *
 * Applies pending gap skips and the drift correction, reads XFER_UFRAMES
 * microframes from the playback ring (silence where CoreAudio has not written
 * yet), encodes them and queues the transfer. Streaming thread.
 *
 * @param idx Buffer index.
 * @return 1 if queued, 0 if not running, already pending or queueing failed.
 */
static int SubmitOut(int idx)
{
    if (!g.running || g.outRef[idx].pending) return 0;
    uint8_t *buf = g.outBuf[idx];
    if (g.pendingOutGapUframes) {
        SkipOutUframes(g.pendingOutGapUframes);
        g.pendingOutGapUframes = 0;
    }
    int adjust = DriftAdjust();
    // WriteIsochPipeAsync reads one *contiguous* buffer: frame f starts at the
    // sum of the preceding frReqCounts, not at a fixed stride. Laying the
    // packets out at f * ISO_MAXPKT while declaring a shorter frReqCount fed
    // the device len/ISO_MAXPKT real bytes and gaps for the rest, which is
    // where the 192/512 = 0.375 pitch ratio came from.
    size_t off = 0;
    float peak = 0;

    for (int f = 0; f < XFER_UFRAMES; f++) {
        int n = SamplesInUframe(g.uframeCursor++);
        // AUDIO_PARAMS told the device the largest packet it may expect, so a
        // lengthened microframe has to stay inside that. At 44.1 kHz only the
        // short microframes have room, hence "the first one that fits" rather
        // than always the first.
        int maxN = g.rate / 8000 + 1;
        if (adjust && n + adjust >= 1 && n + adjust <= maxN) {
            n += adjust;
            adjust = 0;                  // one frame per transfer is plenty
        }
        int bytes = n * WIRE_FRAME_BYTES;

        // Are the frames we are about to send ones CoreAudio has actually
        // written? Reading past lastWriteEnd means putting whatever the ring
        // still holds -- audio from a lap ago -- on the wire, which is a loud
        // click. Send silence instead; that is what an underrun should sound
        // like. It happens for the first few milliseconds of every session,
        // before CoreAudio's first IOProc has run.
        long margin = (long)FrameDistance(g.lastWriteEnd, g.outFrames + (uint64_t)n + 1);
        int  ready  = (g.lastWriteEnd != 0) && margin >= 0;
        if (g.lastWriteEnd) {
            // The first second is always short: we start sending before
            // CoreAudio's first IOProc has run. Counting it would bury the
            // number that matters, which is the worst case once running.
            if (g.deviceFrames > (uint64_t)g.rate) CountOutputMargin(margin, ready);
            else if (!ready) g.startStarve++;
        }

        // The packet starts 8 bytes into a block, so it straddles one more
        // block pair than it fully contains: n + 1 source frames for n steps.
        Float32 src[OUT_MAX_UFRAME_FRAMES + 1][A8DJ_CHANNELS];
        if (ready) {
            uint64_t generation = g.clockSeed;
            for (int j = 0; j <= n; j++) {
                uint64_t frame = g.outFrames + (uint64_t)j;
                size_t slot = (size_t)(frame & RING_MASK);
                A8DJ_RingRead(g.playback + slot * A8DJ_CHANNELS, &g.playbackSlots[slot],
                             frame, generation, src[j], A8DJ_CHANNELS);
            }
        } else {
            memset(src, 0, sizeof(src));
        }

        for (int j = 0; j <= n; j++)
            for (int c = 0; c < A8DJ_CHANNELS; c++)
                if (isfinite(src[j][c]) && fabsf(src[j][c]) > peak) peak = fabsf(src[j][c]);
        EncodeStream(buf + off, bytes, g.outBytePos, src);

        off            += (size_t)bytes;
        g.outBytePos   += (uint64_t)bytes;
        g.outFrames    += (uint64_t)n;
        g.outList[idx][f].frReqCount = (UInt16)bytes;
        g.outList[idx][f].frActCount = 0;
        g.outList[idx][f].frStatus   = 0;
    }
    g.lastOutPeak = peak;
    // This buffer is already built; if it has to go out later than planned,
    // the frames it pushed back are made up by skipping ahead in the ones
    // after it (pendingOutGapUframes).
    if (!QueueWithResync(0, idx)) return 0;
    g.outRef[idx].busFrame = g.nextOut;
    g.nextOut += XFER_FRAMES;
    g.outRef[idx].pending = 1;
    g.inflight++;
    return 1;
}

/**
 * Last resort: every buffer failed to go back out, so nothing will ever call
 * back again. Put the whole chain back on the bus from the current frame.
 *
 * Restarts both chains RESYNC_FRAMES ahead of the bus and records the skipped
 * time as pending gaps. Streaming thread.
 */
static void RearmAll(void)
{
    if (!g.running) return;
    UInt64 now = BusFrameNow();
    if (!now) return;
    UInt64 restart = now + RESYNC_FRAMES;
    g.pendingInGapUframes  += GapUframes(g.nextIn, restart);
    g.pendingOutGapUframes += GapUframes(g.nextOut, restart);
    PushEvent(EV_REARM, (int)((int64_t)now - (int64_t)g.nextIn),
              (int)((int64_t)now - (int64_t)g.nextOut), 0);
    g.nextIn = g.nextOut = restart;
    g.rearms++;
    for (int i = 0; i < NBUF_IN; i++) SubmitIn(i);
    for (int i = 0; i < NBUF; i++) SubmitOut(i);
    MidiRxPost();
}

/**
 * Completion of an isochronous transfer, either direction.
 *
 * IN: decodes the packets into the capture ring, advances the device clock
 * (including time lost in gaps and failed packets) and publishes the filtered
 * clock; the first frames release a waiting A8DJ_UsbStart.
 * Both: counts errors, resubmits the buffer and any retired buffers of the same
 * direction, and re-arms everything when nothing is in flight. After Stop it
 * stops the run loop once all transfers and the EP1 read have drained.
 * Streaming thread.
 *
 * @param refcon XferRef of the buffer.
 * @param result IOReturn of the transfer.
 * @param arg0   Unused.
 */
static void XferComplete(void *refcon, IOReturn result, void *arg0)
{
    (void)arg0;
    XferRef *ref = refcon;
    if (!ref || !ref->pending) return;
    ref->pending = 0;
    g.inflight--;

    if (result != kIOReturnSuccess) {
        if (ref->isInput) g.xferErrIn++; else g.xferErrOut++;
    }

    // Per microframe status. The device reports a short or failed packet here
    // and nowhere else, so this is the only place a bus-level dropout -- the
    // signature of a power problem -- becomes visible.
    if (!ref->isInput) {
        for (int f = 0; f < XFER_UFRAMES; f++)
            if (g.outList[ref->idx][f].frStatus != kIOReturnSuccess) g.frErrOut++;
    }

    if (g.running && ref->isInput && result != kIOReturnAborted) {
        // The device's own delivery is the clock: every frame that arrives
        // advances the timeline the plug-in publishes to CoreAudio. Time the
        // bus spent on packets we lost advances it too (LostInFrames).
        uint64_t pos = g.deviceFrames;
        if (ref->gapUframes) pos += LostInFrames(ref->gapUframes);
        ref->gapUframes = 0;
        float ipk = 0;
        // A failed transfer leaves no trustworthy per-packet status; the
        // device converted a whole transfer's worth regardless.
        int whole = result != kIOReturnSuccess && result != kIOReturnUnderrun;
        if (whole) pos += LostInFrames((unsigned)XFER_UFRAMES);
        for (int f = 0; !whole && f < XFER_UFRAMES; f++) {
            UInt16 got = g.inList[ref->idx][f].frActCount;
            int    n   = got / WIRE_FRAME_BYTES;
            // We always ask for a full ISO_MAXPKT, so a packet carrying less
            // is reported as kIOReturnUnderrun. That is the normal case here,
            // not an error -- the device paces itself and sends nothing at all
            // in roughly one microframe in seven.
            IOReturn fs = g.inList[ref->idx][f].frStatus;
            if ((fs != kIOReturnSuccess && fs != kIOReturnUnderrun) || got > ISO_MAXPKT) {
                g.frErrIn++;
                pos += LostInFrames(1);
                continue;
            }
            if (n <= 0) { g.shortIn++; continue; }
            // A packet that is not a whole number of wire frames means the
            // device truncated mid-frame; the leftover bytes are lost and the
            // stream shifts, which is audible as a click.
            if (got % WIRE_FRAME_BYTES) g.inGap++;
            float peak = DecodeFrames(g.inBuf[ref->idx] + (size_t)f * ISO_MAXPKT, n, pos);
            if (peak > ipk) ipk = peak;
            pos += (uint64_t)n;
        }
        g.lastInPeak = ipk;
        // pos counts everything the device delivered by the end of this
        // transfer's last bus frame.
        uint64_t host = ClockObserve(pos, BusFrameHostTime(ref->busFrame + (UInt64)XFER_FRAMES));
        PublishClock(pos, host, 0);
        // StartIO returns only now, with a clock anchored on real device
        // frames. Returning before this left CoreAudio extrapolating from
        // (0 frames, session start) for the ~16 ms until the first IN
        // transfer landed; the first real anchor then disagreed by ~800
        // frames and every start began with an overload and a time jump.
        if (g.startPending && pos > 0) {
            g.startPending = 0;
            SignalStart(0);
        }
    }

    if (g.running) {
        int ok = ref->isInput ? SubmitIn(ref->idx) : SubmitOut(ref->idx);
        // A buffer whose resubmission failed used to sit out until the 250 ms
        // watchdog. With three in flight that leaves two, every later submit
        // is then too close to the bus, and the log showed exactly that: runs
        // of a resync every 5 ms lasting up to a watchdog period. Put retired
        // buffers of this direction back as soon as the chain is healthy
        // again; they take the frames after this one, so bus order holds.
        if (ok) {
            if (ref->isInput) {
                for (int i = 0; i < NBUF_IN; i++)
                    if (!g.inRef[i].pending && !SubmitIn(i)) break;
            } else {
                for (int i = 0; i < NBUF; i++)
                    if (!g.outRef[i].pending && !SubmitOut(i)) break;
            }
        }
        if (g.inflight == 0) RearmAll();
    } else if (g.inflight == 0 && !g.midiPosted) {
        CFRunLoopStop(CFRunLoopGetCurrent());
    }
}

#pragma mark - Streaming thread

/**
 * Hands the start result to the thread waiting in A8DJ_UsbStart or A8DJ_UsbStop.
 *
 * @param result 0 on success, -1 on failure.
 */
static void SignalStart(int result)
{
    pthread_mutex_lock(&g.startMutex);
    g.startResult = result;
    g.started     = 1;
    pthread_cond_signal(&g.startCond);
    pthread_mutex_unlock(&g.startMutex);
}

/**
 * Checks that the pipes an alt setting needs were found.
 *
 * @param alt Alternate setting.
 * @return Nonzero if both EP1 pipes exist and, for alt != 0, both isochronous pipes.
 */
static int PipesReady(int alt)
{
    return g.pipeBulkOut && g.pipeBulkIn && (alt == 0 || (g.pipeIsoIn && g.pipeIsoOut));
}

/**
 * Reads the device info, then enables the messages the device sends on its
 * own. Without AUTO_MSG the firmware ACKs writes but never answers READ_IO or
 * forwards MIDI input (sequence taken from OpenA8DJ).
 *
 * Uses the synchronous EP1 path, before the asynchronous reader is posted.
 * The AUTO_MSG write is not checked.
 *
 * @return 0 on success, -2 if GET_DEVICE_INFO got no answer.
 */
static int Handshake(void)
{
    uint8_t reply[512];
    UInt32  got = 0;
    if (Ep1Cmd(EP1_CMD_GET_DEVICE_INFO, NULL, 0, reply, sizeof(reply), &got) != 0) return -2;
    if (got >= 3) g.fwVersion = (uint16_t)(reply[1] | reply[2] << 8);
    static const uint8_t autoMsg[3] = { 1, 0, 0 };
    Ep1Send(EP1_CMD_AUTO_MSG, autoMsg, sizeof(autoMsg));
    return 0;
}

/**
 * Opens the device and interface on the given alt setting, finds the pipes
 * and reads the device info. Alt 1 (isochronous endpoints) streams; alt 0 has
 * only EP1, which is all the idle link needs, without reserving bus bandwidth.
 *
 * Sets the status string on failure; handles already stored in g.dev / g.intf
 * are released by CloseInterface. A device back on its EEPROM image fails fast
 * and clears prepDone so the next prepare uploads again. May block for about
 * 1.7 s waiting for the interface nub after a replug.
 *
 * @param alt Alternate setting, 0 or 1.
 * @return 0 on success, -1 on failure, -2 if the device did not answer
 *         GET_DEVICE_INFO.
 */
static int OpenInterface(int alt)
{
    uint16_t pid = 0, rel = 0;
    DevIf dev = FindDevice(&pid, &rel);
    if (!dev) { SetStatus("no-device"); return -1; }

    if (rel != BCD_UPLOADED) {
        // The device was replugged and is back on its EEPROM image. Hand the
        // upload to the prepare thread and fail fast rather than blocking the
        // host for the seconds it takes to re-enumerate.
        // Only flag it; the next A8DJ_UsbStart spawns the upload. Spawning or
        // joining the prepare thread from here would race the caller's own
        // A8DJ_UsbPrepare on the CoreAudio thread.
        (*dev)->Release(dev);
        SetStatus("needs-firmware");
        g.prepDone = 0;
        return -1;
    }
    g.dev = dev;

    if ((*dev)->USBDeviceOpen(dev) != KERN_SUCCESS) { SetStatus("open-busy"); return -1; }

    UInt8 cfg = 0;
    (*dev)->GetConfiguration(dev, &cfg);
    if (cfg != 1) (*dev)->SetConfiguration(dev, 1);

    IOUSBFindInterfaceRequest req = {
        .bInterfaceClass    = kIOUSBFindInterfaceDontCare,
        .bInterfaceSubClass = kIOUSBFindInterfaceDontCare,
        .bInterfaceProtocol = kIOUSBFindInterfaceDontCare,
        .bAlternateSetting  = kIOUSBFindInterfaceDontCare,
    };
    io_iterator_t iter = IO_OBJECT_NULL;
    io_service_t  svc  = IO_OBJECT_NULL;
    // After a replug the device can sit unconfigured, and macOS only publishes
    // interface nubs once a configuration is set. GetConfiguration can still
    // report 1 in that state, so setting it again and waiting for the nub to
    // appear is the only reliable way through. Seen on hardware: without this
    // the device enumerates but has no IOUSBHostInterface child at all.
    for (int attempt = 0; attempt < 12 && !svc; attempt++) {
        if (attempt) {
            (*dev)->SetConfiguration(dev, 1);
            usleep(150 * 1000);
        }
        if ((*dev)->CreateInterfaceIterator(dev, &req, &iter) == KERN_SUCCESS) {
            svc = IOIteratorNext(iter);
            IOObjectRelease(iter);
        }
    }
    if (!svc) { SetStatus("no-interface"); return -1; }

    IOCFPlugInInterface **plug = NULL;
    SInt32 score = 0;
    kern_return_t kr = IOCreatePlugInInterfaceForService(svc, kIOUSBInterfaceUserClientTypeID,
                                                         kIOCFPlugInInterfaceID, &plug, &score);
    IOObjectRelease(svc);
    if (kr != KERN_SUCCESS || !plug) { SetStatus("no-intf-plugin"); return -1; }

    (*plug)->QueryInterface(plug, CFUUIDGetUUIDBytes(kIOUSBInterfaceInterfaceID182),
                            (LPVOID *)&g.intf);
    (*plug)->Release(plug);
    if (!g.intf) { SetStatus("no-intf-iface"); return -1; }

    if ((*g.intf)->USBInterfaceOpen(g.intf) != KERN_SUCCESS) { SetStatus("intf-busy"); return -1; }

    // The isochronous endpoints only exist on alt setting 1.
    if ((*g.intf)->SetAlternateInterface(g.intf, (UInt8)alt) != KERN_SUCCESS) {
        SetStatus(alt ? "alt1-failed" : "alt0-failed");
        return -1;
    }

    g.pipeBulkOut = FindPipe(g.intf, EP1_BULK_OUT);
    g.pipeBulkIn  = FindPipe(g.intf, EP1_BULK_IN);
    g.pipeIsoIn   = FindPipe(g.intf, EP_ISO_IN);
    g.pipeIsoOut  = FindPipe(g.intf, EP_ISO_OUT);
    if (!PipesReady(alt)) {
        SetStatus("pipes-missing");
        return -1;
    }

    return Handshake();
}

/**
 * Opens the interface on alt 1 and sends AUDIO_PARAMS for g.rate.
 *
 * AUDIO_PARAMS payload: rate code, depth code, largest packet size (LE16), 1.
 * Runs on the streaming thread before streaming starts.
 *
 * @return 0 on success (a missing device-info reply is tolerated), -1 on
 *         failure; the status string says why.
 */
static int OpenAndConfigure(void)
{
    // Upstream ignored a missing device-info reply here; so does streaming.
    if (OpenInterface(1) == -1) return -1;
    uint8_t reply[512];
    UInt32  got = 0;

    int rc = RateCode(g.rate);
    if (rc < 0) { SetStatus("bad-rate"); return -1; }

    // bpp is the largest packet the device should expect: one microframe's worth
    // of sample frames plus one frame of slack.
    int bpp = ((g.rate / 8000) + 1) * WIRE_FRAME_BYTES;
    uint8_t params[5] = { (uint8_t)rc, DEPTH_24,
                          (uint8_t)(bpp & 0xFF), (uint8_t)(bpp >> 8), 1 };
    got = 0;
    if (Ep1Cmd(EP1_CMD_AUDIO_PARAMS, params, sizeof(params),
               reply, sizeof(reply), &got) != 0 || got < 2) {
        SetStatus("audio-params-no-ack");
        return -1;
    }
    if (reply[1] != 1) { SetStatus("audio-params-nak-%u", reply[1]); return -1; }

    return 0;
}

/**
 * Last line of defence. If every buffer somehow failed to go back on the bus,
 * no completion will ever arrive to notice it, so nothing else would restart
 * the stream -- that is the state the device used to get stuck in.
 *
 * Runs every 250 ms on the streaming thread's run loop: releases a pending
 * start, stops the loop after Stop once everything drained, resubmits retired
 * buffers or re-arms the chain, and reposts the EP1 reader.
 *
 * @param timer Unused.
 * @param info  Unused.
 */
static void WatchdogFired(CFRunLoopTimerRef timer, void *info)
{
    (void)timer; (void)info;
    // No device frame within 250 ms: release StartIO anyway, as before.
    if (g.startPending) {
        g.startPending = 0;
        SignalStart(g.running ? 0 : -1);
    }
    if (!g.running && g.inflight == 0 && !g.midiPosted) {
        CFRunLoopStop(CFRunLoopGetCurrent());
        return;
    }
    if (g.running && g.inflight == 0) RearmAll();
    else if (g.running) {
        // A failed IN chain cannot recover by waiting for OUT to also fail.
        for (int i = 0; i < NBUF_IN; i++)
            if (!g.inRef[i].pending) SubmitIn(i);
        for (int i = 0; i < NBUF; i++)
            if (!g.outRef[i].pending) SubmitOut(i);
    }
    // A read that fails to go back out would silently end the MIDI IN path,
    // and nothing else would ever notice: the pipe is idle by design.
    if (g.running && !g.midiPosted) MidiRxPost();
}

/** Session counters, compared between monitor ticks to report per-second deltas. */
typedef struct {
    unsigned resyncIn, resyncOut, rearms, inStarve, outStarve, lost;
    unsigned frErrIn, frErrOut, xferErrIn, xferErrOut, clockResets, outIdle;
    unsigned submitFails;
} CounterSnapshot;

/**
 * Copies the counters MonitorTick reports as per-second deltas.
 *
 * @return The snapshot.
 */
static CounterSnapshot TakeSnapshot(void)
{
    return (CounterSnapshot){
        g.resyncsIn, g.resyncsOut, g.rearms, g.inStarve, g.outStarve, g.inLostFrames,
        g.frErrIn, g.frErrOut, g.xferErrIn, g.xferErrOut, g.clockResets, g.outIdleEvents,
        g.submitFails };
}

/**
 * Seconds since the streaming session started.
 *
 * @param host mach time.
 * @return Seconds, 0 if unknown or before the start.
 */
static double SessionSeconds(uint64_t host)
{
    if (!g.sessionHost || host < g.sessionHost) return 0;
    return (double)(host - g.sessionHost) / TicksPerSecond();
}

/**
 * One second of diagnostics: drain the event ring into the log, then write a
 * summary line if anything happened. Lines carry wall-clock time for lining
 * up with what was heard, and stream time (t=) for lining up with each other.
 *
 * Also moves the per-window extremes into the gSec* values shown in the status
 * file. Without a log only those and the snapshot are updated and pending events
 * are discarded. Monitor thread.
 *
 * @param log  Event log, or NULL.
 * @param prev Snapshot of the previous tick; updated.
 */
static void MonitorTick(FILE *log, CounterSnapshot *prev)
{
    long errWin  = atomic_exchange(&g.clockErrWinUs, 0);
    int  lateWin = atomic_exchange(&g.cbLateWinMs, 0);
    long inWin   = atomic_exchange(&g.inMarginWin, 1L << 30);
    long outWin  = atomic_exchange(&g.outMarginWin, 1L << 30);
    gSecClockErrUs = errWin;
    gSecCbLateMs   = lateWin;
    gSecInMargin   = inWin;
    gSecOutMargin  = outWin;
    if (!log) { *prev = TakeSnapshot(); g.evTail = g.evHead; return; }

    char wall[16];
    time_t now = time(NULL);
    struct tm tmv;
    localtime_r(&now, &tmv);
    strftime(wall, sizeof(wall), "%H:%M:%S", &tmv);

    unsigned head = atomic_load_explicit(&g.evHead, memory_order_acquire);
    if (head - g.evTail > EVENT_RING) {
        fprintf(log, "[%s] %u events lost\n", wall, head - g.evTail - EVENT_RING);
        g.evTail = head - EVENT_RING;
    }
    for (; g.evTail != head; g.evTail++) {
        unsigned i = g.evTail % EVENT_RING;
        double t = SessionSeconds(g.events[i].host);
        int a = g.events[i].a, b = g.events[i].b;
        switch (g.events[i].kind) {
        case EV_RESYNC_IN:
        case EV_RESYNC_OUT:
            fprintf(log, "[%s t=%.3fs] resync %s: %d ms past the planned frame  gap %.3f ms  (IOReturn 0x%08x)\n",
                    wall, t, g.events[i].kind == EV_RESYNC_IN ? "IN " : "OUT", a, b / 8.0,
                    (unsigned)g.events[i].c);
            break;
        case EV_SUBMIT_FAIL:
            if (b == INT_MIN)
                fprintf(log, "[%s t=%.3fs] requeue failed %s: no bus frame  (IOReturn 0x%08x)\n",
                        wall, t, a ? "IN " : "OUT", (unsigned)g.events[i].c);
            else
                fprintf(log, "[%s t=%.3fs] requeue failed %s: %d ms past the planned frame  (IOReturn 0x%08x)\n",
                        wall, t, a ? "IN " : "OUT", b, (unsigned)g.events[i].c);
            break;
        case EV_REARM:
            fprintf(log, "[%s t=%.3fs] rearm: all transfers stopped  IN %d ms / OUT %d ms late\n", wall, t, a, b);
            break;
        case EV_CLOCK_RESET:
            fprintf(log, "[%s t=%.3fs] clock filter restart: error %+d ms\n", wall, t, a);
            break;
        case EV_OUT_IDLE:
            fprintf(log, "[%s t=%.3fs] output idle: CoreAudio stopped writing (preceding %d uframe shortfall not counted as starve)\n",
                    wall, t, a);
            break;
        case EV_OUT_RESUME:
            fprintf(log, "[%s t=%.3fs] output resumed: stopped %d ms%s\n", wall, t, a,
                    a < 1000 ? "  (short stop: possibly a late writer, i.e. a real dropout)" : "");
            break;
        case EV_CLOCK_SPIKE:
            fprintf(log, "[%s t=%.3fs] clock error %+d us (arrival %s than the line)\n",
                    wall, t, a, a > 0 ? "later" : "earlier");
            break;
        default:
            break;
        }
    }

    CounterSnapshot cur = TakeSnapshot();
    int changed = memcmp(&cur, prev, sizeof(cur)) != 0;
    if (changed || errWin > 500) {
        char inM[24], outM[24];
        FormatMargin(inM, sizeof(inM), inWin);
        FormatMargin(outM, sizeof(outM), outWin);
        fprintf(log, "[%s t=%.0fs] 1 s summary: resync IN+%u OUT+%u rearm+%u | capture starve+%u (min margin %s) | "
                     "output starve+%u (min margin %s) | output idle+%u | gaps filled+%u | uframe errors in+%u out+%u | "
                     "transfer errors in+%u out+%u | requeue failures+%u | filter restarts+%u | max clock error %ld us | max completion delay %d ms\n",
                wall, SessionSeconds(mach_absolute_time()),
                cur.resyncIn - prev->resyncIn, cur.resyncOut - prev->resyncOut, cur.rearms - prev->rearms,
                cur.inStarve - prev->inStarve, inM, cur.outStarve - prev->outStarve, outM,
                cur.outIdle - prev->outIdle,
                cur.lost - prev->lost, cur.frErrIn - prev->frErrIn, cur.frErrOut - prev->frErrOut,
                cur.xferErrIn - prev->xferErrIn, cur.xferErrOut - prev->xferErrOut,
                cur.submitFails - prev->submitFails,
                cur.clockResets - prev->clockResets, errWin, lateWin);
    }
    *prev = cur;
    fflush(log);
}

/**
 * Monitor thread of one streaming session.
 *
 * The streaming thread runs under a time-constraint policy, so it must not do
 * file IO. This one publishes the counters instead, once a second.
 *
 * Opens the event log, then about once a second ensures the MIDI ports exist,
 * publishes the status file and runs MonitorTick until running clears. Started
 * by StreamThread, joined by A8DJ_UsbStop.
 *
 * @param arg Unused.
 * @return NULL.
 */
static void *MonitorThread(void *arg)
{
    (void)arg;
    pthread_setname_np("Audio8DJ status");
    // Created from the time-constraint thread; make sure it is an ordinary one,
    // because it does file IO.
    thread_standard_policy_data_t std = { 0 };
    thread_policy_set(pthread_mach_thread_np(pthread_self()),
                      THREAD_STANDARD_POLICY, (thread_policy_t)&std,
                      THREAD_STANDARD_POLICY_COUNT);
    FILE *log = A8DJ_LOG_OPEN(A8DJ_EVENT_LOG, 1 << 20);
    if (log) {
        char wall[32];
        time_t now = time(NULL);
        struct tm tmv;
        localtime_r(&now, &tmv);
        strftime(wall, sizeof(wall), "%Y-%m-%d %H:%M:%S", &tmv);
        fprintf(log, "=== %s start %d Hz  uframes=%d nbuf=%d in_nbuf=%d  lead=%u frames  "
                     "safety in=%u out=%u ===\n",
                wall, g.rate, gUframes, gNbuf, gNbufIn, g.leadFrames,
                A8DJ_UsbSafetyOffsetFrames(g.rate, 1), A8DJ_UsbSafetyOffsetFrames(g.rate, 0));
        fflush(log);
    }
    CounterSnapshot prev = TakeSnapshot();
    while (g.running) {
        A8DJ_MidiInit();          // no-op once the ports exist
        PublishStatus();
        // Short naps so A8DJ_UsbStop, which joins this thread, is not held up
        // for the best part of a second inside StopIO.
        for (int i = 0; i < 20 && g.running; i++) usleep(50 * 1000);
        MonitorTick(log, &prev);
    }
    if (log) {
        fprintf(log, "=== stop t=%.0fs  resync IN=%u OUT=%u  max clock error %ld us  max completion delay %d ms ===\n",
                SessionSeconds(mach_absolute_time()), g.resyncsIn, g.resyncsOut,
                g.clockErrMaxUs, g.cbLateMaxMs);
        fclose(log);
    }
    return NULL;
}

/**
 * Streaming thread: configures the device, queues both transfer chains and
 * runs the run loop for one session.
 *
 * Reports the start result through SignalStart; success only after the first
 * IN frames (or the watchdog). Switches itself to a time-constraint policy
 * before entering the run loop and returns once the loop stops.
 *
 * @param arg Unused.
 * @return NULL.
 */
static void *StreamThread(void *arg)
{
    (void)arg;
    pthread_setname_np("Audio8DJ USB");
    if (OpenAndConfigure() != 0) { PublishStatus(); SignalStart(-1); return NULL; }

    CFRunLoopSourceRef src = NULL;
    if ((*g.intf)->CreateInterfaceAsyncEventSource(g.intf, &src) != KERN_SUCCESS || !src) {
        SetStatus("no-event-source");
        SignalStart(-1);
        return NULL;
    }
    // Retained so A8DJ_UsbStop can safely poke it even if this thread has
    // already unwound; a run loop dies with its thread otherwise.
    g.runLoop = CFRunLoopGetCurrent();
    CFRetain(g.runLoop);
    CFRunLoopAddSource(g.runLoop, src, kCFRunLoopDefaultMode);

    UInt64 frame = 0;
    AbsoluteTime at;
    if ((*g.intf)->GetBusFrameNumber(g.intf, &frame, &at) != KERN_SUCCESS) {
        SetStatus("no-bus-frame");
        CFRunLoopRemoveSource(g.runLoop, src, kCFRunLoopDefaultMode);
        CFRelease(src);
        SignalStart(-1);
        return NULL;
    }
    g.nextIn = g.nextOut = frame + 16;

    // Stop may have timed out waiting for setup. Never resurrect a cancelled
    // session after Stop cleared running, otherwise its join can wait forever.
    pthread_mutex_lock(&g.startMutex);
    if (g.cancelStart) {
        pthread_mutex_unlock(&g.startMutex);
        CFRunLoopRemoveSource(g.runLoop, src, kCFRunLoopDefaultMode);
        CFRelease(src);
        SignalStart(-1);
        return NULL;
    }
    g.running = 1;
    pthread_mutex_unlock(&g.startMutex);
    g.sessionHost    = mach_absolute_time();
    PublishClock(0, g.sessionHost, 1);
    g.outFrames      = 0;
    g.outBytePos     = OUT_START_PHASE;
    g.uframeCursor   = 0;
    g.leadFrames     = A8DJ_UsbOutputLeadFrames((double)g.rate);

    CFRunLoopTimerRef watchdog =
        CFRunLoopTimerCreate(NULL, CFAbsoluteTimeGetCurrent() + 0.25, 0.25,
                             0, 0, WatchdogFired, NULL);
    if (!watchdog) {
        g.running = 0;
        SetStatus("no-watchdog");
        CFRunLoopRemoveSource(g.runLoop, src, kCFRunLoopDefaultMode);
        CFRelease(src);
        SignalStart(-1);
        return NULL;
    }
    CFRunLoopAddTimer(g.runLoop, watchdog, kCFRunLoopDefaultMode);

    for (int i = 0; i < NBUF_IN; i++) SubmitIn(i);
    for (int i = 0; i < NBUF; i++) SubmitOut(i);

    // Only now, with the setup commands done, does the async reader take over
    // EP1 IN. It stays posted for as long as we are running.
    // The SPSC cursors live across sessions: resetting them races the MIDI
    // consumer. It drains any remaining bytes in arrival order.
    MidiRxPost();


    int haveIn = 0, haveOut = 0;
    for (int i = 0; i < NBUF_IN; i++) haveIn += g.inRef[i].pending;
    for (int i = 0; i < NBUF; i++) haveOut += g.outRef[i].pending;
    if (!haveIn || !haveOut) {
        g.running = 0;
        SetStatus("initial-transfer-failed");
    } else SetStatus("streaming");
    if (g.running && pthread_create(&g.monThread, NULL, MonitorThread, NULL) == 0) g.monValid = 1;
    // Success is signalled from the first IN completion (or the watchdog).
    if (g.running) g.startPending = 1;
    else SignalStart(-1);

    SetRealtimeThread((double)XFER_UFRAMES / 8.0);
    CFRunLoopRun();
    if (g.startPending) { g.startPending = 0; SignalStart(-1); }
    if (atomic_exchange(&g.running, 0)) SetStatus("usb-loop-ended");

    if (watchdog) {
        CFRunLoopRemoveTimer(g.runLoop, watchdog, kCFRunLoopDefaultMode);
        CFRelease(watchdog);
    }
    CFRunLoopRemoveSource(g.runLoop, src, kCFRunLoopDefaultMode);
    CFRelease(src);
    return NULL;
}

#pragma mark - Public API

/**
 * Prepare firmware on a worker thread so StartIO does not block for USB
 * re-enumeration. Presence monitoring retries preparation on cold replug.
 *
 * If the device reports bcdDevice 0x000E, uploads the firmware and waits up to
 * 10 s (50 polls of 200 ms) for it to come back with BCD_UPLOADED. Sets prepDone
 * and clears prepBusy when finished, whatever the outcome.
 *
 * @param arg Unused.
 * @return NULL.
 */
static void *PrepThread(void *arg)
{
    (void)arg;
    pthread_setname_np("Audio8DJ prep");

    uint16_t pid = 0, rel = 0;
    DevIf dev = FindDevice(&pid, &rel);
    if (dev) {
        if (rel == 0x000e && UploadFirmware(dev) == 0) {
            (*dev)->Release(dev);
            dev = NULL;
            for (int i = 0; i < 50 && !dev; i++) {
                usleep(200 * 1000);
                dev = FindDevice(&pid, &rel);
                if (dev && rel != BCD_UPLOADED) { (*dev)->Release(dev); dev = NULL; }
            }
        }
        if (dev) (*dev)->Release(dev);
    }
    g.prepDone = 1;
    g.prepBusy = 0;
    return NULL;
}

/**
 * Sets the transfer geometry, ignoring out-of-range values.
 *
 * @param uframes Microframes per transfer: a multiple of 8, 8..XFER_UFRAMES_MAX.
 * @param nbuf    OUT transfers in flight, 2..NBUF_OUT_MAX.
 */
static void ApplyProfile(int uframes, int nbuf)
{
    if (uframes >= 8 && uframes <= XFER_UFRAMES_MAX && (uframes % 8) == 0)
        gUframes = uframes;
    if (nbuf >= 2 && nbuf <= NBUF_OUT_MAX)
        gNbuf = nbuf;
}


/**
 * Clamps a configured time to 0..100000 us.
 *
 * @param us Microseconds.
 * @return Clamped value.
 */
static int ClampUs(int us)
{
    return us < 0 ? 0 : us > 100000 ? 100000 : us;
}

#ifndef A8DJ_CONFIG_PATHS
#define A8DJ_CONFIG_PATHS { "/Users/Shared/audio8dj.conf", \
                            "/Library/Preferences/com.sawada.audio8dj.conf" }
#endif
static const char *const kConfigPaths[] = A8DJ_CONFIG_PATHS;  ///< Searched in order; the first existing file wins

/** Identity of the config file last read, so an edit can be noticed. */
typedef struct {
    int    which;          // index into kConfigPaths, -1 if none exists
    dev_t  dev;  ///< From stat()
    ino_t  ino;  ///< From stat()
    off_t  size;  ///< From stat()
    struct timespec mtime;  ///< From stat()
} ConfigStamp;
static ConfigStamp gConfigStamp = { -2, 0, 0, 0, {0, 0} };  ///< which = -2: not read yet

/**
 * Stats the config paths in order; the first that exists counts.
 *
 * @return Its stamp; which is -1 if no file exists.
 */
static ConfigStamp CurrentConfigStamp(void)
{
    ConfigStamp st = { -1, 0, 0, 0, {0, 0} };
    for (size_t p = 0; p < sizeof(kConfigPaths) / sizeof(kConfigPaths[0]); p++) {
        struct stat info;
        if (stat(kConfigPaths[p], &info) != 0) continue;
        st.which = (int)p;
        st.dev = info.st_dev;
        st.ino = info.st_ino;
        st.size = info.st_size;
        st.mtime = info.st_mtimespec;
        break;
    }
    return st;
}

/**
 * Compares two config stamps.
 *
 * @param a Stamp.
 * @param b Stamp.
 * @return Nonzero if both describe the same file state.
 */
static int SameStamp(ConfigStamp a, ConfigStamp b)
{
    return a.which == b.which && a.dev == b.dev && a.ino == b.ino && a.size == b.size &&
           a.mtime.tv_sec == b.mtime.tv_sec && a.mtime.tv_nsec == b.mtime.tv_nsec;
}

/**
 * Comment lines, also indented ones, carry nothing. The app parses the same way.
 *
 * @param line Config line.
 * @return Nonzero if the first non-blank character is '#'.
 */
static int IsCommentLine(const char *line)
{
    line += strspn(line, " \t");
    return *line == '#';
}

/**
 * Applies a preset line (first pass of LoadConfig).
 *
 * Presets first, then individual keys, wherever they sit in the file:
 * set-latency.sh appends the preset line after any tuning keys.
 *
 * @param line Config line; anything but a known preset is ignored.
 */
static void ApplyPreset(const char *line)
{
    char name[16];
    if (IsCommentLine(line) || sscanf(line, " preset = %15s", name) != 1) return;
    if (strcmp(name, "safe") == 0)      { ApplyProfile(16, 4); gInMarginUs = -1; }
    else if (strcmp(name, "mid") == 0)  { ApplyProfile(16, 3); gInMarginUs = -1; }
    else if (strcmp(name, "low") == 0)  { ApplyProfile(8, 4); gInMarginUs = -1; }
    // Measured on a loopback (48 kHz): 6.7 ms round trip at a 32-frame
    // buffer, no dropouts in 5 minutes. 3 ms is the shortest queue that
    // schedules at all, and 0.5 ms is the smallest input slack that held
    // (0.25 ms left one frame to spare; 0 starved).
    else if (strcmp(name, "fast") == 0) { ApplyProfile(8, 3); gInMarginUs = 500; }
}

/**
 * Applies one tuning key (second pass of LoadConfig).
 *
 * Unknown keys and out-of-range in_nbuf / link_alt values are ignored.
 *
 * @param line Config line.
 */
static void ApplyKey(const char *line)
{
    int v = 0;
    if (IsCommentLine(line)) return;
    if (sscanf(line, " uframes = %d", &v) == 1)                ApplyProfile(v, gNbuf);
    else if (sscanf(line, " nbuf = %d", &v) == 1)              ApplyProfile(gUframes, v);
    else if (sscanf(line, " in_margin_us = %d", &v) == 1)      gInMarginUs = ClampUs(v);
    else if (sscanf(line, " out_margin_us = %d", &v) == 1)     gOutMarginUs = ClampUs(v);
    else if (sscanf(line, " hw_latency_in_us = %d", &v) == 1)  gHwLatencyInUs = ClampUs(v);
    else if (sscanf(line, " hw_latency_out_us = %d", &v) == 1) gHwLatencyOutUs = ClampUs(v);
    else if (sscanf(line, " in_nbuf = %d", &v) == 1 && v >= 2 && v <= NBUF_MAX) gInNbufKey = v;
    else if (sscanf(line, " link_alt = %d", &v) == 1 && (v == 0 || v == 1)) gLinkAltKey = v;
}

/**
 * Loads the latency configuration, starting from the low profile defaults.
 *
 * Latency profile, read when the plug-in is initialised.
 *
 *   /Users/Shared/audio8dj.conf          (editable without sudo)
 *   /Library/Preferences/com.sawada.audio8dj.conf
 *
 * Contents are one key per line:
 *   preset=safe | mid | low | fast   (default without a file: low)
 *   (edits are picked up between sessions; see A8DJ_UsbReloadConfig)
 *   uframes=8|16|24|32     microframes per transfer
 *   nbuf=2|3|4             transfers in flight (raised until >= 3 ms queued)
 *   in_nbuf=2..8           IN reads in flight (default: nbuf). Capture latency
 *                          does not depend on it; a deeper IN queue only gives
 *                          late callbacks more room before the clock resyncs
 *   in_margin_us=N         input slack beyond one transfer (default: one transfer)
 *   out_margin_us=N        output slack beyond lead + one transfer (default 0)
 *   hw_latency_in_us=N     converter/device latency reported to apps (default 0)
 *   hw_latency_out_us=N    same, output side; set from a loopback measurement
 *   link_alt=0|1           alt setting for the idle link (default: 0, falling
 *                          back to 1 if the device stays silent on alt 0)
 *   name=TEXT              device name, name.<serial>=TEXT for one device
 *                          (read by A8DJ_UsbDeviceName, see device_name_inc.h)
 *
 * Read at Initialize, and again whenever the file changes while no stream is
 * running (A8DJ_UsbReloadConfig), so the latency reported to CoreAudio always
 * matches what the engine does. A change made mid-stream applies once every
 * app has stopped using the device; no coreaudiod restart is needed.
 *
 * Two passes: presets first, then individual keys. Afterwards nbuf and in_nbuf
 * are raised until at least 3 ms (24 microframes) are queued per direction.
 */
static void LoadConfig(void)
{
    // No file (or no preset line) means the low profile: the fastest one that
    // ran 5 minutes without a resync on an M3 Pro / macOS 15 (fast resynced
    // about 100 times in the same run). Remeasure fast after changes there.
    gUframes = 8; gNbuf = 4; gNbufIn = 4;
    gInMarginUs = -1; gOutMarginUs = 0;
    gHwLatencyInUs = gHwLatencyOutUs = 0;
    gInNbufKey = -1;
    gLinkAltKey = -1;
    gConfigStamp = CurrentConfigStamp();
    if (gConfigStamp.which < 0) return;
    FILE *f = fopen(kConfigPaths[gConfigStamp.which], "r");
    if (!f) return;
    char line[128];
    for (int pass = 0; pass < 2; pass++) {
        if (fseek(f, 0, SEEK_SET) != 0) break;
        while (fgets(line, sizeof(line), f)) {
            if (line[0] == '#') continue;
            if (pass == 0) ApplyPreset(line);
            else ApplyKey(line);
        }
    }
    fclose(f);
    // Measured on this hardware: with less than about 3 ms queued, the next
    // transfer's frame has already passed by the time the previous one
    // completes, so every single submission is rescheduled (8x2 = 2 ms:
    // 12,000 resyncs a minute). Keep the queue at or above 3 ms.
    while (gNbuf * gUframes < 24 && gNbuf < NBUF_OUT_MAX) gNbuf++;
    gNbufIn = gInNbufKey > 0 ? gInNbufKey : gNbuf;
    while (gNbufIn * gUframes < 24 && gNbufIn < NBUF_MAX) gNbufIn++;
}

void A8DJ_UsbDeviceName(char *out, size_t size)
{
    static ConfigStamp stamp = { -2, 0, 0, 0, {0, 0} };
    static char serial[sizeof(gSerial)] = "\x01";   // never a real serial: first call reads
    static char name[A8DJ_NAME_MAX] = A8DJ_DEFAULT_NAME;
    char current[sizeof(gSerial)];
    pthread_mutex_lock(&gSerialMutex);
    snprintf(current, sizeof(current), "%s", gSerial);
    pthread_mutex_unlock(&gSerialMutex);
    ConfigStamp now = CurrentConfigStamp();
    if (!SameStamp(now, stamp) || strcmp(current, serial) != 0) {
        stamp = now;
        snprintf(serial, sizeof(serial), "%s", current);
        char text[4096] = "";
        FILE *f = now.which >= 0 ? fopen(kConfigPaths[now.which], "r") : NULL;
        if (f) {
            text[fread(text, 1, sizeof(text) - 1, f)] = 0;
            fclose(f);
        }
        A8DJ_ResolveName(text, serial, name, sizeof(name));
    }
    snprintf(out, size, "%s", name);
}

/**
 * Re-read the config if it changed, but only between sessions: the engine's
 * geometry and the offsets CoreAudio was told must never disagree mid-stream.
 * Returns nonzero when anything CoreAudio sees (offsets, latency) changed.
 * Called from the HAL presence worker, serialized with Start/Stop.
 *
 * @return Nonzero if anything CoreAudio sees changed.
 */
int A8DJ_UsbReloadConfig(void)
{
    if (!g.inited || g.threadValid || g.running) return 0;
    if (SameStamp(CurrentConfigStamp(), gConfigStamp)) return 0;
    int u = gUframes, n = gNbuf, im = gInMarginUs, om = gOutMarginUs;
    int hi = gHwLatencyInUs, ho = gHwLatencyOutUs;
    LoadConfig();
    // in_nbuf takes effect at the next start and changes nothing CoreAudio
    // is told, so it does not count as a change here.
    return u != gUframes || n != gNbuf || im != gInMarginUs || om != gOutMarginUs ||
           hi != gHwLatencyInUs || ho != gHwLatencyOutUs;
}

/**
 * One-time initialisation plus firmware preparation in the background.
 *
 * First call: loads the config, creates the mutexes, allocates the rings and DMA
 * buffers (kept for the life of the process) and creates the MIDI ports.
 * Every call: publishes the status file, joins a finished prepare thread and
 * starts a new one unless one runs or a pass has completed (prepDone).
 */
void A8DJ_UsbPrepare(void)
{
    if (!g.inited) {
        LoadConfig();
        pthread_mutex_init(&g.startMutex, NULL);
        pthread_cond_init(&g.startCond, NULL);
        pthread_mutex_init(&g.ep1Mutex, NULL);
        // These outlive every streaming session. CoreAudio's IO thread can
        // still be inside ReadCapture/WritePlayback when StopIO lands, and an
        // aborted isochronous transfer can still complete after it, so freeing
        // these per session would invalidate callbacks still using them.
        g.capture  = calloc((size_t)RING_FRAMES * A8DJ_CHANNELS, sizeof(Float32));
        g.playback = calloc((size_t)RING_FRAMES * A8DJ_CHANNELS, sizeof(Float32));
        g.captureSlots = calloc(RING_FRAMES, sizeof(A8DJ_RingSlot));
        g.playbackSlots = calloc(RING_FRAMES, sizeof(A8DJ_RingSlot));
        if (g.captureSlots && g.playbackSlots) {
            for (size_t i = 0; i < RING_FRAMES; i++) {
                atomic_flag_clear(&g.captureSlots[i].busy);
                atomic_flag_clear(&g.playbackSlots[i].busy);
            }
        }
        for (int i = 0; i < NBUF_MAX; i++) {
            g.inBuf[i]   = calloc(XFER_UFRAMES_MAX, ISO_MAXPKT);
            g.outBuf[i]  = calloc(XFER_UFRAMES_MAX, ISO_MAXPKT);
            g.inList[i]  = calloc(XFER_UFRAMES_MAX, sizeof(IOUSBIsocFrame));
            g.outList[i] = calloc(XFER_UFRAMES_MAX, sizeof(IOUSBIsocFrame));
            g.inRef[i]   = (XferRef){ .idx = i, .isInput = 1 };
            g.outRef[i]  = (XferRef){ .idx = i, .isInput = 0 };
        }
        g.buffersReady = g.capture && g.playback && g.captureSlots && g.playbackSlots;
        for (int i = 0; i < NBUF_MAX; i++)
            if (!g.inBuf[i] || !g.outBuf[i] || !g.inList[i] || !g.outList[i]) g.buffersReady = 0;
        g.inited = 1;
        if (g.buffersReady) A8DJ_MidiInit();
    }
    // So the MIDI state is visible even when no audio is running.
    PublishStatus();

    if (g.prepBusy) return;
    if (g.prepValid) { pthread_join(g.prepThread, NULL); g.prepValid = 0; }
    if (g.prepDone) return;
    g.prepBusy = 1;
    if (pthread_create(&g.prepThread, NULL, PrepThread, NULL) == 0) g.prepValid = 1;
    else { g.prepBusy = 0; g.prepDone = 1; }
}

/**
 * Releases interface and device, after switching back to alt 0.
 *
 * Takes ep1Mutex so no MIDI sender is inside a write. Pipe indices are left for
 * the caller to clear.
 */
static void CloseInterface(void)
{
    pthread_mutex_lock(&g.ep1Mutex);
    if (g.intf) {
        (*g.intf)->SetAlternateInterface(g.intf, 0);
        (*g.intf)->USBInterfaceClose(g.intf);
        (*g.intf)->Release(g.intf);
        g.intf = NULL;
    }
    if (g.dev) {
        (*g.dev)->USBDeviceClose(g.dev);
        (*g.dev)->Release(g.dev);
        g.dev = NULL;
    }
    pthread_mutex_unlock(&g.ep1Mutex);
}

/**
 * Clears only what belongs to one streaming session; the rings, the mutexes and
 * the prepare state must survive.
 */
static void ResetSession(void)
{
    g.pipeIsoIn = g.pipeIsoOut = g.pipeBulkOut = g.pipeBulkIn = 0;
    g.runLoop        = NULL;
    g.inflight       = 0;
    g.started        = 0;
    g.startPending   = 0;
    g.startResult    = 0;
    g.cancelStart    = 0;
    g.running        = 0;
    g.nextIn         = g.nextOut = 0;
    PublishClock(0, 0, 0);
    g.outFrames      = 0;
    g.outBytePos     = 0;
    g.uframeCursor   = 0;
    g.lastOutPeak    = g.lastInPeak = 0.0f;
    g.lastDriftErr   = 0;
    g.resyncs        = 0;
    g.submitFails    = 0;
    g.rearms         = 0;
    g.lastWriteFrame = 0;
    g.lastWriteEnd   = 0;
    g.publishTick    = 0;
    g.xferErrIn      = g.xferErrOut = 0;
    g.frErrIn        = g.frErrOut = 0;
    g.shortIn        = g.inGap = 0;
    g.outStarve      = 0;
    g.outIdleEvents  = 0;
    g.outIdle        = 0;
    g.outIdleStart   = 0;
    g.starveRun      = 0;
    g.starveRunMin   = 0;
    g.lastWriteFrames = 0;
    g.startStarve    = 0;
    g.outMarginMin   = 1L << 30;
    g.inStarve       = 0;
    g.inMarginMin    = 1L << 30;
    g.driftAvg       = 0.0;
    g.driftPrimed    = 0;
    g.driftFix       = 0;
    g.inLostFrames   = 0;
    g.pendingInGapUframes = g.pendingOutGapUframes = 0;
    g.inLossCarry    = 0.0;
    g.dllPrimed      = 0;
    g.clockErrMaxUs  = 0;
    g.clockResets    = 0;
    g.resyncsIn = g.resyncsOut = 0;
    g.clockErrWinUs  = 0;
    g.cbLateWinMs = g.cbLateMaxMs = 0;
    g.inMarginWin = g.outMarginWin = 1L << 30;
    g.sessionHost = g.lastSpikeHost = 0;
    g.evHead = 0;
    g.evTail = 0;
    for (int i = 0; i < NBUF_MAX; i++) g.inRef[i].gapUframes = 0;
}

/**
 * Starts a streaming session.
 *
 * Takes the interface over from the idle link, resets the session state, starts
 * the streaming thread and waits up to 5 s for its result. Fails fast while
 * firmware preparation is pending.
 *
 * @param inRate Sample rate in Hz; an integer rate RateCode accepts.
 * @return 0 on success or if already running, -1 on failure (the session is
 *         stopped again).
 */
int A8DJ_UsbStart(double inRate)
{
    if (!isfinite(inRate) || inRate < 1 || inRate > A8DJ_MAX_RATE ||
        inRate != (double)(int)inRate || RateCode((int)inRate) < 0) return -1;
    if (g.buffersQuarantined) return -1;
    A8DJ_UsbPrepare();
    if (g.running) return 0;
    if (g.threadValid) return -1;

    // Normally already done at Initialize; this only bites after a replug, and
    // has to stay short so StartIO does not look hung to CoreAudio.
    if (g.prepBusy || !g.prepDone) return -1;

    // The streaming session opens the interface itself.
    A8DJ_UsbLinkDown();
    if (g.buffersQuarantined) return -1;
    ResetSession();
    g.rate = (int)inRate;
    if (!g.buffersReady) { SetStatus("no-memory"); return -1; }
    // Generation tags invalidate old audio. Clearing live ring storage here
    // raced the last HAL callback from the previous session.

    if (pthread_create(&g.thread, NULL, StreamThread, NULL) != 0) {
        SetStatus("thread-failed");
        return -1;
    }
    g.threadValid = 1;

    struct timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += 5;

    pthread_mutex_lock(&g.startMutex);
    while (!g.started)
        if (pthread_cond_timedwait(&g.startCond, &g.startMutex, &deadline) != 0) break;
    int result = g.started ? g.startResult : -1;
    pthread_mutex_unlock(&g.startMutex);

    if (result != 0) A8DJ_UsbStop();
    return result;
}

/**
 * Stops the streaming session and closes the interface.
 *
 * Waits for setup to finish, lets a MIDI sender leave EP1, joins the monitor
 * thread, aborts the pipes and waits up to 1 s for every transfer and the EP1
 * read to complete before joining the streaming thread. Anything still
 * outstanding quarantines the DMA buffers: no session starts again in this
 * process.
 */
void A8DJ_UsbStop(void)
{
    if (!g.inited) return;
    pthread_mutex_lock(&g.startMutex);
    g.cancelStart = 1;
    g.running = 0;
    // Setup owns the interface until it signals completion. In the timeout
    // path, touching/closing it concurrently with OpenAndConfigure is unsafe.
    while (g.threadValid && !g.started)
        pthread_cond_wait(&g.startCond, &g.startMutex);
    pthread_mutex_unlock(&g.startMutex);

    // A sender which was already in WritePipeTO must finish before any close.
    pthread_mutex_lock(&g.ep1Mutex);
    pthread_mutex_unlock(&g.ep1Mutex);
    if (g.monValid) { pthread_join(g.monThread, NULL); g.monValid = 0; }

    if (g.threadValid) {
        // Make the queued isochronous transfers complete so the stream thread's
        // callback sees inflight reach zero and stops its own run loop. Killing
        // the run loop here instead left transfers pending in the kernel that
        // later wrote into buffers the thread had already freed -- that is what
        // took coreaudiod down after a few device switches.
        if (g.intf) {
            if (g.pipeIsoIn)  (*g.intf)->AbortPipe(g.intf, g.pipeIsoIn);
            if (g.pipeIsoOut) (*g.intf)->AbortPipe(g.intf, g.pipeIsoOut);
            if (g.pipeBulkIn) (*g.intf)->AbortPipe(g.intf, g.pipeBulkIn);
        }
        for (int i = 0; i < 200 && (g.inflight > 0 || g.midiPosted); i++) usleep(5 * 1000);
        if (g.runLoop) CFRunLoopStop(g.runLoop);
        pthread_join(g.thread, NULL);
        g.threadValid = 0;
        if (g.inflight > 0 || g.midiPosted) {
            g.buffersQuarantined = 1;
            SetStatus("undrained-usb-restart-required");
        }
        if (g.runLoop) { CFRelease(g.runLoop); g.runLoop = NULL; }
    }

    CloseInterface();
    if (strcmp(A8DJ_UsbStatus(), "streaming") == 0) SetStatus("stopped");
    PublishStatus();
}

/**
 * Reads the published clock anchor coherently (seqlock reader, up to 8 attempts).
 *
 * @param outFrames   Receives the device frame count; may be NULL.
 * @param outHostTime Receives the mach host time of that count; may be NULL.
 * @param outSeed     Receives clockSeed + 1, which changes whenever the timeline
 *                    restarts; may be NULL.
 * @return 1 with a coherent anchor; 0 while not running, before the first device
 *         frame, or if no coherent read succeeded.
 */
int A8DJ_UsbGetClock(uint64_t *outFrames, uint64_t *outHostTime, uint64_t *outSeed)
{
    if (!g.running || g.startPending) return 0;
    for (int attempt = 0; attempt < 8; attempt++) {
        uint64_t sequence = atomic_load(&g.clockSequence);
        if (sequence & 1) continue;
        uint64_t frames = atomic_load(&g.deviceFrames);
        uint64_t host = atomic_load(&g.deviceHostTime);
        uint64_t seed = atomic_load(&g.clockSeed);
        if (sequence != atomic_load(&g.clockSequence)) continue;
        if (!g.running || !host) return 0;
        if (outFrames) *outFrames = frames;
        if (outHostTime) *outHostTime = host;
        if (outSeed) *outSeed = seed + 1;
        return 1;
    }
    // The caller keeps its last coherent timestamp; never publish half a pair.
    return 0;
}

/**
 * Copies capture frames at absolute positions for the HAL IO cycle.
 *
 * Frames not received in this session read as silence. After the first second
 * it tracks the input margin and counts reads past the received frames
 * (inStarve). HAL IO thread.
 *
 * @param outBuf       Receives inFrames interleaved frames of A8DJ_CHANNELS.
 * @param inStartFrame Absolute position of the first frame.
 * @param inFrames     Number of frames.
 */
void A8DJ_UsbReadCapture(Float32 *outBuf, uint64_t inStartFrame, uint32_t inFrames)
{
    if (!outBuf) return;
    if (!g.capture || !g.captureSlots || !g.running || UINT64_MAX - inStartFrame < inFrames) {
        memset(outBuf, 0, (size_t)inFrames * A8DJ_CHANNELS * sizeof(Float32));
        return;
    }
    uint64_t generation = g.clockSeed;
    uint64_t have = g.deviceFrames;
    if (have > (uint64_t)g.rate) {
        // Signed distance in both directions: a read that starts past `have`
        // is a shortfall of exactly that many frames, not "infinitely short".
        // FrameDistance saturates at +-INT64_MAX, so only the subtraction can
        // still overflow.
        int64_t ahead = FrameDistance(have, inStartFrame);
        long margin = ahead < -INT64_MAX + (int64_t)inFrames
            ? -LONG_MAX : (long)(ahead - (int64_t)inFrames);
        if (margin < g.inMarginMin) g.inMarginMin = margin;
        AtomicMinLong(&g.inMarginWin, margin);
        if (margin < 0) g.inStarve++;
    }
    // Frames past `have` have not arrived. Their slots still hold the previous
    // lap, whose tags do not match, so they read as silence -- not as a copy
    // of the newest frame, which turned a late read into a stair-step.
    for (uint32_t f = 0; f < inFrames; f++) {
        uint64_t frame = inStartFrame + f;
        size_t slot = (size_t)(frame & RING_MASK);
        A8DJ_RingRead(g.capture + slot * A8DJ_CHANNELS, &g.captureSlots[slot],
                     frame, generation, outBuf + (size_t)f * A8DJ_CHANNELS, A8DJ_CHANNELS);
    }
}

/**
 * Stores playback frames at absolute positions for the OUT chain.
 *
 * Ignored while no session runs. Then publishes the write watermark
 * (lastWriteFrame/End/Frames) that SubmitOut uses to detect starvation.
 * HAL IO thread.
 *
 * @param inBuf        inFrames interleaved frames of A8DJ_CHANNELS.
 * @param inStartFrame Absolute position of the first frame.
 * @param inFrames     Number of frames.
 */
void A8DJ_UsbWritePlayback(const Float32 *inBuf, uint64_t inStartFrame, uint32_t inFrames)
{
    if (!inBuf || !g.playback || !g.playbackSlots || !g.running ||
        UINT64_MAX - inStartFrame < inFrames) return;
    uint64_t generation = g.clockSeed;
    for (uint32_t f = 0; f < inFrames; f++) {
        uint64_t frame = inStartFrame + f;
        size_t slot = (size_t)(frame & RING_MASK);
        A8DJ_RingWrite(g.playback + slot * A8DJ_CHANNELS, &g.playbackSlots[slot],
                      frame, generation, inBuf + (size_t)f * A8DJ_CHANNELS, A8DJ_CHANNELS);
    }
    // Publish the watermark only after all stores, never before filling data.
    g.lastWriteFrames = inFrames;
    g.lastWriteFrame = inStartFrame;
    g.lastWriteEnd = inStartFrame + inFrames;
}

#include "device_link_inc.h"
