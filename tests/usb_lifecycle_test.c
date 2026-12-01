/**
 * @file usb_lifecycle_test.c
 * @brief Unit tests for plugin/usb_engine.c with faked IOKit interfaces.
 *
 * Covers start/stop cancellation, MIDI and isochronous buffer ownership,
 * clock and ring buffer handling, resync and recovery, diagnostics, latency
 * config and presets, the idle EP1 link, control state restore and switch
 * debounce. `--probe` instead runs a registry-only device lookup.
 */
#include <assert.h>
#include <stdio.h>
// Keep status/config IO local to this test, not the installed driver's files.
static FILE *TestOpen(const char *path, const char *mode)
{ (void)path; (void)mode; return tmpfile(); }
static const char *lastStatusPath;
/** Status file opener: records the requested path and returns a temporary file. */
static FILE *TestStatusOpen(const char *path) { lastStatusPath = path; return tmpfile(); }
#define A8DJ_STATUS_OPEN TestStatusOpen
/** Event log opener: returns a temporary file. */
static FILE *TestLogOpen(const char *path, off_t max) { (void)path; (void)max; return tmpfile(); }
#define A8DJ_LOG_OPEN TestLogOpen
#define fopen TestOpen
#define A8DJ_STATE_PATH "/nonexistent/a8dj-test.state"
#define A8DJ_CONFIG_PATHS { "/nonexistent/a8dj-test.conf" }
#include <stdint.h>
// Tests that set testNow drive the clock; all others see 1 s pass per reading,
// so no state change of theirs looks like switch bounce.
static uint64_t testNow, freeClock;
#define A8DJ_NOW() (testNow ? testNow : (freeClock += MsToTicks(1000)))
#include "../plugin/usb_engine.c"
#undef fopen

/** Fake setup thread: waits until Start is cancelled, then reports failure. */
static void *DelayedSetup(void *unused)
{
    (void)unused;
    // Mimic a setup that finishes only after Start's timeout initiated Stop.
    for (;;) {
        pthread_mutex_lock(&g.startMutex);
        int cancelled = g.cancelStart;
        pthread_mutex_unlock(&g.startMutex);
        if (cancelled) break;
        usleep(100);
    }
    SignalStart(-1);
    return NULL;
}
static int reads, writes;
/** Fake ReadPipeAsync: counts posted reads, never completes them. */
static IOReturn FakeRead(void *self, UInt8 pipe, void *buf, UInt32 size,
                         IOAsyncCallback1 callback, void *refcon)
{
    (void)self; (void)pipe; (void)buf; (void)size; (void)callback; (void)refcon;
    reads++;
    return kIOReturnSuccess;
}
/** Fake WritePipeTO: counts writes. */
static IOReturn FakeWrite(void *self, UInt8 pipe, void *buf, UInt32 size, UInt32 a, UInt32 b)
{
    (void)self; (void)pipe; (void)buf; (void)size; (void)a; (void)b;
    writes++;
    return kIOReturnSuccess;
}
static _Atomic int senderEntered;
/** Thread that sends a note while the interface is being retired; the send must fail. */
static void *WaitingSender(void *unused)
{
    (void)unused;
    uint8_t note[] = { 0x90, 60, 100 };
    senderEntered = 1;
    assert(A8DJ_UsbMidiSend(note, sizeof(note)) == -1);
    return NULL;
}
/** One EP1 read in flight at a time, receive bounds, sends after retirement fail, quarantine blocks Start. */
static void TestMidiOwnership(void)
{
    IOUSBInterfaceInterface182 table = { .ReadPipeAsync = FakeRead, .WritePipeTO = FakeWrite };
    IOUSBInterfaceInterface182 *pointer = &table;
    g.intf = &pointer;
    g.running = 1;
    g.pipeBulkIn = 1; g.pipeBulkOut = 2;
    MidiRxPost(); MidiRxPost(); MidiRxPost();
    assert(reads == 1 && g.midiPosted);
    g.midiRx[0] = EP1_CMD_MIDI_READ;
    g.midiRx[2] = 1; g.midiRx[3] = 0x7f;
    MidiRxComplete(NULL, kIOReturnSuccess, (void *)(uintptr_t)4);
    assert(reads == 2 && g.midiPosted);
    uint8_t out[8];
    assert(A8DJ_UsbMidiReceive(out, -1) == 0);
    assert(A8DJ_UsbMidiReceive(NULL, 8) == 0);
    assert(A8DJ_UsbMidiReceive(out, 8) == 1 && out[0] == 0x7f);
    unsigned received = g.midiIn;
    MidiRxComplete(NULL, kIOReturnSuccess, (void *)(uintptr_t)513);
    assert(g.midiIn == received); // oversized completion never reads beyond buffer
    uint8_t note[] = { 0x90, 60, 100 };
    assert(A8DJ_UsbMidiSend(note, 3) == 0 && writes == 1);
    assert(A8DJ_UsbMidiSend(NULL, 3) == -1);
    pthread_mutex_lock(&g.ep1Mutex);
    pthread_t sender;
    assert(pthread_create(&sender, NULL, WaitingSender, NULL) == 0);
    while (!senderEntered) usleep(100);
    // Retire the interface while a sender is waiting to acquire its mutex.
    g.running = 0;
    g.intf = NULL;
    pthread_mutex_unlock(&g.ep1Mutex);
    pthread_join(sender, NULL);
    assert(writes == 1);
    MidiRxComplete(NULL, kIOReturnAborted, NULL);
    assert(!g.midiPosted && reads == 3);
    g.buffersQuarantined = 1;
    assert(A8DJ_UsbStart(48000) == -1 && A8DJ_UsbPollDevice() == 0);
    g.buffersQuarantined = 0;
}

static int isoReads, isoWrites;
/** Fake isochronous submit: counts input and output submissions. */
static IOReturn FakeIso(void *self, UInt8 pipe, void *buffer, UInt64 start, UInt32 frames,
                        IOUSBIsocFrame *list, IOAsyncCallback1 cb, void *refcon)
{
    (void)self; (void)pipe; (void)buffer; (void)start; (void)frames; (void)list; (void)cb;
    XferRef *ref = refcon;
    if (ref->isInput) isoReads++; else isoWrites++;
    return kIOReturnSuccess;
}
/** Busy slots are not resubmitted, the watchdog recovers idle slots, bad packet lengths stay bounded. */
static void TestIsoOwnership(void)
{
    IOUSBInterfaceInterface182 table = { .ReadIsochPipeAsync = FakeIso, .WriteIsochPipeAsync = FakeIso };
    IOUSBInterfaceInterface182 *pointer = &table;
    g.intf = &pointer;
    g.running = 1;
    g.rate = 48000;
    g.deviceFrames = 0;
    g.lastWriteEnd = 0;
    for (int i = 0; i < NBUF; i++) {
        g.inList[i] = calloc(XFER_UFRAMES_MAX, sizeof(IOUSBIsocFrame));
        g.outList[i] = calloc(XFER_UFRAMES_MAX, sizeof(IOUSBIsocFrame));
        g.inBuf[i] = calloc(XFER_UFRAMES_MAX, ISO_MAXPKT);
        g.outBuf[i] = calloc(XFER_UFRAMES_MAX, ISO_MAXPKT);
        assert(g.inList[i] && g.outList[i] && g.inBuf[i] && g.outBuf[i]);
        g.inRef[i] = (XferRef){i, 1, 0, 0, 0}; g.outRef[i] = (XferRef){i, 0, 0, 0, 0};
    }
    assert(SubmitIn(0) == 1 && SubmitIn(0) == 0 && isoReads == 1);
    assert(SubmitOut(0) == 1 && SubmitOut(0) == 0 && isoWrites == 1);
    g.midiPosted = 1; // watchdog must leave the existing MIDI read alone
    WatchdogFired(NULL, NULL); // recover inactive slots, including an absent direction
    assert(isoReads == NBUF && isoWrites == NBUF && g.inflight == 2 * NBUF);
    WatchdogFired(NULL, NULL);
    assert(isoReads == NBUF && isoWrites == NBUF);
    // The device must not make the decoder walk past the transfer's backing memory.
    g.inList[0][0].frActCount = UINT16_MAX;
    g.inList[0][0].frStatus = kIOReturnSuccess;
    XferComplete(&g.inRef[0], kIOReturnSuccess, NULL);
    // A corrupt packet still took a microframe of device time: 6 frames at 48 kHz.
    assert(g.frErrIn == 1 && g.deviceFrames == 6 && g.inLostFrames == 6);
    assert(g.inflight == 2 * NBUF); // completed slot was requeued exactly once
    g.running = 0;
    for (int i = 0; i < NBUF; i++) {
        XferComplete(&g.inRef[i], kIOReturnAborted, NULL);
        XferComplete(&g.outRef[i], kIOReturnAborted, NULL);
        free(g.inList[i]); free(g.outList[i]); free(g.inBuf[i]); free(g.outBuf[i]);
        g.inList[i] = g.outList[i] = NULL;
        g.inBuf[i] = g.outBuf[i] = NULL;
    }
    assert(g.inflight == 0 && g.midiPosted); // MIDI still owns its buffer
    XferComplete(&g.inRef[0], kIOReturnAborted, NULL); // duplicate callback ignored
    assert(g.inflight == 0);
    MidiRxComplete(NULL, kIOReturnAborted, NULL);
    assert(!g.midiPosted);
    g.intf = NULL;
}

