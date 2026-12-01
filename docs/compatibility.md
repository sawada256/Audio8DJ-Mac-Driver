# Compatibility

Targets the Native Instruments Audio 8 DJ (USB VID `17cc`, PID `1978`) only. Deployment target macOS 11 Big Sur; Universal binaries (arm64 + x86_64).

Validated upstream (sawada256): playback on Apple Silicon / macOS 26.3, 8 in / 8 out, loopback latency and dropout measurements at 44.1 / 48 / 96 kHz.

Validated for this fork on a MacBook Pro 16" M3 Pro (late 2023, 36 GB), macOS 15.7.5 (24G624):

| Area | Result |
|---|---|
| Logic Pro 12.0.1 | all four stereo outputs (A–D) played at once; MIDI out channel 1 to MIDI in of another track through a MIDI cable ([setup](logic-pro.md)) |
| Input controls | input mode and lock read and written, front-panel switch debounced |
| MIDI without audio | `a8dj-ctl midiloop` 10/10 with no audio app running |
| Latency | `low` 5 minutes without resync (Chrome and UA Connect quit), 9.6 ms round trip at a 64-frame buffer |

Not yet validated on hardware: Intel Macs and macOS 11 Big Sur, the full `make hwtest` run; see [hardware-test.md](hardware-test.md).

Known limitations:

- While the device is connected the driver holds its USB interface, so no other software can open it.
- Programs that open USB devices (Google Chrome, UA Connect) cause dropouts; quit them while using the interface. See [troubleshooting](troubleshooting.md#other-programs-holding-the-device).
- Re-linking MIDI after an app stops audio can leave a gap of up to about 250 ms.
- Input mode switching applies to inputs A/B; whether A and B can be set independently is not yet known. Inputs C/D are line only.
- The menu-bar Sound list can omit the device while System Settings can select it (upstream, cause unknown).
- Multiple simultaneous users are not supported.
- Releases are ad-hoc signed, not Developer ID signed or notarized.
