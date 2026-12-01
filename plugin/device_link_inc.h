/**
 * @file device_link_inc.h
 * @brief Keeps MIDI and the input controls alive without audio.
 *
 * Included at the end of usb_engine.c (it needs the engine's private state).
 * Upstream only opens the USB interface for a streaming session, so MIDI died
 * whenever no app played audio. The link opens the same interface while the
 * device is present and idle, posts the EP1 reader and runs its completions on
 * an ordinary (not time-constraint) thread. A8DJ_UsbStart takes it down before
 * the streaming session opens the interface itself.
 *
 * Also holds the input control state (READ_IO / WRITE_IO), the front-panel
 * switch debounce, the change history, the state file and A8DJ_UsbGetStats.
 * Public functions are documented in usb_engine.h.
 */

// ponytail: link re-established on next presence tick (<=250 ms MIDI gap after
// StopIO); bring it up inline in StopIO if that gap matters.

/** Clock in mach ticks; tests override it. */
#ifndef A8DJ_NOW
#define A8DJ_NOW() mach_absolute_time()
#endif

/** Persisted control state, one A8DJ_ControlFormat line; tests override it. */
#ifndef A8DJ_STATE_PATH
#define A8DJ_STATE_PATH "/Users/Shared/hn-audio8dj.state"
#endif

/**
 * Packs the control bytes into one integer (byte i at bits 8*i) so they can be
 * stored atomically.
 *
 * @param raw Control bytes.
 * @return Packed value.
 */
static uint64_t PackControl(const uint8_t raw[A8DJ_CONTROL_BYTES])
{
    uint64_t v = 0;
    for (int i = 0; i < A8DJ_CONTROL_BYTES; i++) v |= (uint64_t)raw[i] << (8 * i);
    return v;
}

/**
 * Inverse of PackControl.
 *
 * @param v   Packed value.
 * @param raw Receives the control bytes.
 */
static void UnpackControl(uint64_t v, uint8_t raw[A8DJ_CONTROL_BYTES])
{
    for (int i = 0; i < A8DJ_CONTROL_BYTES; i++) raw[i] = (uint8_t)(v >> (8 * i));
}

// Recent control state changes, for diagnosing the front-panel switch.
// ponytail: unsynchronised ring, a reader can see a torn entry; diagnostics only.
#define CTL_HISTORY 16u   ///< Entries kept in gCtlHistory.
static struct { uint64_t at, packed, sincePoll; } gCtlHistory[CTL_HISTORY];   ///< change time (ticks), packed bytes, ticks since the last READ_IO poll (UINT64_MAX: none yet)
static _Atomic unsigned gCtlHistoryHead;   ///< total entries written; next index is head % CTL_HISTORY
static _Atomic uint64_t gLastPollSent;     ///< tick of the last READ_IO sent by A8DJ_UsbControlPoll

/**
 * Converts milliseconds to mach ticks.
 *
 * @param ms Milliseconds.
 * @return Ticks.
 */
static uint64_t MsToTicks(uint64_t ms)
{
    static mach_timebase_info_data_t tb;
    if (!tb.denom) mach_timebase_info(&tb);
    return ms * 1000000ull * tb.denom / tb.numer;
}

// Front-panel switch debounce. The firmware counts contact bounce (1-5 ms) and
// a repeat ~260 ms later as extra presses, so one press can cycle the mode
// several times. The first mode change after DEBOUNCE_MS of quiet is the press;
// every change inside the window extends it and is undone with WRITE_IO.
#define DEBOUNCE_MS 400   ///< Quiet time that separates two presses, in ms.
static _Atomic int      gDebMode;     // mode accepted for the current press
static _Atomic uint64_t gDebUntil;    // end of the window, in mach ticks
static _Atomic int      gDebFix;      // device is off gDebMode; write it back

/**
 * Stores a control state and records it if it changed. No IO.
 *
 * Sets ctlKnown, and on a change (or the first store) bumps ctlGen and adds a
 * history entry. Safe on the EP1 completion thread.
 *
 * @param raw Control bytes.
 */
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
        gCtlHistory[i].sincePoll = gLastPollSent ? now - gLastPollSent : UINT64_MAX;   // none before the first poll
        gCtlHistoryHead++;
    }
}

