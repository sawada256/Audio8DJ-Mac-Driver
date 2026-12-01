/**
 * @file usb_engine.h
 * @brief USB side of the Audio 8 DJ driver.
 *
 * coreaudiod is allowed to open the device directly (verified: USBDeviceOpen
 * succeeds from inside the HAL plug-in), so there is no helper daemon and no
 * shared memory. The engine owns a thread that keeps the isochronous pipes
 * running and exchanges float32 frames with the plug-in through two rings.
 *
 * Implemented in usb_engine.c; the device link, input control and statistics
 * functions live in device_link_inc.h, which usb_engine.c includes.
 */

#ifndef A8DJ_USB_ENGINE_H
#define A8DJ_USB_ENGINE_H

#include <CoreAudio/CoreAudioTypes.h>
#include <stdint.h>
#include "device_name_inc.h"
#include "a8dj_control.h"

#define A8DJ_CHANNELS  8   ///< Interleaved channels per frame in each ring and direction.

/**
 * Allocates the long-lived buffers and, if the device is still on its EEPROM
 * image, uploads the firmware on a background thread.
 *
 * Call it once when the plug-in is initialised so the seconds that costs are
 * not spent inside StartIO, where CoreAudio would give up on a blocked
 * plug-in. Later calls are cheap; A8DJ_UsbStart calls it again itself.
 */
void A8DJ_UsbPrepare(void);

/**
 * Checks for the device.
 *
 * Call off the audio thread, serialized with Prepare/Start/Stop.
 *
 * @return Nonzero registry identity only for connected, firmware-ready
 *         hardware; 0 otherwise.
 */
uint64_t A8DJ_UsbPollDevice(void);

/**
 * Re-reads the latency config if the file changed.
 *
 * Only acts while no session exists. Same serialization as A8DJ_UsbPollDevice.
 *
 * @return Nonzero if latency/safety offsets changed and CoreAudio should be
 *         told; 0 if nothing changed or a session exists.
 */
int  A8DJ_UsbReloadConfig(void);

/**
 * Configures the device for @p inRate and begins streaming.
 *
 * Takes the idle device link down first, since the streaming session opens
 * the interface itself. Waits up to 5 s for the stream thread to finish
 * setup. Does not upload firmware inline: if A8DJ_UsbPrepare has not finished
 * yet, it fails. No-op success if already streaming.
 *
 * @param inRate Sample rate in Hz; must be an integer rate the device supports.
 * @return 0 on success, nonzero on failure (the session is stopped again).
 */
int  A8DJ_UsbStart(double inRate);

/**
 * Stops streaming: aborts the pipes, waits for in-flight transfers, joins the
 * stream thread and closes the interface. If transfers never drain, the
 * buffers are quarantined and the engine refuses to start again.
 */
void A8DJ_UsbStop(void);

/**
 * Reads the device clock as a coherent triple.
 *
 * @param outFrames   Frames the device has clocked in so far (may be NULL).
 * @param outHostTime Host time (mach ticks) that count was taken at (may be NULL).
 * @param outSeed     Clock seed, nonzero; changes when the timeline restarts
 *                    (may be NULL).
 * @return 1 on success; 0 when the stream is not running or no coherent
 *         snapshot could be read (the caller keeps its last timestamp).
 */
int  A8DJ_UsbGetClock(uint64_t *outFrames, uint64_t *outHostTime, uint64_t *outSeed);

/**
 * Copies capture frames out of the input ring for the IO cycle.
 *
 * Frames that have not arrived (or belong to an older session) read as
 * silence; the whole buffer is zeroed when not streaming. Realtime-safe.
 *
 * @param outBuf       Destination, @p inFrames x A8DJ_CHANNELS interleaved floats.
 * @param inStartFrame Absolute frame position on the A8DJ_UsbGetClock timeline.
 * @param inFrames     Number of frames.
 */
void A8DJ_UsbReadCapture(Float32 *outBuf, uint64_t inStartFrame, uint32_t inFrames);

/**
 * Copies playback frames into the output ring for the IO cycle.
 *
 * Does nothing when not streaming. Realtime-safe.
 *
 * @param inBuf        Source, @p inFrames x A8DJ_CHANNELS interleaved floats.
 * @param inStartFrame Absolute frame position on the A8DJ_UsbGetClock timeline.
 * @param inFrames     Number of frames.
 */
void A8DJ_UsbWritePlayback(const Float32 *inBuf, uint64_t inStartFrame, uint32_t inFrames);

/**
 * How far ahead of the device's play position the engine reads the playback
 * ring: NBUF queued transfers.
 *
 * CoreAudio must be told this (via the safety offset) or it writes the wrong
 * part of the ring.
 *
 * @param inRate Sample rate in Hz.
 * @return Lead in frames.
 */
uint32_t A8DJ_UsbOutputLeadFrames(double inRate);

/**
 * Frames covered by one USB transfer, which is also how stale the newest
 * capture data can be.
 *
 * @param inRate Sample rate in Hz.
 * @return Frames per transfer.
 */
uint32_t A8DJ_UsbTransferFrames(double inRate);

/**
 * Value for kAudioDevicePropertySafetyOffset: how close to "now" CoreAudio
 * may read (input) or write (output).
 *
 * Output: the queue lead plus one transfer plus the configured out margin.
 * Input: one transfer plus the configured in margin (one more transfer if
 * none is configured).
 *
 * @param inRate  Sample rate in Hz.
 * @param isInput Nonzero for the input scope.
 * @return Safety offset in frames.
 */
