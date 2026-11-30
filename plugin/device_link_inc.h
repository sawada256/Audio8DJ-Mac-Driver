// device_link_inc.h — keeps MIDI and the input controls alive without audio.
//
// Included at the end of usb_engine.c (it needs the engine's private state).
// Upstream only opens the USB interface for a streaming session, so MIDI died
// whenever no app played audio. The link opens the same interface while the
// device is present and idle, posts the EP1 reader and runs its completions on
// an ordinary (not time-constraint) thread. A8DJ_UsbStart takes it down before
// the streaming session opens the interface itself.
//
// ponytail: link re-established on next presence tick (<=250 ms MIDI gap after
// StopIO); bring it up inline in StopIO if that gap matters.

#ifndef A8DJ_NOW
#define A8DJ_NOW() mach_absolute_time()
#endif

#ifndef A8DJ_STATE_PATH
#define A8DJ_STATE_PATH "/Users/Shared/hn-audio8dj.state"
#endif

static uint64_t PackControl(const uint8_t raw[A8DJ_CONTROL_BYTES])
{
    uint64_t v = 0;
    for (int i = 0; i < A8DJ_CONTROL_BYTES; i++) v |= (uint64_t)raw[i] << (8 * i);
    return v;
}

static void UnpackControl(uint64_t v, uint8_t raw[A8DJ_CONTROL_BYTES])
{
    for (int i = 0; i < A8DJ_CONTROL_BYTES; i++) raw[i] = (uint8_t)(v >> (8 * i));
}

// Recent control state changes, for diagnosing the front-panel switch.
// ponytail: unsynchronised ring, a reader can see a torn entry; diagnostics only.
#define CTL_HISTORY 16u
static struct { uint64_t at, packed, sincePoll; } gCtlHistory[CTL_HISTORY];
static _Atomic unsigned gCtlHistoryHead;
static _Atomic uint64_t gLastPollSent;

static uint64_t MsToTicks(uint64_t ms)
{
    static mach_timebase_info_data_t tb;
    if (!tb.denom) mach_timebase_info(&tb);
    return ms * 1000000ull * tb.denom / tb.numer;
}

// Front-panel switch debounce. The firmware steps the mode on key down and on
// key up, and counts contact bounce (1-13 ms) as more steps. Only key down
// should switch: the first change after DEBOUNCE_MS of quiet is the press, the
// next change at least BOUNCE_MS after its predecessor is the release (however
// long the key was held), everything else is bounce. Release and bounce are
// undone with WRITE_IO.
// ponytail: a missed release makes the next press count as one; self-heals.
#define DEBOUNCE_MS 400
#define BOUNCE_MS   30
static _Atomic int      gDebMode;          // mode accepted for the current press
static _Atomic uint64_t gDebUntil;         // end of the bounce window, in mach ticks
static _Atomic uint64_t gDebLast;          // time of the previous mode change
static _Atomic int      gDebReleased = 1;  // the current press has seen its key up
static _Atomic int      gDebFix;           // device is off gDebMode; write it back

/** Stores a control state and records it if it changed. No IO. */
static void StoreControl(const uint8_t raw[A8DJ_CONTROL_BYTES])
{
    uint64_t v = PackControl(raw);
    uint64_t old = atomic_exchange(&g.ctlPacked, v);
    if (atomic_exchange(&g.ctlKnown, 1) == 0 || old != v) {
        g.ctlGen++;
        uint64_t now = A8DJ_NOW();
        unsigned i = gCtlHistoryHead % CTL_HISTORY;
        gCtlHistory[i].at = now;
        gCtlHistory[i].packed = v;
        gCtlHistory[i].sincePoll = now - gLastPollSent;
        gCtlHistoryHead++;
    }
}