static _Atomic int clockDone;
/** Thread that publishes 200000 clock points for the coherence check. */
static void *ClockWriter(void *unused)
{
    (void)unused;
    for (uint64_t frame = 1; frame <= 200000; frame++) PublishClock(frame, 100 + 10 * frame, 0);
    clockDone = 1;
    return NULL;
}
/** Wire encoding matches captured bytes, capture/playback ring bounds hold, clock reads stay coherent under concurrent writes. */
static void TestAudioAndClock(void)
{
    g.capture = calloc(RING_FRAMES * A8DJ_CHANNELS, sizeof(Float32));
    g.playback = calloc(RING_FRAMES * A8DJ_CHANNELS, sizeof(Float32));
    g.captureSlots = calloc(RING_FRAMES, sizeof(A8DJ_RingSlot));
    g.playbackSlots = calloc(RING_FRAMES, sizeof(A8DJ_RingSlot));
    assert(g.capture && g.playback && g.captureSlots && g.playbackSlots);
    for (size_t i = 0; i < RING_FRAMES; i++) {
        atomic_flag_clear(&g.captureSlots[i].busy);
        atomic_flag_clear(&g.playbackSlots[i].busy);
    }
    g.rate = 48000;
    g.running = 1;
    PublishClock(0, 100, 1);
    Float32 source[1][A8DJ_CHANNELS] = {{ NAN, INFINITY, -INFINITY, 1, -1, .5f, -.5f, 0 }};
    uint8_t wire[32];
    Float32 captured[1][A8DJ_CHANNELS] = {{1253632.0f / 8388607.0f, 578816.0f / 8388607.0f}};
    const uint8_t expected[32] = {
        1,3,5,7,8,0,0,0,0xd5,0,0,0,0,0,0,0,
        0,2,4,6,0x13,0,0,0,0x21,0,0,0,0,0,0,0
    };
    EncodeStream(wire, sizeof(wire), 0, captured);
    assert(!memcmp(wire, expected, sizeof(wire))); // actual production encoder vs captured bytes
    assert(A8DJ_UsbStart(NAN) == -1 && A8DJ_UsbStart(48000.5) == -1);
    assert(FrameDistance(0, UINT64_MAX) == -INT64_MAX);
    assert(FrameDistance(UINT64_MAX, 0) == INT64_MAX);
    EncodeStream(wire, sizeof(wire), 0, source);
    DecodeFrames(wire, 1, 0);
    PublishClock(1, 110, 0);
    Float32 output[A8DJ_CHANNELS];
    A8DJ_UsbReadCapture(output, 0, 1);
    assert(output[0] == 0 && output[1] == 0 && output[2] == 0);
    for (int c = 3; c < A8DJ_CHANNELS; c++) assert(fabsf(output[c] - source[0][c]) < 0.000001f);
    A8DJ_UsbWritePlayback(source[0], 50, 1);
    assert(g.lastWriteEnd == 51);
    assert(A8DJ_RingRead(g.playback + 50 * A8DJ_CHANNELS, &g.playbackSlots[50],
                         50, g.clockSeed, output, A8DJ_CHANNELS));
    assert(isnan(output[0])); // invalid samples become silence at wire encoding
    DecodeFrames(wire, 1, RING_FRAMES);
    PublishClock(RING_FRAMES + 1, 200, 0);
    A8DJ_UsbReadCapture(output, 0, 1);
    for (int c = 0; c < A8DJ_CHANNELS; c++) assert(output[c] == 0);
    g.running = 0;
    A8DJ_UsbReadCapture(output, RING_FRAMES, 1);
    for (int c = 0; c < A8DJ_CHANNELS; c++) assert(output[c] == 0);
    g.running = 1;
    PublishClock(0, 100, 1);
    A8DJ_UsbReadCapture(output, RING_FRAMES, 1);
    for (int c = 0; c < A8DJ_CHANNELS; c++) assert(output[c] == 0);
    A8DJ_UsbWritePlayback(source[0], UINT64_MAX, 1);
    assert(g.lastWriteEnd == 51);
    pthread_t writer;
    assert(pthread_create(&writer, NULL, ClockWriter, NULL) == 0);
    do {
        uint64_t frame, host, seed;
        if (A8DJ_UsbGetClock(&frame, &host, &seed)) {
            assert(host == 100 + 10 * frame);
            assert(seed == g.clockSeed + 1);
        }
    } while (!clockDone);
    pthread_join(writer, NULL);
    g.running = 0;
    free(g.capture); free(g.playback); free(g.captureSlots); free(g.playbackSlots);
    g.capture = g.playback = NULL;
    g.captureSlots = g.playbackSlots = NULL;
}