/**
 * Handles a READ_IO reply: stores the state and runs the switch debounce.
 *
 * EP1 completion context (time-constraint thread while streaming): no IO.
 * A mode change after DEBOUNCE_MS of quiet is accepted as a new press; any
 * change that leaves the accepted mode flags it for DebounceFix.
 *
 * @param payload Reply payload after the command byte.
 * @param len     Payload length; replies shorter than A8DJ_CONTROL_BYTES are ignored.
 */
static void LinkOnReadIo(const uint8_t *payload, size_t len)
{
    if (len < A8DJ_CONTROL_BYTES) return;
    int wasKnown = g.ctlKnown;
    uint8_t oldMode = (uint8_t)g.ctlPacked;
    StoreControl(payload);
    if (!wasKnown || payload[0] == oldMode) return;
    uint64_t now = A8DJ_NOW();
    if (now >= gDebUntil) gDebMode = payload[0];          // a new press
    gDebFix = payload[0] != gDebMode;
    gDebUntil = now + MsToTicks(DEBOUNCE_MS);
}

static int LinkSend(uint8_t cmd, const uint8_t *payload, int len);

/**
 * Writes the accepted mode back if the switch bounced past it. Not on the RT thread.
 *
 * On a failed send the flag stays set and the next call retries.
 */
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
 * age in ms, ms since the last READ_IO poll ("-" if none yet), raw control bytes.
 * See usb_engine.h.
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
        char poll[24] = "-";
        if (gCtlHistory[i].sincePoll != UINT64_MAX)
            snprintf(poll, sizeof(poll), "%.0fms", (double)gCtlHistory[i].sincePoll * tb.numer / tb.denom / 1e6);
        int w = snprintf(buf + used, cap - used,
                         "-%.0fms poll+%s %02x %02x %02x %02x %02x %02x\n",
                         age, poll, r[0], r[1], r[2], r[3], r[4], r[5]);
        if (w < 0) break;
        used += (size_t)w;
    }
}

/**
 * Sends one EP1 command without waiting for a reply; replies arrive through
 * MidiRxComplete. Holds ep1Mutex for the write.
 *
 * @param cmd     EP1 command byte.
 * @param payload Command payload, may be NULL if @p len is 0.
 * @param len     Payload length.
 * @return Same rules as A8DJ_UsbMidiSend: 0 sent, -1 no link or stream,
 *         -2 transient (EP1 reader not posted, or the send failed).
 */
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

/**
 * LinkSend, retrying transient failures every 2 ms for about 40 ms. Blocks.
 *
 * @param cmd     EP1 command byte.
 * @param payload Command payload.
 * @param len     Payload length.
 * @return Result of the last LinkSend attempt.
 */
static int LinkSendRetry(uint8_t cmd, const uint8_t *payload, int len)
{
    int rc = LinkSend(cmd, payload, len);
    for (int t = 0; rc == -2 && t < 20; t++) {
        usleep(2 * 1000);
        rc = LinkSend(cmd, payload, len);
    }
    return rc;
}

/**
 * Remembers @p c as the saved state and writes it to A8DJ_STATE_PATH.
 * Sets the engine status if the file cannot be opened safely.
 *
 * @param c State to save.
 */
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

/**
 * Reads the saved state from A8DJ_STATE_PATH once; later calls do nothing.
 * A missing or malformed file leaves no saved state.
 */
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

/**
 * Backoff for LinkUp after a failed open, so a device held by other software
 * is not hammered with SetConfiguration while gIOMutex is held.
 *
 * @param now Current CFAbsoluteTime.
 * @return Nonzero if the backoff has expired.
 */
static int LinkMayTry(double now)
{
    return now >= g.linkRetryAt;
}

/**
 * Records a failed link attempt: backoff starts at 2 s and doubles up to 30 s.
 *
 * @param now Current CFAbsoluteTime.
 */