// EP1 completion context (time-constraint thread while streaming): no IO.
static void LinkOnReadIo(const uint8_t *payload, size_t len)
{
    if (len < A8DJ_CONTROL_BYTES) return;
    int wasKnown = g.ctlKnown;
    uint8_t oldMode = (uint8_t)g.ctlPacked;
    StoreControl(payload);
    if (!wasKnown) {                                       // new connection: no key held
        gDebReleased = 1;
        gDebUntil = 0;
        return;
    }
    if (payload[0] == oldMode) return;
    uint64_t now = A8DJ_NOW();
    uint8_t mode = payload[0];
    if (now >= gDebUntil && gDebReleased) {                // key down
        gDebMode = mode;
        gDebReleased = 0;
    } else if (mode != gDebMode && !gDebReleased && now - gDebLast >= MsToTicks(BOUNCE_MS)) {
        gDebReleased = 1;                                  // key up
    }
    gDebFix = mode != gDebMode;
    gDebLast = now;
    gDebUntil = now + MsToTicks(DEBOUNCE_MS);
}

static int LinkSend(uint8_t cmd, const uint8_t *payload, int len);

/** Writes the accepted mode back if the switch bounced past it. Not on the RT thread. */
static void DebounceFix(void)
{
    if (!gDebFix || !g.ctlKnown) return;
    uint8_t raw[A8DJ_CONTROL_BYTES];
    UnpackControl(g.ctlPacked, raw);
    raw[0] = (uint8_t)gDebMode;
    if (LinkSend(EP1_CMD_WRITE_IO, raw, A8DJ_CONTROL_BYTES) != 0) return;   // retried next tick
    gDebFix = 0;
    StoreControl(raw);
}

/**
 * Formats the recent state changes, oldest first, one per line:
 * age in ms, ms since the last READ_IO poll, raw control bytes.
 */
void A8DJ_UsbControlHistory(char *buf, size_t cap)
{
    if (!buf || !cap) return;
    buf[0] = 0;
    mach_timebase_info_data_t tb;
    mach_timebase_info(&tb);
    uint64_t now = A8DJ_NOW();
    unsigned head = gCtlHistoryHead;
    unsigned first = head > CTL_HISTORY ? head - CTL_HISTORY : 0;
    size_t used = 0;
    for (unsigned n = first; n < head && used < cap; n++) {
        unsigned i = n % CTL_HISTORY;
        uint8_t r[A8DJ_CONTROL_BYTES];
        UnpackControl(gCtlHistory[i].packed, r);
        double age = (double)(now - gCtlHistory[i].at) * tb.numer / tb.denom / 1e6;
        double poll = (double)gCtlHistory[i].sincePoll * tb.numer / tb.denom / 1e6;
        int w = snprintf(buf + used, cap - used,
                         "-%.0fms poll+%.0fms %02x %02x %02x %02x %02x %02x\n",
                         age, poll, r[0], r[1], r[2], r[3], r[4], r[5]);
        if (w < 0) break;
        used += (size_t)w;
    }
}

// One EP1 command without waiting for a reply; replies arrive through
// MidiRxComplete. Same rules as A8DJ_UsbMidiSend: -1 no link, -2 transient.
static int LinkSend(uint8_t cmd, const uint8_t *payload, int len)
{
    pthread_mutex_lock(&g.ep1Mutex);
    if (!(g.running || g.linkUp) || !g.intf || !g.pipeBulkOut) {
        pthread_mutex_unlock(&g.ep1Mutex);
        return -1;
    }
    // While the reader is not posted the EP1 setup exchange may still own the pipe.
    if (!g.midiPosted) {
        pthread_mutex_unlock(&g.ep1Mutex);
        return -2;
    }
    int rc = Ep1Send(cmd, payload, len) == 0 ? 0 : -2;
    pthread_mutex_unlock(&g.ep1Mutex);
    return rc;
}

static int LinkSendRetry(uint8_t cmd, const uint8_t *payload, int len)
{
    int rc = LinkSend(cmd, payload, len);
    for (int t = 0; rc == -2 && t < 20; t++) {
        usleep(2 * 1000);
        rc = LinkSend(cmd, payload, len);
    }
    return rc;
}