// Lost IN time must advance the clock, and a resync gap must be accounted
// before the transfer that follows it, on both directions.
static void TestLossAndGaps(void)
{
    IOUSBInterfaceInterface182 table = { .ReadIsochPipeAsync = FakeIso, .WriteIsochPipeAsync = FakeIso };
    IOUSBInterfaceInterface182 *pointer = &table;
    g.intf = &pointer;
    ResetSession();
    g.running = 1;
    g.rate = 44100;
    for (int i = 0; i < NBUF; i++) {
        g.inList[i] = calloc(XFER_UFRAMES_MAX, sizeof(IOUSBIsocFrame));
        g.outList[i] = calloc(XFER_UFRAMES_MAX, sizeof(IOUSBIsocFrame));
        g.inBuf[i] = calloc(XFER_UFRAMES_MAX, ISO_MAXPKT);
        g.outBuf[i] = calloc(XFER_UFRAMES_MAX, ISO_MAXPKT);
        g.inRef[i] = (XferRef){i, 1, 0, 0, 0}; g.outRef[i] = (XferRef){i, 0, 0, 0, 0};
    }
    // A whole failed transfer: XFER_UFRAMES microframes at 44.1 kHz, with
    // the fractional carry exact over many transfers. Only buffer 0 is in
    // play here, so keep the completion from also queueing the idle ones.
    int savedIn = gNbufIn;
    gNbufIn = 1;
    assert(SubmitIn(0) == 1);
    for (int k = 0; k < 80; k++) {                 // each completion requeues itself
        XferComplete(&g.inRef[0], kIOReturnNotResponding, NULL);
        assert(g.inRef[0].pending);
    }
    gNbufIn = savedIn;
    uint64_t expect = (uint64_t)(80.0 * XFER_UFRAMES * 44100.0 / 8000.0);
    assert(g.deviceFrames == expect || g.deviceFrames + 1 == expect);
    // A rearm after a 3 ms gap: IN carries it into the next completion,
    // OUT skips the frames that would have played in it.
    g.nextIn = g.nextOut = 1000;
    g.pendingInGapUframes += GapUframes(g.nextIn, 1003);
    g.pendingOutGapUframes += GapUframes(g.nextOut, 1003);
    assert(g.pendingInGapUframes == 24 && g.pendingOutGapUframes == 24);
    uint64_t before = g.deviceFrames;
    assert(SubmitIn(1) == 1 && g.inRef[1].gapUframes == 24 && g.pendingInGapUframes == 0);
    XferComplete(&g.inRef[1], kIOReturnSuccess, NULL); // all microframes empty
    assert(g.deviceFrames - before == 132 || g.deviceFrames - before == 133);
    uint64_t outBefore = g.outFrames;
    assert(SubmitOut(1) == 1 && g.pendingOutGapUframes == 0);
    assert(g.outFrames - outBefore == 132 + (uint64_t)(XFER_UFRAMES * 44100 / 8000) ||
           g.outFrames - outBefore == 133 + (uint64_t)(XFER_UFRAMES * 44100 / 8000) ||
           g.outFrames - outBefore == 132 + (uint64_t)(XFER_UFRAMES * 44100 / 8000) + 1);
    g.running = 0;
    for (int i = 0; i < NBUF; i++) {
        XferComplete(&g.inRef[i], kIOReturnAborted, NULL);
        XferComplete(&g.outRef[i], kIOReturnAborted, NULL);
        free(g.inList[i]); free(g.outList[i]); free(g.inBuf[i]); free(g.outBuf[i]);
        g.inList[i] = g.outList[i] = NULL;
        g.inBuf[i] = g.outBuf[i] = NULL;
    }
    g.intf = NULL;
    ResetSession();
}

// Scripted isochronous submissions: fail every call whose start frame is
// below isoMinFrame or above isoMaxFrame, and count calls.
static UInt64 isoMinFrame, isoMaxFrame = UINT64_MAX, busNow;
static int isoCalls;
static IOReturn ScriptedIso(void *self, UInt8 pipe, void *buffer, UInt64 start, UInt32 frames,
                            IOUSBIsocFrame *list, IOAsyncCallback1 cb, void *refcon)
{
    (void)self; (void)pipe; (void)buffer; (void)frames; (void)list; (void)cb; (void)refcon;
    isoCalls++;
    if (start > isoMaxFrame) return kIOReturnIsoTooNew;
    return start < isoMinFrame ? kIOReturnIsoTooOld : kIOReturnSuccess;
}
/** Fake GetBusFrameNumber: reports busNow. */
static IOReturn FakeBusFrame(void *self, UInt64 *frame, AbsoluteTime *at)
{
    (void)self;
    *frame = busNow;
    at->hi = 0; at->lo = 0;
    return kIOReturnSuccess;
}

// A submission that misses its frame goes out at the nearest frame the bus
// still accepts (gap 1 ms, not the old fixed 3 ms), and a buffer that could
// not go back at all is requeued by the next healthy completion instead of
// waiting for the watchdog.
static void TestResyncAndRecovery(void)
{
    IOUSBInterfaceInterface182 table = { .ReadIsochPipeAsync = ScriptedIso,
                                         .WriteIsochPipeAsync = ScriptedIso,
                                         .GetBusFrameNumber = FakeBusFrame };
    IOUSBInterfaceInterface182 *pointer = &table;
    g.intf = &pointer;
    ResetSession();
    g.running = 1;
    g.rate = 48000;
    int savedU = gUframes, savedN = gNbuf, savedIn = gNbufIn;
    gUframes = 8; gNbuf = 3; gNbufIn = 3;
    for (int i = 0; i < NBUF_MAX; i++) {
        g.inList[i] = calloc(XFER_UFRAMES_MAX, sizeof(IOUSBIsocFrame));
        g.outList[i] = calloc(XFER_UFRAMES_MAX, sizeof(IOUSBIsocFrame));
        g.inBuf[i] = calloc(XFER_UFRAMES_MAX, ISO_MAXPKT);
        g.outBuf[i] = calloc(XFER_UFRAMES_MAX, ISO_MAXPKT);
        g.inRef[i] = (XferRef){i, 1, 0, 0, 0}; g.outRef[i] = (XferRef){i, 0, 0, 0, 0};
    }
    // Planned frame 1001 with the bus at 1000, but the controller wants two
    // frames of notice: the retry lands on 1002, a 1 ms (8 microframe) gap.
    busNow = 1000; isoMinFrame = 1002;
    g.nextOut = 1001;
    assert(SubmitOut(0) == 1);
    assert(g.nextOut == 1003 && g.pendingOutGapUframes == 8 && g.resyncsOut == 1);
    g.nextIn = 1001;
    assert(SubmitIn(0) == 1);
    assert(g.nextIn == 1003 && g.inRef[0].gapUframes == 8 && g.resyncsIn == 1);

    // Nothing accepted: the buffer is retired and counted, never moved
    // earlier than planned.
    isoMinFrame = UINT64_MAX;
    unsigned fails = g.submitFails;
    assert(SubmitIn(1) == 0 && !g.inRef[1].pending && g.submitFails == fails + 1);
    assert(g.nextIn == 1003);

    // The next healthy completion brings the retired buffer back.
    isoMinFrame = 0; busNow = 1001;
    assert(!g.inRef[2].pending);
    XferComplete(&g.inRef[0], kIOReturnSuccess, NULL);
    assert(g.inRef[0].pending && g.inRef[1].pending && g.inRef[2].pending);
    assert(g.nextIn == 1006);

    // Same on the OUT side.
    isoMinFrame = UINT64_MAX;
    assert(SubmitOut(1) == 0 && !g.outRef[1].pending);
    isoMinFrame = 0;
    XferComplete(&g.outRef[0], kIOReturnSuccess, NULL);
    assert(g.outRef[0].pending && g.outRef[1].pending && g.outRef[2].pending);

    // Planned exactly at the bus frame: the retry goes to now+2.
    busNow = 2000; isoMinFrame = 2002;
    g.inRef[0].pending = 0; g.inflight--;
    g.nextIn = 2000;
    unsigned resyncs = g.resyncsIn;
    assert(SubmitIn(0) == 1 && g.nextIn == 2003 && g.inRef[0].gapUframes == 16 &&
           g.resyncsIn == resyncs + 1);

    // Planned a little ahead but refused: retired, not moved earlier.
    g.inRef[0].pending = 0; g.inflight--;
    g.nextIn = 2010; isoMinFrame = UINT64_MAX;
    assert(SubmitIn(0) == 0 && g.nextIn == 2010);
    // Planned far ahead (bus counter and timeline parted): restart from the
    // bus instead of leaving the direction dead.
    g.nextIn = 3000; isoMinFrame = 2004; isoMaxFrame = 2100;
    assert(SubmitIn(0) == 1 && g.nextIn == 2005 && g.inRef[0].gapUframes == 0);
    isoMaxFrame = UINT64_MAX;

    g.running = 0;
    for (int i = 0; i < NBUF_MAX; i++) {
        if (g.inRef[i].pending) XferComplete(&g.inRef[i], kIOReturnAborted, NULL);
        if (g.outRef[i].pending) XferComplete(&g.outRef[i], kIOReturnAborted, NULL);
        free(g.inList[i]); free(g.outList[i]); free(g.inBuf[i]); free(g.outBuf[i]);
        g.inList[i] = g.outList[i] = NULL;
        g.inBuf[i] = g.outBuf[i] = NULL;
    }
    gUframes = savedU; gNbuf = savedN; gNbufIn = savedIn;
    g.intf = NULL;
    ResetSession();
}