static void LinkFailed(double now)
{
    g.linkBackoff = g.linkBackoff <= 0 ? 2.0 : g.linkBackoff * 2;
    if (g.linkBackoff > 30.0) g.linkBackoff = 30.0;
    g.linkRetryAt = now + g.linkBackoff;
}

/** Clears the link backoff. */
static void LinkSucceeded(void)
{
    g.linkBackoff = 0;
    g.linkRetryAt = 0;
}

/**
 * Reposts a reader that failed earlier. Runs on the link thread, so it can
 * never race the repost inside MidiRxComplete.
 *
 * CFRunLoopTimer callback, fired every 250 ms.
 *
 * @param timer Unused.
 * @param info  Unused.
 */
static void LinkRepost(CFRunLoopTimerRef timer, void *info)
{
    (void)timer; (void)info;
    if (g.linkUp && !g.midiPosted) MidiRxPost();
}

/**
 * Link thread body: runs the interface's async event source until linkUp is
 * cleared.
 *
 * Every EP1 reader post, completion and the final abort happen on this thread,
 * so once linkUp is cleared nothing can post a new read behind the abort.
 * Signals linkReady on startCond after the first reader post.
 *
 * @param arg The interface's CFRunLoopSourceRef; released on exit.
 * @return NULL.
 */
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

/**
 * Starts the link thread on an already opened interface. Takes ownership of src.
 *
 * Waits until the thread has posted the first EP1 read.
 *
 * @param src Async event source of the opened interface.
 * @return 0 if the reader is posted; -1 if the thread could not be created or
 *         the post failed (the caller then takes the link down).
 */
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

/** See usb_engine.h. Also loads the saved control state and sends a first READ_IO. */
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

/** See usb_engine.h. */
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

/** See usb_engine.h. */
int A8DJ_UsbLinkActive(void)
{
    return g.linkUp && g.midiPosted;
}

/** See usb_engine.h. */
int A8DJ_UsbControlGet(A8DJ_Control *out)
{
    if (!out || !g.ctlKnown) return -1;
    uint8_t raw[A8DJ_CONTROL_BYTES];
    UnpackControl(g.ctlPacked, raw);
    *out = A8DJ_ControlDecode(raw);
    return 0;
}

/** See usb_engine.h. */
int A8DJ_UsbControlGetRaw(uint8_t raw[A8DJ_CONTROL_BYTES])
{
    if (!raw || !g.ctlKnown) return -1;
    UnpackControl(g.ctlPacked, raw);
    return 0;
}

/** See usb_engine.h. */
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

/**
 * Compares the driver-owned fields of two control states.
 *
 * @param a First state.
 * @param b Second state.
 * @return Nonzero if equal.
 */
static int SameControl(A8DJ_Control a, A8DJ_Control b)
{
    return a.mode == b.mode && a.liftVinyl == b.liftVinyl && a.liftCdLine == b.liftCdLine &&
           a.liftPhono == b.liftPhono && a.lock == b.lock;
}

/** See usb_engine.h. */
void A8DJ_UsbControlPoll(void)
{
    if (!(g.running || g.linkUp)) return;

    // A new connection (plug-in, replug): restore once, from its first reply.
    // Re-linking after an audio session is the same connection and restores nothing.
    if (g.presentID && g.presentID != g.ctlRestoredFor) {
        g.ctlRestoredFor = g.presentID;
        g.ctlRestorePending = 1;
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

/** See usb_engine.h. */
unsigned A8DJ_UsbControlGeneration(void)
{
    return g.ctlGen;
}

/** See usb_engine.h. */
uint16_t A8DJ_UsbFirmwareVersion(void)
{
    return g.fwVersion;
}

/** See usb_engine.h. */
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
    pthread_mutex_lock(&gForeignMutex);
    snprintf(out->foreignClients, sizeof(out->foreignClients), "%s", gForeign);
    pthread_mutex_unlock(&gForeignMutex);
    pthread_mutex_lock(&gSerialMutex);
    snprintf(out->serial, sizeof(out->serial), "%s", gSerial);
    pthread_mutex_unlock(&gSerialMutex);
}