static void SaveControl(A8DJ_Control c)
{
    g.ctlSaved = c;
    g.ctlHaveSaved = 1;
    char line[96];
    if (!A8DJ_ControlFormat(c, line, sizeof(line))) return;
    // World-writable directory: refuse symlinks and foreign files.
    FILE *f = A8DJ_STATUS_OPEN(A8DJ_STATE_PATH);
    if (!f) { SetStatus("state-file-not-writable"); return; }
    fputs(line, f);
    fclose(f);
}

static void LoadSavedControl(void)
{
    if (g.ctlSavedLoaded) return;
    g.ctlSavedLoaded = 1;
    FILE *f = fopen(A8DJ_STATE_PATH, "r");
    if (!f) return;
    char line[96];
    if (fgets(line, sizeof(line), f) && A8DJ_ControlParse(line, &g.ctlSaved)) g.ctlHaveSaved = 1;
    fclose(f);
}

// Backoff for LinkUp after a failed open, so a device held by other software
// is not hammered with SetConfiguration while gIOMutex is held.
static int LinkMayTry(double now)
{
    return now >= g.linkRetryAt;
}

static void LinkFailed(double now)
{
    g.linkBackoff = g.linkBackoff <= 0 ? 2.0 : g.linkBackoff * 2;
    if (g.linkBackoff > 30.0) g.linkBackoff = 30.0;
    g.linkRetryAt = now + g.linkBackoff;
}

static void LinkSucceeded(void)
{
    g.linkBackoff = 0;
    g.linkRetryAt = 0;
}

// Reposts a reader that failed earlier. Runs on the link thread, so it can
// never race the repost inside MidiRxComplete.
static void LinkRepost(CFRunLoopTimerRef timer, void *info)
{
    (void)timer; (void)info;
    if (g.linkUp && !g.midiPosted) MidiRxPost();
}

// Every EP1 reader post, completion and the final abort happen on this thread,
// so once linkUp is cleared nothing can post a new read behind the abort.
static void *LinkThread(void *arg)
{
    CFRunLoopSourceRef src = arg;
    pthread_setname_np("Audio8DJ link");
    CFRunLoopRef loop = CFRunLoopGetCurrent();
    CFRetain(loop);
    CFRunLoopAddSource(loop, src, kCFRunLoopDefaultMode);
    CFRunLoopTimerRef timer = CFRunLoopTimerCreate(NULL, CFAbsoluteTimeGetCurrent() + 0.25, 0.25,
                                                   0, 0, LinkRepost, NULL);
    if (timer) CFRunLoopAddTimer(loop, timer, kCFRunLoopDefaultMode);
    g.linkRunLoop = loop;
    MidiRxPost();
    pthread_mutex_lock(&g.startMutex);
    g.linkReady = 1;
    pthread_cond_broadcast(&g.startCond);
    pthread_mutex_unlock(&g.startMutex);

    while (g.linkUp) CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.25, false);

    pthread_mutex_lock(&g.ep1Mutex);       // no sender may hold the pipe
    if (g.intf && g.pipeBulkIn) (*g.intf)->AbortPipe(g.intf, g.pipeBulkIn);
    pthread_mutex_unlock(&g.ep1Mutex);
    // Let the aborted read complete here; give up after a second and let
    // LinkDown quarantine the buffer.
    CFAbsoluteTime deadline = CFAbsoluteTimeGetCurrent() + 1.0;
    while (g.midiPosted && CFAbsoluteTimeGetCurrent() < deadline)
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, false);

    if (timer) {
        CFRunLoopRemoveTimer(loop, timer, kCFRunLoopDefaultMode);
        CFRelease(timer);
    }
    CFRunLoopRemoveSource(loop, src, kCFRunLoopDefaultMode);
    CFRelease(src);
    return NULL;
}