// The clock filter must recover a straight line from jittered arrivals,
// including a device crystal 50 ppm off nominal.
static void TestClockFilter(void)
{
    ResetSession();
    g.rate = 48000;
    double tpf = TicksPerSecond() / 48000.0 * (1.0 + 50e-6);
    double ticksPerUs = TicksPerSecond() / 1e6;
    uint32_t rng = 12345;
    double worst = 0;
    for (int k = 1; k <= 5000; k++) {             // 10 s of 2 ms transfers
        uint64_t pos = (uint64_t)k * 96;
        rng = rng * 1664525u + 1013904223u;
        double jitter = ((double)(rng >> 8) / (double)(1u << 24)) * 1000.0 * ticksPerUs; // 0..1 ms late
        double truth = 1e9 + (double)pos * tpf;
        uint64_t host = ClockObserve(pos, truth + jitter);
        if (k > 2500) {
            double err = fabs((double)host - (truth + 500.0 * ticksPerUs)) / ticksPerUs;
            if (err > worst) worst = err;
        }
    }
    // Raw arrivals wander over 1000 us; the filtered line stays within a
    // small fraction of that around their mean.
    assert(worst < 150.0);
    assert(fabs(g.dllTicksPerFrame / tpf - 1.0) < 20e-6);
    // A multi-second stall restarts the filter instead of slewing.
    uint64_t pos = 5001 * 96;
    ClockObserve(pos, 1e9 + (double)pos * tpf + 5e5 * ticksPerUs);
    assert(g.clockResets == 1);
    ResetSession();
}

// Reading past the newest frame gives silence, never a held copy of it.
static void TestCaptureBeyondHave(void)
{
    g.capture = calloc(RING_FRAMES * A8DJ_CHANNELS, sizeof(Float32));
    g.captureSlots = calloc(RING_FRAMES, sizeof(A8DJ_RingSlot));
    for (size_t i = 0; i < RING_FRAMES; i++) atomic_flag_clear(&g.captureSlots[i].busy);
    g.rate = 48000;
    g.running = 1;
    PublishClock(0, 100, 1);
    uint8_t wire[32 * 4];
    Float32 src[5][A8DJ_CHANNELS];
    for (int j = 0; j < 5; j++) for (int c = 0; c < A8DJ_CHANNELS; c++) src[j][c] = .25f;
    EncodeStream(wire, sizeof(wire), 0, src);
    DecodeFrames(wire, 4, 0);
    PublishClock(4, 200, 0);
    Float32 out[8][A8DJ_CHANNELS];
    A8DJ_UsbReadCapture(&out[0][0], 0, 8);
    for (int f = 0; f < 4; f++) assert(out[f][3] == .25f);
    for (int f = 4; f < 8; f++) for (int c = 0; c < A8DJ_CHANNELS; c++) assert(out[f][c] == 0);
    g.running = 0;
    free(g.capture); free(g.captureSlots);
    g.capture = NULL; g.captureSlots = NULL;
}

// Output conversion is bit-exact for 24-bit sources and clips cleanly.
static void TestConversion(void)
{
    for (int32_t v = -8388608; v <= 8388607; v += 4099)
        assert(A8DJ_FloatToS24(A8DJ_S24ToFloat(v)) == v);
    assert(A8DJ_FloatToS24(A8DJ_S24ToFloat(8388607)) == 8388607);
    assert(A8DJ_FloatToS24(2.0f) == 8388607 && A8DJ_FloatToS24(-2.0f) == -8388608);
    assert(A8DJ_FloatToS24(NAN) == 0 && A8DJ_FloatToS24(INFINITY) == 0);
}

// Diagnostics: resyncs are split by direction, the event ring reaches the
// log with its details, and per-second windows reset after each look.
static void TestDiagnostics(void)
{
    ResetSession();
    g.rate = 48000;
    g.sessionHost = mach_absolute_time();
    FILE *log = tmpfile();
    assert(log);
    CounterSnapshot prev = TakeSnapshot();
    MonitorTick(log, &prev);                       // quiet second: nothing logged
    assert(ftell(log) == 0);

    g.resyncsIn++;
    PushEvent(EV_RESYNC_IN, 3, 56, 0);
    PushEvent(EV_CLOCK_SPIKE, 960, 0, 0);
    AtomicMaxLong(&g.clockErrWinUs, 960);
    AtomicMaxInt(&g.cbLateWinMs, 5);
    AtomicMinLong(&g.inMarginWin, -50);
    g.inStarve++;
    MonitorTick(log, &prev);
    assert(gSecClockErrUs == 960 && gSecCbLateMs == 5 && gSecInMargin == -50);
    assert(g.clockErrWinUs == 0 && g.cbLateWinMs == 0 && g.inMarginWin == (1L << 30));

    char text[4096] = {0};
    rewind(log);
    fread(text, 1, sizeof(text) - 1, log);
    assert(strstr(text, "resync IN : 3 ms past the planned frame  gap 7.000 ms"));
    assert(strstr(text, "clock error +960 us"));
    assert(strstr(text, "resync IN+1 OUT+0"));
    assert(strstr(text, "capture starve+1 (min margin -50)"));
    assert(strstr(text, "max completion delay 5 ms"));

    // More events than the ring holds: the overflow is reported, not replayed.
    for (int i = 0; i < 70; i++) PushEvent(EV_RESYNC_OUT, 1, 8, 0);
    long before = ftell(log);
    MonitorTick(log, &prev);
    memset(text, 0, sizeof(text));
    fseek(log, before, SEEK_SET);
    fread(text, 1, sizeof(text) - 1, log);
    assert(strstr(text, "6 events lost"));
    fclose(log);
    ResetSession();
}

