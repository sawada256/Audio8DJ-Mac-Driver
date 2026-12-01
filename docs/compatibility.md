# Compatibility

Targets the Native Instruments Audio 8 DJ (USB VID `17cc`, PID `1978`) only. Deployment target macOS 11 Big Sur; Universal binaries (arm64 + x86_64).

Validated upstream (sawada256): playback on Apple Silicon / macOS 26.3, 8 in / 8 out, loopback latency and dropout measurements at 44.1 / 48 / 96 kHz. The additions of this fork (MIDI without audio, input controls, menu bar app, Big Sur) are covered by offline tests; their hardware validation follows [hardware-test.md](hardware-test.md).

Known limitations:

- While the device is connected the driver holds its USB interface, so no other software can open it.
- Programs that open USB devices (Google Chrome, UA Connect) cause dropouts; quit them while using the interface. See [troubleshooting](troubleshooting.md#other-programs-holding-the-device).
- Re-linking MIDI after an app stops audio can leave a gap of up to about 250 ms.
- Input mode switching applies to inputs A/B; whether A and B can be set independently is not yet known. Inputs C/D are line only.
- The menu-bar Sound list can omit the device while System Settings can select it (upstream, cause unknown).
- Multiple simultaneous users are not supported.
- Releases are ad-hoc signed, not Developer ID signed or notarized.