// Starts the link thread on an already opened interface. Takes ownership of src.
static int LinkStart(CFRunLoopSourceRef src)
{
    g.linkRunLoop = NULL;
    g.linkReady = 0;
    g.linkUp = 1;
    if (pthread_create(&g.linkThread, NULL, LinkThread, src) != 0) {
        g.linkUp = 0;
        CFRelease(src);
        return -1;
    }
    g.linkValid = 1;
    pthread_mutex_lock(&g.startMutex);
    while (!g.linkReady) pthread_cond_wait(&g.startCond, &g.startMutex);
    pthread_mutex_unlock(&g.startMutex);
    return g.midiPosted ? 0 : -1;
}

void A8DJ_UsbLinkUp(void)
{
    if (!g.inited || g.buffersQuarantined || g.linkUp || g.linkValid ||
        g.running || g.threadValid || g.prepBusy || !g.prepDone) return;
    CFAbsoluteTime now = CFAbsoluteTimeGetCurrent();
    if (!LinkMayTry(now)) return;
    // ponytail: alt 0 confirmed to carry EP1 (descriptor), but Linux always
    // runs on alt 1; fall back to it if the firmware stays silent on alt 0.
    g.linkAlt = gLinkAltKey >= 0 ? gLinkAltKey : 0;
    int rc = OpenInterface(g.linkAlt);
    if (rc == -2 && g.linkAlt == 0) {
        CloseInterface();
        g.linkAlt = 1;
        rc = OpenInterface(1);
    }
    if (rc != 0) { CloseInterface(); LinkFailed(now); return; }

    CFRunLoopSourceRef src = NULL;
    if ((*g.intf)->CreateInterfaceAsyncEventSource(g.intf, &src) != KERN_SUCCESS || !src) {
        CloseInterface();
        LinkFailed(now);
        return;
    }
    if (LinkStart(src) != 0) { A8DJ_UsbLinkDown(); LinkFailed(now); return; }
    LinkSucceeded();
    LoadSavedControl();
    LinkSend(EP1_CMD_READ_IO, NULL, 0);
}

void A8DJ_UsbLinkDown(void)
{
    if (!g.linkUp && !g.linkValid) return;
    g.linkUp = 0;
    if (g.linkValid) {
        if (g.linkRunLoop) CFRunLoopWakeUp(g.linkRunLoop);
        pthread_join(g.linkThread, NULL);
        g.linkValid = 0;
    } else {
        // No link thread (setup failed early): nothing can repost, abort here.
        pthread_mutex_lock(&g.ep1Mutex);
        if (g.intf && g.pipeBulkIn) (*g.intf)->AbortPipe(g.intf, g.pipeBulkIn);
        pthread_mutex_unlock(&g.ep1Mutex);
    }
    if (g.linkRunLoop) { CFRelease(g.linkRunLoop); g.linkRunLoop = NULL; }
    if (g.midiPosted) {
        // The aborted read never completed: its buffer may still be written.
        g.buffersQuarantined = 1;
        SetStatus("undrained-link-restart-required");
    }
    CloseInterface();
    g.pipeBulkIn = g.pipeBulkOut = g.pipeIsoIn = g.pipeIsoOut = 0;
}

int A8DJ_UsbLinkActive(void)
{
    return g.linkUp && g.midiPosted;
}

int A8DJ_UsbControlGet(A8DJ_Control *out)
{
    if (!out || !g.ctlKnown) return -1;
    uint8_t raw[A8DJ_CONTROL_BYTES];
    UnpackControl(g.ctlPacked, raw);
    *out = A8DJ_ControlDecode(raw);
    return 0;
}

int A8DJ_UsbControlGetRaw(uint8_t raw[A8DJ_CONTROL_BYTES])
{
    if (!raw || !g.ctlKnown) return -1;
    UnpackControl(g.ctlPacked, raw);
    return 0;
}