// Margins are signed both ways; idle output is not a starve.
static void TestMargins(void)
{
    ResetSession();
    g.rate = 48000;
    g.capture = calloc(RING_FRAMES * A8DJ_CHANNELS, sizeof(Float32));
    g.captureSlots = calloc(RING_FRAMES, sizeof(A8DJ_RingSlot));
    for (size_t i = 0; i < RING_FRAMES; i++) atomic_flag_clear(&g.captureSlots[i].busy);
    g.running = 1;
    PublishClock(48100, 100, 1);
    Float32 out[10][A8DJ_CHANNELS];
    A8DJ_UsbReadCapture(&out[0][0], 48150, 10);    // starts 50 past the newest frame
    assert(g.inStarve == 1 && g.inMarginMin == -60 && g.inMarginWin == -60);
    A8DJ_UsbReadCapture(&out[0][0], 48000, 10);
    assert(g.inStarve == 1 && g.inMarginMin == -60);
    g.running = 0;
    free(g.capture); free(g.captureSlots);
    g.capture = NULL; g.captureSlots = NULL;

    // A short run that ends with CoreAudio writing again is a real starve.
    g.lastWriteFrames = 512;                       // idle after 2*512 + 480 behind
    CountOutputMargin(100, 1);
    CountOutputMargin(-5, 0); CountOutputMargin(-20, 0); CountOutputMargin(-30, 0);
    assert(g.outStarve == 0);                      // held until classified
    CountOutputMargin(50, 1);
    assert(g.outStarve == 3 && g.outMarginMin == -30 && !g.outIdle);
    // A run that falls behind further than any writer would is idle output.
    unsigned head = g.evHead;
    CountOutputMargin(-10, 0); CountOutputMargin(-800, 0); CountOutputMargin(-1600, 0);
    assert(g.outIdle && g.outIdleEvents == 1 && g.outStarve == 3);
    CountOutputMargin(-200000, 0);
    assert(g.outStarve == 3 && g.outMarginMin == -30);
    g.outFrames = 48000; g.outIdleStart = 24000;
    CountOutputMargin(400, 1);
    assert(!g.outIdle && g.outStarve == 3 && g.outMarginMin == -30);
    assert(g.evHead == head + 2);
    assert(g.events[head % EVENT_RING].kind == EV_OUT_IDLE && g.events[head % EVENT_RING].a == 2);
    assert(g.events[(head + 1) % EVENT_RING].kind == EV_OUT_RESUME &&
           g.events[(head + 1) % EVENT_RING].a == 500);
    ResetSession();
}


static uint8_t lastWrite[64];
static UInt32 lastWriteLen;
static int linkWrites, aborts, closes;
/** Fake WritePipeTO: counts link writes and keeps a copy of the last one. */
static IOReturn RecordWrite(void *self, UInt8 pipe, void *buf, UInt32 size, UInt32 a, UInt32 b)
{
    (void)self; (void)pipe; (void)a; (void)b;
    linkWrites++;
    lastWriteLen = size < sizeof(lastWrite) ? size : sizeof(lastWrite);
    memcpy(lastWrite, buf, lastWriteLen);
    return kIOReturnSuccess;
}
/** Fake AbortPipe: counts aborts and marks the EP1 read as completed. */
static IOReturn CountAbort(void *self, UInt8 pipe)
{
    (void)self; (void)pipe;
    aborts++;
    g.midiPosted = 0;           // the aborted read completes
    return kIOReturnSuccess;
}
/** Fake SetAlternateInterface, USBInterfaceClose (counts closes) and Release. */
static IOReturn FakeAlt(void *self, UInt8 alt) { (void)self; (void)alt; return kIOReturnSuccess; }
static IOReturn FakeClose(void *self) { (void)self; closes++; return kIOReturnSuccess; }
static ULONG FakeRelease(void *self) { (void)self; return 0; }
static IOUSBInterfaceInterface182 linkTable = {
    .ReadPipeAsync = FakeRead, .WritePipeTO = RecordWrite, .AbortPipe = CountAbort,
    .SetAlternateInterface = FakeAlt, .USBInterfaceClose = FakeClose, .Release = FakeRelease,
};
static IOUSBInterfaceInterface182 *linkPointer = &linkTable;

// A link without a streaming session: interface open, EP1 read posted.
static void FakeLinkUp(void)
{
    g.intf = &linkPointer;
    g.running = 0;
    g.linkUp = 1;
    g.pipeBulkIn = 1; g.pipeBulkOut = 2;
    g.midiPosted = 0;
    MidiRxPost();
}

/** MIDI works in both directions over the idle link without a streaming session. */
static void TestMidiWithoutStreaming(void)
{
    int before = reads;
    FakeLinkUp();
    assert(reads == before + 1 && g.midiPosted);
    uint8_t note[] = { 0x90, 60, 100 };
    assert(A8DJ_UsbMidiSend(note, sizeof(note)) == 0);
    assert(lastWrite[0] == EP1_CMD_MIDI_WRITE && lastWrite[3] == 0x90);
    // Device -> host bytes reach the ring without a stream.
    g.midiRx[0] = EP1_CMD_MIDI_READ; g.midiRx[1] = 0; g.midiRx[2] = 1; g.midiRx[3] = 0x42;
    MidiRxComplete(NULL, kIOReturnSuccess, (void *)(uintptr_t)4);
    uint8_t out[8];
    assert(A8DJ_UsbMidiReceive(out, sizeof(out)) == 1 && out[0] == 0x42);
    assert(g.midiPosted);
    assert(A8DJ_UsbLinkActive());
}

/** A READ_IO reply updates the control state (not the MIDI ring) and bumps the generation only on change. */
static void TestReadIoDispatch(void)
{
    FakeLinkUp();
    unsigned gen = A8DJ_UsbControlGeneration();
    const uint8_t reply[] = { EP1_CMD_READ_IO, 2, 2, 3, 1, 2, 0 };
    memcpy(g.midiRx, reply, sizeof(reply));
    MidiRxComplete(NULL, kIOReturnSuccess, (void *)(uintptr_t)sizeof(reply));
    uint8_t out[8];
    assert(A8DJ_UsbMidiReceive(out, sizeof(out)) == 0);   // not MIDI
    A8DJ_Control c;
    assert(A8DJ_UsbControlGet(&c) == 0);
    assert(c.mode == A8DJ_MODE_PHONO && c.liftVinyl && !c.liftPhono && !c.lock);
    assert(A8DJ_UsbControlGeneration() == gen + 1);
    memcpy(g.midiRx, reply, sizeof(reply));
    MidiRxComplete(NULL, kIOReturnSuccess, (void *)(uintptr_t)sizeof(reply));
    assert(A8DJ_UsbControlGeneration() == gen + 1);       // unchanged state, no bump
    uint8_t raw[A8DJ_CONTROL_BYTES];
    assert(A8DJ_UsbControlGetRaw(raw) == 0 && raw[0] == 2 && raw[3] == 1);
}

/** A control set sends one WRITE_IO with the encoded state; invalid modes and a missing link are refused. */
static void TestControlSetWrites(void)
{
    FakeLinkUp();
    int before = linkWrites;
    assert(A8DJ_UsbControlSet((A8DJ_Control){ .mode = 1, .liftCdLine = true }) == 0);
    assert(linkWrites == before + 1 && lastWriteLen == 7);
    const uint8_t want[] = { EP1_CMD_WRITE_IO, 1, 2, 3, 0x02, 2, 0x00 };
    assert(memcmp(lastWrite, want, sizeof(want)) == 0);
    A8DJ_Control c;
    assert(A8DJ_UsbControlGet(&c) == 0 && c.mode == 1 && c.liftCdLine);
    assert(A8DJ_UsbControlSet((A8DJ_Control){ .mode = 5 }) == -1);
    assert(linkWrites == before + 1);
    g.linkUp = 0; g.running = 0;
    assert(A8DJ_UsbControlSet((A8DJ_Control){ .mode = 0 }) == -1);   // no link
}