uint32_t A8DJ_UsbSafetyOffsetFrames(double inRate, int isInput);

/**
 * Value for kAudioDevicePropertyLatency: delay outside the published timeline
 * (converters, device FIFO), from the configured hardware latency.
 * Never includes the queue lead, which is already in the safety offset.
 *
 * @param inRate  Sample rate in Hz.
 * @param isInput Nonzero for the input scope.
 * @return Latency in frames.
 */
uint32_t A8DJ_UsbDeviceLatencyFrames(double inRate, int isInput);

/**
 * Brings the device link up: keeps the interface and EP1 open while no stream
 * runs, so MIDI and the input controls work without audio.
 *
 * No-op while streaming, already up, without ready hardware, or during the
 * retry backoff after a failed open (2 s doubling to 30 s). The stream takes
 * the interface over by calling A8DJ_UsbLinkDown first. Same serialization as
 * A8DJ_UsbPollDevice.
 */
void A8DJ_UsbLinkUp(void);

/**
 * Takes the device link down: stops the link thread, aborts the EP1 reader
 * and closes the interface. If the aborted read never completed, its buffer
 * is quarantined. Safe to call when the link is not up.
 */
void A8DJ_UsbLinkDown(void);

/**
 * @return Nonzero while the idle link is up with its EP1 reader posted.
 */
int  A8DJ_UsbLinkActive(void);

/**
 * Returns the current input control state (EP1 READ_IO / WRITE_IO).
 *
 * @param out Receives the decoded state.
 * @return 0 once the state is known (a READ_IO reply was seen or a WRITE_IO
 *         was sent), -1 otherwise or if @p out is NULL.
 */
int      A8DJ_UsbControlGet(A8DJ_Control *out);

/**
 * Validates @p c, writes it to the device with WRITE_IO and remembers it in
 * memory and in the state file.
 *
 * Retries transient EP1 failures for about 40 ms. Unnamed bytes get Linux's
 * defaults; bits the driver does not own come from the last known state.
 *
 * @param c Desired control state.
 * @return 0 on success; -1 when invalid, no link/stream, or the write failed.
 */
int      A8DJ_UsbControlSet(A8DJ_Control c);

/**
 * Copies the last control bytes as read, for diagnostics.
 *
 * @param raw Receives A8DJ_CONTROL_BYTES bytes.
 * @return 0 on success, -1 if the state is not known yet or @p raw is NULL.
 */
int      A8DJ_UsbControlGetRaw(uint8_t raw[A8DJ_CONTROL_BYTES]);

/**
 * Periodic control work; call it from the presence thread.
 *
 * Asks the device for its state (READ_IO), restores the saved state once per
 * connection, persists changes made on the device, and writes back the
 * accepted mode when the front-panel switch bounced. No-op without link or
 * stream.
 */
void     A8DJ_UsbControlPoll(void);

/**
 * @return Counter that bumps on every control state change.
 */
unsigned A8DJ_UsbControlGeneration(void);

/**
 * @return Firmware version from the device's GET_DEVICE_INFO reply, 0 if unknown.
 */
uint16_t A8DJ_UsbFirmwareVersion(void);

/**
 * Counters and the active latency configuration for the status property.
 * Counters belong to the current (or last) streaming session.
 */
typedef struct {
    int      streaming, midi;   ///< streaming session running; MIDI available (stream or link)
    int      linkAlt;           // alt setting of the idle link, -1 if none
    unsigned ep1Packets, midiIn, midiOut;   // EP1 IN completions, MIDI bytes each way
    int      ep1LastCmd, ep1LastResult;     // last EP1 IN command byte and IOReturn
    unsigned ctlChanges;                    // control state changes seen (switch bounce shows as >1)
    char     foreignClients[128];           // other programs holding the device, ", "-separated
    char     serial[32];                    // USB serial number of the last ready device, "" if never seen
    unsigned resyncsIn, resyncsOut, inStarve, outStarve, midiSendFails, midiLost; ///< stream resyncs, ring starvations, MIDI send failures, MIDI bytes lost to a full ring
    long     clockErrMaxUs;     ///< largest clock error seen, in microseconds
    int      uframes, nbuf, inNbuf, inMarginUs, outMarginUs, hwLatencyInUs, hwLatencyOutUs; ///< active latency configuration
} A8DJ_Stats;

/**
 * Fills @p out with a snapshot of the counters and configuration.
 *
 * @param out Destination; ignored if NULL.
 */
void A8DJ_UsbGetStats(A8DJ_Stats *out);

/**
 * Recent control state changes as text, oldest first (diagnostics).
 *
 * One line per change: age in ms, ms since the last READ_IO poll ("-" if none yet), and the six
 * raw control bytes in hex. Keeps the last 16 changes; entries are read
 * without synchronisation and may be torn.
 *
 * @param buf Destination buffer, always NUL-terminated if @p cap > 0.
 * @param cap Capacity of @p buf in bytes.
 */
void A8DJ_UsbControlHistory(char *buf, size_t cap);

/**
 * Name of the device from the config file (see device_name_inc.h), for the
 * serial number of the last ready device. Re-reads the file only after it or
 * the serial number changed. Called from the HAL presence worker.
 *
 * @param out  Receives the name, A8DJ_DEFAULT_NAME without a matching line.
 * @param size Size of @p out.
 */
void A8DJ_UsbDeviceName(char *out, size_t size);

/**
 * Short human-readable engine state ("idle" until something sets one).
 *
 * @return Pointer to a thread-local copy, valid until the next call on the
 *         same thread.
 */
const char *A8DJ_UsbStatus(void);

#endif
