// usb_engine.h — USB side of the Audio 8 DJ driver.
//
// coreaudiod is allowed to open the device directly (verified: USBDeviceOpen
// succeeds from inside the HAL plug-in), so there is no helper daemon and no
// shared memory. The engine owns a thread that keeps the isochronous pipes
// running and exchanges float32 frames with the plug-in through two rings.

#ifndef A8DJ_USB_ENGINE_H
#define A8DJ_USB_ENGINE_H

#include <CoreAudio/CoreAudioTypes.h>
#include <stdint.h>
#include "a8dj_control.h"

#define A8DJ_CHANNELS  8

// Starts firmware upload (if needed), configures the device for inRate and
// begins streaming. Returns 0 on success.
// Allocates the long-lived buffers and, if the device is still on its EEPROM
// image, uploads the firmware on a background thread. Call it once when the
// plug-in is initialised so the seconds that costs are not spent inside
// StartIO, where CoreAudio would give up on a blocked plug-in.
void A8DJ_UsbPrepare(void);

// Nonzero registry identity only for connected, firmware-ready hardware.
// Call off the audio thread, serialized with Prepare/Start/Stop.
uint64_t A8DJ_UsbPollDevice(void);

// Re-reads the latency config if the file changed. Only acts while no
// session exists; nonzero means latency/safety offsets changed and CoreAudio
// should be told. Same serialization as A8DJ_UsbPollDevice.
int  A8DJ_UsbReloadConfig(void);

int  A8DJ_UsbStart(double inRate);
void A8DJ_UsbStop(void);

// Frames the device has clocked in so far, and the host time that count was
// taken at. Returns 0 when the stream is not running.
int  A8DJ_UsbGetClock(uint64_t *outFrames, uint64_t *outHostTime, uint64_t *outSeed);

// Ring access for the IO cycle. Both take absolute frame positions on the same
// timeline as A8DJ_UsbGetClock.
void A8DJ_UsbReadCapture(Float32 *outBuf, uint64_t inStartFrame, uint32_t inFrames);
void A8DJ_UsbWritePlayback(const Float32 *inBuf, uint64_t inStartFrame, uint32_t inFrames);

// How far ahead of the device's play position the engine reads the playback
// ring, and how stale the newest capture data can be. CoreAudio must be told
// both or it writes and reads the wrong part of the ring.
uint32_t A8DJ_UsbOutputLeadFrames(double inRate);
uint32_t A8DJ_UsbTransferFrames(double inRate);

// kAudioDevicePropertySafetyOffset: how close to "now" CoreAudio may read
// (input) or write (output). Includes the queue lead and configured margins.
uint32_t A8DJ_UsbSafetyOffsetFrames(double inRate, int isInput);
// kAudioDevicePropertyLatency: delay outside the published timeline
// (converters, device FIFO). Never includes the queue lead.
uint32_t A8DJ_UsbDeviceLatencyFrames(double inRate, int isInput);

// Device link: keeps the interface and EP1 open while no stream runs, so
// MIDI and the input controls work without audio. Up is a no-op while
// streaming, already up, or without ready hardware; the stream takes the
// interface over by calling Down first. Same serialization as PollDevice.
void A8DJ_UsbLinkUp(void);
void A8DJ_UsbLinkDown(void);
int  A8DJ_UsbLinkActive(void);

// Input controls (EP1 READ_IO / WRITE_IO). Get returns 0 once a READ_IO reply
// has been seen. Set validates, writes the device and remembers the state;
// -1 when invalid or no link/stream. Poll asks the device for its state,
// restores the saved state once per connection and persists changes; call it
// from the presence thread. Generation bumps on every change.
int      A8DJ_UsbControlGet(A8DJ_Control *out);
int      A8DJ_UsbControlSet(A8DJ_Control c);
int      A8DJ_UsbControlGetRaw(uint8_t raw[A8DJ_CONTROL_BYTES]);   // last bytes as read, for diagnostics
void     A8DJ_UsbControlPoll(void);
unsigned A8DJ_UsbControlGeneration(void);
uint16_t A8DJ_UsbFirmwareVersion(void);

// Counters and the active latency configuration for the status property.
// Counters belong to the current (or last) streaming session.
typedef struct {
    int      streaming, midi;
    int      linkAlt;           // alt setting of the idle link, -1 if none
    unsigned ep1Packets, midiIn, midiOut;   // EP1 IN completions, MIDI bytes each way
    int      ep1LastCmd, ep1LastResult;     // last EP1 IN command byte and IOReturn
    unsigned ctlChanges;                    // control state changes seen (switch bounce shows as >1)
    char     foreignClients[128];           // other programs holding the device, ", "-separated
    unsigned resyncsIn, resyncsOut, inStarve, outStarve, midiSendFails, midiLost;
    long     clockErrMaxUs;
    int      uframes, nbuf, inNbuf, inMarginUs, outMarginUs, hwLatencyInUs, hwLatencyOutUs;
} A8DJ_Stats;
void A8DJ_UsbGetStats(A8DJ_Stats *out);
// Recent control state changes as text, oldest first (diagnostics).
void A8DJ_UsbControlHistory(char *buf, size_t cap);

// Short human-readable state, surfaced through the device name while bringing
// the driver up.
const char *A8DJ_UsbStatus(void);

#endif