/** A saved state is written once on restore; without one the device's state is kept and remembered. */
static void TestControlRestore(void)
{
    // A saved state from an earlier connection is written once to the device.
    FakeLinkUp();
    g.ctlSaved = (A8DJ_Control){ .mode = 0, .liftVinyl = true };
    g.ctlHaveSaved = 1;
    g.ctlRestorePending = 1;
    const uint8_t reply[] = { EP1_CMD_READ_IO, 2, 2, 3, 4, 2, 0 };
    memcpy(g.midiRx, reply, sizeof(reply));
    MidiRxComplete(NULL, kIOReturnSuccess, (void *)(uintptr_t)sizeof(reply));
    int before = linkWrites;
    A8DJ_UsbControlPoll();
    // One WRITE_IO with the saved mode, then the poll's READ_IO.
    assert(linkWrites == before + 2);
    assert(!g.ctlRestorePending);
    A8DJ_Control c;
    assert(A8DJ_UsbControlGet(&c) == 0 && c.mode == 0 && c.liftVinyl);
    // Without a saved state nothing is forced: the device's state is kept.
    g.ctlHaveSaved = 0;
    g.ctlRestorePending = 1;
    memcpy(g.midiRx, reply, sizeof(reply));
    MidiRxComplete(NULL, kIOReturnSuccess, (void *)(uintptr_t)sizeof(reply));
    before = linkWrites;
    A8DJ_UsbControlPoll();
    assert(linkWrites == before + 1 && lastWrite[0] == EP1_CMD_READ_IO);
    assert(g.ctlHaveSaved && g.ctlSaved.mode == A8DJ_MODE_PHONO);   // remembered for next time
}

/** LinkDown aborts the read, closes the interface and stops MIDI sends. */
static void TestLinkHandover(void)
{
    FakeLinkUp();
    int closesBefore = closes;
    A8DJ_UsbLinkDown();
    assert(!g.linkUp && g.intf == NULL && aborts >= 1 && closes == closesBefore + 1);
    uint8_t note[] = { 0x90, 60, 100 };
    assert(A8DJ_UsbMidiSend(note, sizeof(note)) == -1);
    assert(!A8DJ_UsbLinkActive());
}

/** LinkDown with nothing up returns at once; LinkUp is refused while buffers are quarantined. */
static void TestLinkDownWithoutDevice(void)
{
    A8DJ_UsbLinkDown();                    // nothing up: returns at once
    assert(!g.linkUp && !g.linkValid);
    // LinkUp is not called here: it would open real hardware if attached.
    g.buffersQuarantined = 1;
    A8DJ_UsbLinkUp();                      // refused before touching USB
    assert(!g.linkUp && !g.linkValid && g.intf == NULL);
    g.buffersQuarantined = 0;
}

/** A8DJ_UsbGetStats reports the counters, link state and the low profile defaults. */
static void TestStats(void)
{
    LoadConfig();
    g.resyncsIn = 5; g.outStarve = 2; g.clockErrMaxUs = 40; g.midiLost = 1;
    g.running = 0; g.linkUp = 1;
    A8DJ_Stats st;
    A8DJ_UsbGetStats(&st);
    assert(!st.streaming && st.midi && st.resyncsIn == 5 && st.outStarve == 2);
    assert(st.clockErrMaxUs == 40 && st.midiLost == 1);
    assert(st.uframes == 8 && st.nbuf == 4 && st.inMarginUs == -1 && st.hwLatencyOutUs == 0);   // low
    g.linkUp = 0; g.resyncsIn = 0; g.outStarve = 0; g.clockErrMaxUs = 0; g.midiLost = 0;
}

/** Fake AbortPipe whose aborted read never completes. */
static IOReturn StuckAbort(void *self, UInt8 pipe) { (void)self; (void)pipe; aborts++; return kIOReturnSuccess; }
/** Fake AbortPipe that completes the aborted read synchronously. */
static IOReturn CompletingAbort(void *self, UInt8 pipe)
{
    (void)self; (void)pipe;
    aborts++;
    MidiRxComplete(NULL, kIOReturnAborted, NULL);   // on the link thread, like IOKit
    return kIOReturnSuccess;
}

// The link thread owns the reader: LinkDown must return even if the aborted
// read never completes (it quarantines instead of hanging under gIOMutex).
static void TestLinkThreadTeardown(void)
{
    alarm(10);                                       // a hang fails the test
    IOUSBInterfaceInterface182 table = linkTable;
    IOUSBInterfaceInterface182 *pointer = &table;
    CFRunLoopSourceContext ctx = { 0 };
    for (int stuck = 1; stuck >= 0; stuck--) {
        table.AbortPipe = stuck ? StuckAbort : CompletingAbort;
        g.intf = &pointer;
        g.running = 0; g.midiPosted = 0; g.buffersQuarantined = 0;
        g.pipeBulkIn = 1; g.pipeBulkOut = 2;
        int readsBefore = reads;
        assert(LinkStart(CFRunLoopSourceCreate(NULL, 0, &ctx)) == 0);
        assert(g.linkUp && g.linkValid && g.midiPosted && reads == readsBefore + 1);
        A8DJ_UsbLinkDown();
        assert(!g.linkUp && !g.linkValid && g.intf == NULL);
        assert(g.buffersQuarantined == stuck);
    }
    g.buffersQuarantined = 0; g.midiPosted = 0;
    alarm(0);
}

// Only a new connection restores the saved state; a re-link after an audio
// session must not undo the next front-panel switch press.
static void TestRestoreOnlyOnArrival(void)
{
    FakeLinkUp();
    g.presentID = 7;
    g.ctlRestoredFor = 7;
    g.ctlRestorePending = 0;
    g.ctlSaved = (A8DJ_Control){ .mode = 0, .liftVinyl = true };
    g.ctlHaveSaved = 1;
    const uint8_t before0[A8DJ_CONTROL_BYTES] = { 0, 2, 3, 1, 2, 0 };   // device on TC vinyl
    g.ctlPacked = PackControl(before0);
    g.ctlKnown = 1;
    g.ctlSeenGen = g.ctlGen;
    const uint8_t pressed[] = { EP1_CMD_READ_IO, 2, 2, 3, 4, 2, 0 };
    memcpy(g.midiRx, pressed, sizeof(pressed));
    MidiRxComplete(NULL, kIOReturnSuccess, (void *)(uintptr_t)sizeof(pressed));
    int before = linkWrites;
    A8DJ_UsbControlPoll();
    assert(linkWrites == before + 1 && lastWrite[0] == EP1_CMD_READ_IO);   // no WRITE_IO
    assert(g.ctlSaved.mode == A8DJ_MODE_PHONO);                          // press remembered
    // A new connection arms the restore; the first reply counts even if unchanged.
    g.ctlSaved = (A8DJ_Control){ .mode = 0, .liftVinyl = true };
    SetPresent(8);
    A8DJ_UsbControlPoll();
    assert(g.ctlRestorePending && !g.ctlKnown);
    memcpy(g.midiRx, pressed, sizeof(pressed));
    MidiRxComplete(NULL, kIOReturnSuccess, (void *)(uintptr_t)sizeof(pressed));
    before = linkWrites;
    A8DJ_UsbControlPoll();
    assert(linkWrites == before + 2 && !g.ctlRestorePending);           // WRITE_IO + READ_IO
    A8DJ_Control c;
    assert(A8DJ_UsbControlGet(&c) == 0 && c.mode == 0);
}

// Linux's defaults for the unnamed bytes are written on arrival even when no
// state was saved.
static void TestArrivalWritesDefaults(void)
{
    FakeLinkUp();
    g.ctlHaveSaved = 0;
    SetPresent(9);
    A8DJ_UsbControlPoll();
    const uint8_t reply[] = { EP1_CMD_READ_IO, 1, 0, 0, 2, 0, 0 };
    memcpy(g.midiRx, reply, sizeof(reply));
    MidiRxComplete(NULL, kIOReturnSuccess, (void *)(uintptr_t)sizeof(reply));
    int before = linkWrites;
    A8DJ_UsbControlPoll();
    assert(linkWrites == before + 2);
    // Last write is the poll's READ_IO; check the stored state instead.
    uint8_t raw[A8DJ_CONTROL_BYTES];
    assert(A8DJ_UsbControlGetRaw(raw) == 0 && raw[0] == 1 && raw[1] == 2 && raw[2] == 3 && raw[4] == 2);
}

