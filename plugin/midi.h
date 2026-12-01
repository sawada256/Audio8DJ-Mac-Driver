/**
 * @file midi.h
 * @brief FIFO transport between the HAL plug-in and a8dj-midid.
 *
 * MIDI cannot come from an AudioServerPlugIn on its own: MIDI on macOS is
 * CoreMIDI, a separate driver model. And the USB interface can only be opened
 * by one process, which is coreaudiod because that is where the audio engine
 * lives. The per-user a8dj-midid agent creates the virtual CoreMIDI endpoints;
 * the plug-in transports their bytes over the EP1 pipes it already owns.
 *
 * The A8DJ_Midi* functions are implemented in midi.c, the A8DJ_UsbMidi*
 * functions by the USB engine (usb_engine.c).
 */

#ifndef A8DJ_MIDI_H
#define A8DJ_MIDI_H

#include <stdint.h>

/**
 * Opens the FIFOs to a8dj-midid and starts the host to device pump thread.
 *
 * Safe to call repeatedly; serialized by an internal lifecycle mutex. MIDI
 * simply stays unavailable on failure; audio is unaffected either way.
 *
 * @return 0 if the to-host FIFO is open and the MIDI thread runs, -1 otherwise.
 */
int  A8DJ_MidiInit(void);

/**
 * Stops and joins the MIDI thread, then closes both FIFO descriptors.
 * The wakeup pipe stays open for a later A8DJ_MidiInit.
 */
void A8DJ_MidiTeardown(void);

/**
 * Wakes the MIDI thread after device bytes were queued outside the streaming
 * thread (the device link). Never blocks: writes one byte to a non-blocking
 * pipe, and does nothing if that pipe was never created.
 */
void A8DJ_MidiWake(void);

/**
 * Human readable state for the status file.
 *
 * @return Pointer to a thread-local buffer, valid until the next call on the
 *         same thread.
 */
const char *A8DJ_MidiStatus(void);

/**
 * Writes raw bytes lifted out of a MIDI_READ packet, in arrival order, to the
 * to-host FIFO.
 *
 * The device hands over arbitrary chunks of the UART stream with no regard
 * for message boundaries; the bytes are passed on unchanged and a8dj-midid
 * reassembles them with midi_parser_inc.h before they reach CoreMIDI.
 * Called only by the MIDI thread; a short or failed write counts as dropped.
 *
 * @param bytes Bytes to forward; ignored if NULL.
 * @param count Number of bytes; ignored if <= 0.
 */
void A8DJ_MidiFromDevice(const uint8_t *bytes, int count);

/**
 * Wraps bytes in a MIDI_WRITE and puts them on EP 0x01 (implemented by the
 * USB engine). Blocking USB write; call only from an ordinary thread.
 *
 * @param bytes Payload, 1 to 250 bytes.
 * @param count Number of bytes in @p bytes.
 * @return 0 on success, -1 if invalid or no stream/link, -2 on a transient
 *         failure worth retrying (EP1 reader not posted, or the write failed).
 */
int  A8DJ_UsbMidiSend(const uint8_t *bytes, int count);

/**
 * Drains bytes the EP1 completion queued up (implemented by the USB engine).
 *
 * That completion can run on the time-constraint streaming thread, which must
 * not touch the filesystem, so it only fills a ring and the MIDI thread writes
 * it to the FIFO.
 *
 * @param buf Destination buffer.
 * @param cap Capacity of @p buf in bytes.
 * @return Number of bytes copied (0 if none or on invalid arguments).
 */
int  A8DJ_UsbMidiReceive(uint8_t *buf, int cap);

/**
 * Tells the MIDI thread whether to poll the receive ring quickly (implemented
 * by the USB engine).
 *
 * @return Nonzero while an audio stream is running. Idle-link MIDI does not
 *         count: there the EP1 completion wakes the thread via A8DJ_MidiWake.
 */
int  A8DJ_UsbMidiActive(void);

#endif
