/**
 * @file midi_ports.h
 * @brief Fixed CoreMIDI unique IDs of the a8dj-midid ports, so tools and
 *        hosts find them whatever the device is named.
 */

#ifndef A8DJ_MIDI_PORTS_H
#define A8DJ_MIDI_PORTS_H

#define A8DJ_MIDI_IN_UNIQUE_ID  0x686E496E   ///< "hnIn": virtual source, device to host
#define A8DJ_MIDI_OUT_UNIQUE_ID 0x686E4F75   ///< "hnOu": virtual destination, host to device

#endif