// The device answers only the first READ_IO of a connection. If that answer
// lands before the presence tick arms the restore, it must not be thrown away.
static void TestFirstReplyBeforeRestoreArms(void)
{
    FakeLinkUp();
    g.ctlHaveSaved = 0;
    SetPresent(10);                                   // replug detected, link not polled yet
    assert(!g.ctlKnown);
    const uint8_t reply[] = { EP1_CMD_READ_IO, 2, 2, 3, 4, 2, 0 };
    memcpy(g.midiRx, reply, sizeof(reply));
    MidiRxComplete(NULL, kIOReturnSuccess, (void *)(uintptr_t)sizeof(reply));
    A8DJ_UsbControlPoll();                            // arms the restore for ID 10
    A8DJ_Control c;
    assert(A8DJ_UsbControlGet(&c) == 0 && c.mode == A8DJ_MODE_PHONO);
    assert(!g.ctlRestorePending);                     // evaluated from that first reply
}

// The presence thread never posts the EP1 read; only the link thread does.
static void TestPollDoesNotPostReader(void)
{
    FakeLinkUp();
    g.midiPosted = 0;
    int before = reads;
    A8DJ_UsbControlPoll();
    assert(reads == before);
}

/** Saving the control state goes through the status file opener with A8DJ_STATE_PATH. */
static void TestStateFileIsOpenedSafely(void)
{
    FakeLinkUp();
    lastStatusPath = NULL;
    assert(A8DJ_UsbControlSet((A8DJ_Control){ .mode = 2, .liftPhono = true }) == 0);
    assert(lastStatusPath && strcmp(lastStatusPath, A8DJ_STATE_PATH) == 0);
}

/** Failed link attempts back off with growing delays capped at 30 s; success resets it. */
static void TestLinkBackoff(void)
{
    g.linkRetryAt = 0; g.linkBackoff = 0;
    assert(LinkMayTry(100.0));
    LinkFailed(100.0);
    assert(!LinkMayTry(101.0) && LinkMayTry(102.1));
    LinkFailed(102.1);
    assert(!LinkMayTry(105.0) && LinkMayTry(106.2));
    for (int i = 0; i < 10; i++) LinkFailed(200.0);
    assert(LinkMayTry(230.1));                       // capped at 30 s
    LinkSucceeded();
    assert(LinkMayTry(0.0));
}

// Driver and app must read the config the same way: indented comments are
// comments, and only a real "preset=" key selects a preset.
static void TestConfigComments(void)
{
    LoadConfig();                                    // low
    ApplyPreset("  # preset=safe\n");
    ApplyPreset("notpreset=safe\n");
    ApplyPreset("preset=safest\n");
    assert(gUframes == 8 && gNbuf == 4 && gInMarginUs == -1);
    ApplyKey("\t# nbuf=6\n");
    assert(gNbuf == 4);
    ApplyPreset("  preset = low\n");
    assert(gUframes == 8 && gNbuf == 4 && gInMarginUs == -1);
    LoadConfig();
}

// Alt setting 0 has only EP1: enough for the idle link, not for streaming.
static void TestPipesPerAltSetting(void)
{
    g.pipeBulkIn = 1; g.pipeBulkOut = 2; g.pipeIsoIn = 0; g.pipeIsoOut = 0;
    assert(PipesReady(0) && !PipesReady(1));
    g.pipeIsoIn = 3; g.pipeIsoOut = 4;
    assert(PipesReady(1));
    g.pipeBulkIn = 0;
    assert(!PipesReady(0) && !PipesReady(1));
    g.pipeBulkIn = g.pipeBulkOut = g.pipeIsoIn = g.pipeIsoOut = 0;
    g.linkAlt = 0; g.linkUp = 1;
    A8DJ_Stats st;
    A8DJ_UsbGetStats(&st);
    assert(st.linkAlt == 0);
    g.linkUp = 0;
    A8DJ_UsbGetStats(&st);
    assert(st.linkAlt == -1);                        // no idle link
}

// Diagnostics for the EP1 path, and a config override for the idle alt setting.
static void TestEp1Diagnostics(void)
{
    FakeLinkUp();
    unsigned pkts = g.midiPkts;
    const uint8_t reply[] = { EP1_CMD_READ_IO, 0, 2, 3, 1, 2, 0 };
    memcpy(g.midiRx, reply, sizeof(reply));
    MidiRxComplete(NULL, kIOReturnSuccess, (void *)(uintptr_t)sizeof(reply));
    MidiRxComplete(NULL, kIOReturnNotResponding, NULL);
    A8DJ_Stats st;
    A8DJ_UsbGetStats(&st);
    assert(st.ep1Packets == pkts + 1 && st.ep1LastCmd == EP1_CMD_READ_IO);
    assert(st.ep1LastResult == (int)kIOReturnNotResponding);
    // Every reported state change counts, so a bouncing switch shows up as >1.
    unsigned changes = st.ctlChanges;
    gLastPollSent = 0;                               // no READ_IO poll sent yet on this link
    const uint8_t next[] = { EP1_CMD_READ_IO, 1, 2, 3, 2, 2, 0 };
    memcpy(g.midiRx, next, sizeof(next));
    MidiRxComplete(NULL, kIOReturnSuccess, (void *)(uintptr_t)sizeof(next));
    MidiRxComplete(NULL, kIOReturnSuccess, (void *)(uintptr_t)sizeof(next));   // unchanged
    A8DJ_UsbGetStats(&st);
    assert(st.ctlChanges == changes + 1);
    // The history keeps each device report with its age and raw bytes.
    char history[1024];
    A8DJ_UsbControlHistory(history, sizeof(history));
    assert(strstr(history, "01 02 03 02 02 00") && strstr(history, "00 02 03 01 02 00"));
    // A report before the first poll has no poll distance, not a huge number.
    assert(strstr(history, "poll+- 01 02 03 02 02 00"));
    LoadConfig();
    assert(gLinkAltKey == -1);
    ApplyKey("link_alt=1\n");
    assert(gLinkAltKey == 1);
    ApplyKey("link_alt=7\n");
    assert(gLinkAltKey == 1);                        // out of range ignored
    LoadConfig();
}

// Answers GET_DEVICE_INFO once per write; the drain before it sees nothing.
static int infoPending;
static IOReturn InfoRead(void *self, UInt8 pipe, void *buf, UInt32 *size, UInt32 a, UInt32 b)
{
    (void)self; (void)pipe; (void)a; (void)b;
    if (!infoPending) return kIOReturnTimeout;
    infoPending = 0;
    const uint8_t reply[] = { EP1_CMD_GET_DEVICE_INFO, 24, 0 };
    memcpy(buf, reply, sizeof(reply));
    *size = sizeof(reply);
    return kIOReturnSuccess;
}
/** Fake WritePipeTO: arms InfoRead() on GET_DEVICE_INFO and records the write. */
static IOReturn InfoWrite(void *self, UInt8 pipe, void *buf, UInt32 size, UInt32 a, UInt32 b)
{
    if (((uint8_t *)buf)[0] == EP1_CMD_GET_DEVICE_INFO) infoPending = 1;
    return RecordWrite(self, pipe, buf, size, a, b);
}