int A8DJ_UsbControlSet(A8DJ_Control c)
{
    if (!A8DJ_ControlValid(c)) return -1;
    uint8_t base[A8DJ_CONTROL_BYTES] = { 0, 2, 3, 0, 2, 0 };
    if (g.ctlKnown) UnpackControl(g.ctlPacked, base);
    uint8_t raw[A8DJ_CONTROL_BYTES];
    A8DJ_ControlEncode(c, base, raw);
    if (LinkSendRetry(EP1_CMD_WRITE_IO, raw, A8DJ_CONTROL_BYTES) != 0) return -1;
    // The device does not echo WRITE_IO; the next READ_IO poll confirms it.
    StoreControl(raw);
    g.ctlSeenGen = g.ctlGen;
    SaveControl(c);
    return 0;
}

static int SameControl(A8DJ_Control a, A8DJ_Control b)
{
    return a.mode == b.mode && a.liftVinyl == b.liftVinyl && a.liftCdLine == b.liftCdLine &&
           a.liftPhono == b.liftPhono && a.lock == b.lock;
}

void A8DJ_UsbControlPoll(void)
{
    if (!(g.running || g.linkUp)) return;

    // A new connection (plug-in, replug): restore once, from its first reply.
    // Re-linking after an audio session is the same connection and restores nothing.
    if (g.presentID && g.presentID != g.ctlRestoredFor) {
        g.ctlRestoredFor = g.presentID;
        g.ctlRestorePending = 1;
        g.ctlKnown = 0;
        LoadSavedControl();
    }

    unsigned gen = g.ctlGen;
    if (g.ctlKnown && gen != g.ctlSeenGen) {
        g.ctlSeenGen = gen;
        A8DJ_Control now;
        uint8_t raw[A8DJ_CONTROL_BYTES];
        A8DJ_UsbControlGet(&now);
        A8DJ_UsbControlGetRaw(raw);
        if (g.ctlRestorePending) {
            g.ctlRestorePending = 0;
            // Last known state wins. The unnamed bytes get Linux's defaults.
            A8DJ_Control want = g.ctlHaveSaved ? g.ctlSaved : now;
            if (!SameControl(now, want) || raw[1] != 2 || raw[2] != 3 || raw[4] != 2)
                A8DJ_UsbControlSet(want);
            else SaveControl(now);
        } else {
            SaveControl(now);            // changed on the device (front-panel switch)
        }
    }
    // ponytail: polled every presence tick (250 ms); drop if the device turns
    // out to report switch changes on its own.
    DebounceFix();   // while streaming the completion runs on the RT thread and leaves it to us
    if (LinkSend(EP1_CMD_READ_IO, NULL, 0) == 0) gLastPollSent = A8DJ_NOW();
}

unsigned A8DJ_UsbControlGeneration(void)
{
    return g.ctlGen;
}

uint16_t A8DJ_UsbFirmwareVersion(void)
{
    return g.fwVersion;
}

void A8DJ_UsbGetStats(A8DJ_Stats *out)
{
    if (!out) return;
    *out = (A8DJ_Stats){
        .streaming = g.running, .midi = g.running || g.linkUp,
        .linkAlt = g.linkUp ? g.linkAlt : -1,
        .ep1Packets = g.midiPkts, .ep1LastCmd = g.ep1LastCmd, .ep1LastResult = g.ep1LastResult,
        .midiIn = g.midiIn, .midiOut = g.midiOut, .ctlChanges = g.ctlGen,
        .resyncsIn = g.resyncsIn, .resyncsOut = g.resyncsOut,
        .inStarve = g.inStarve, .outStarve = g.outStarve,
        .midiSendFails = g.midiSendFails, .midiLost = g.midiLost,
        .clockErrMaxUs = g.clockErrMaxUs,
        .uframes = gUframes, .nbuf = gNbuf, .inNbuf = gNbufIn,
        .inMarginUs = gInMarginUs, .outMarginUs = gOutMarginUs,
        .hwLatencyInUs = gHwLatencyInUs, .hwLatencyOutUs = gHwLatencyOutUs,
    };
}