// After device info the device must be told to push messages (AUTO_MSG), or
// it never answers READ_IO and never forwards MIDI input (OpenA8DJ does this).
static void TestHandshakeEnablesAutoMessages(void)
{
    IOUSBInterfaceInterface182 table = { .ReadPipeTO = InfoRead, .WritePipeTO = InfoWrite };
    IOUSBInterfaceInterface182 *pointer = &table;
    g.intf = &pointer;
    g.pipeBulkIn = 1; g.pipeBulkOut = 2;
    g.fwVersion = 0;
    assert(Handshake() == 0);
    assert(g.fwVersion == 24);
    const uint8_t want[] = { EP1_CMD_AUTO_MSG, 1, 0, 0 };
    assert(lastWriteLen == sizeof(want) && memcmp(lastWrite, want, sizeof(want)) == 0);
    g.intf = NULL;
}

// The device reports the switch's mode at time ms (link idle, so fixes go out at once).
static uint64_t switchBase;   // test times count from here, past the free clock
static void SwitchReport(uint8_t mode, uint64_t ms)
{
    testNow = switchBase + MsToTicks(ms);
    const uint8_t reply[] = { EP1_CMD_READ_IO, mode, 2, 3, 3, 2, 0 };
    memcpy(g.midiRx, reply, sizeof(reply));
    MidiRxComplete(NULL, kIOReturnSuccess, (void *)(uintptr_t)sizeof(reply));
}

// The firmware counts contact bounce and a ~260 ms repeat as extra presses.
// The first step after 400 ms of quiet wins; anything inside the window is undone.
static void TestSwitchDebounce(void)
{
    switchBase = freeClock + MsToTicks(60000);
    FakeLinkUp();
    SwitchReport(0, 10000);
    int before = linkWrites;
    SwitchReport(1, 11000);                          // a real press
    assert(linkWrites == before);
    SwitchReport(2, 11002);                          // bounce 2 ms later
    assert(linkWrites == before + 1 && lastWrite[0] == EP1_CMD_WRITE_IO && lastWrite[1] == 1);
    A8DJ_Control c;
    assert(A8DJ_UsbControlGet(&c) == 0 && c.mode == 1);
    SwitchReport(2, 11260);                          // repeat: still inside the extended window
    assert(linkWrites == before + 2 && lastWrite[1] == 1);
    SwitchReport(0, 11600);                          // 340 ms after the last change: still bounce
    assert(linkWrites == before + 3 && lastWrite[1] == 1);
    SwitchReport(1, 11601);                          // bounce returns to the accepted mode itself
    assert(linkWrites == before + 3);
    SwitchReport(2, 12100);                          // 499 ms of quiet: the next real press
    assert(linkWrites == before + 3);
    assert(A8DJ_UsbControlGet(&c) == 0 && c.mode == 2);
    testNow = 0;
}

// Other programs holding the device (Chrome via WebUSB, UA Connect) delay its
// isochronous transfers; the status names them so the app can warn.
static void TestForeignClients(void)
{
    char name[64];
    assert(ForeignClientName("pid 1459, Google Chrome", 999, name, sizeof(name)) && !strcmp(name, "Google Chrome"));
    assert(!ForeignClientName("pid 999, com.apple.audio.", 999, name, sizeof(name)));   // ourselves
    assert(!ForeignClientName("garbage", 999, name, sizeof(name)));
    char list[128] = "";
    ForeignAdd(list, sizeof(list), "Google Chrome");
    ForeignAdd(list, sizeof(list), "UA Connect");
    ForeignAdd(list, sizeof(list), "Google Chrome");                                     // listed once
    assert(!strcmp(list, "Google Chrome, UA Connect"));
    // A name found one character into the list must not read before the buffer
    // (ASan in tests/sanitize.sh catches the out-of-bounds read).
    char tight[8] = "XY";
    ForeignAdd(tight, sizeof(tight), "Y");
    assert(!strcmp(tight, "XY, Y"));
    SetForeignClients(list);
    A8DJ_Stats st;
    A8DJ_UsbGetStats(&st);
    assert(!strcmp(st.foreignClients, "Google Chrome, UA Connect"));
    SetForeignClients("");
}

/** The USB serial number reaches the stats without the device's trailing padding. */
static void TestSerialNumber(void)
{
    SetSerial("SN-KT9FS65MTQ   ");
    A8DJ_Stats st;
    A8DJ_UsbGetStats(&st);
    assert(!strcmp(st.serial, "SN-KT9FS65MTQ"));
    char name[A8DJ_NAME_MAX];
    A8DJ_UsbDeviceName(name, sizeof(name));                   // no config file
    assert(!strcmp(name, A8DJ_DEFAULT_NAME));
    SetSerial("");
    A8DJ_UsbGetStats(&st);
    assert(!strcmp(st.serial, ""));
}

/** Without a config file the engine uses the low profile; presets set their documented values. */
static void TestDefaultIsLow(void)
{
    // No config file: the engine must come up on low, the fastest profile that
    // ran 5 minutes without a resync on an M3 Pro / macOS 15 (fast did not).
    LoadConfig();
    assert(gUframes == 8 && gNbuf == 4 && gInMarginUs == -1);
    ApplyPreset("preset=fast");
    assert(gUframes == 8 && gNbuf == 3 && gInMarginUs == 500);
    // The other presets keep their own one-transfer input slack.
    ApplyPreset("preset=safe");
    assert(gUframes == 16 && gNbuf == 4 && gInMarginUs == -1);
    LoadConfig();
}

/** Runs the startup cancellation loop and all tests, or the registry probe with `--probe`. */
int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "--probe") == 0) {
        int needsFirmware;
        uint64_t id = ReadyDeviceID(&needsFirmware);
        printf("Registry-only probe: ready ID=0x%llx needsFirmware=%d\n",
               (unsigned long long)id, needsFirmware);
        return 0;
    }
    g.inited = 1;
    pthread_mutex_init(&g.startMutex, NULL);
    pthread_cond_init(&g.startCond, NULL);
    pthread_mutex_init(&g.ep1Mutex, NULL);
    for (int i = 0; i < 100; i++) {
        ResetSession();
        assert(pthread_create(&g.thread, NULL, DelayedSetup, NULL) == 0);
        g.threadValid = 1;
        A8DJ_UsbStop();
        assert(g.cancelStart && g.started && !g.running && !g.threadValid);
    }
    // A stale failed thread must never report successful StartIO.
    g.threadValid = 1;
    g.prepDone = 1;
    assert(A8DJ_UsbStart(48000) != 0);
    g.threadValid = 0;
    TestMidiOwnership();
    TestIsoOwnership();
    TestAudioAndClock();
    TestLossAndGaps();
    TestResyncAndRecovery();
    TestClockFilter();
    TestCaptureBeyondHave();
    TestConversion();
    TestDiagnostics();
    TestMargins();
    TestDefaultIsLow();
    TestMidiWithoutStreaming();
    TestReadIoDispatch();
    TestControlSetWrites();
    TestControlRestore();
    TestLinkHandover();
    TestLinkDownWithoutDevice();
    TestStats();
    TestLinkThreadTeardown();
    TestRestoreOnlyOnArrival();
    TestArrivalWritesDefaults();
    TestFirstReplyBeforeRestoreArms();
    TestForeignClients();
    TestSerialNumber();
    TestPollDoesNotPostReader();
    TestStateFileIsOpenedSafely();
    TestLinkBackoff();
    TestConfigComments();
    TestPipesPerAltSetting();
    TestEp1Diagnostics();
    TestHandshakeEnablesAutoMessages();
    TestSwitchDebounce();
    puts("PASS: startup cancellation, stale/quarantined buffers, MIDI ownership, audio bounds, coherent clock, IN loss/gaps, graded resync and recovery, clock filter, capture past end, conversion, diagnostics, signed margins, idle output, default low profile, MIDI and control without streaming, link handover");
}
