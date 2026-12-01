# Changelog

## [0.3.0]

- Device name configurable per device by USB serial number: `name=` and `name.<serial>=` in `/Users/Shared/audio8dj.conf`, `a8dj-ctl name`, name field in the app settings. Applies between sessions; the status reports `name` and `serial`.
- MIDI ports are named after the device and have fixed unique IDs; `a8dj-ctl midiloop` finds them by ID.
- Menu bar app in English, German and Japanese (Japanese needs review by a native speaker); language menu in the settings, default follows macOS with English as fallback.
- Settings window with tabs Device, Latency, Diagnostics and App; the window no longer gets cut off at the bottom.
- Documentation: screenshots of the app, `docs/app.md` (English, German, Japanese) and `docs/cli.md`, a Logic Pro page with the channel name mapping, tested hardware in `docs/compatibility.md`; the Japanese README is now a summary pointing to the English one.
- Build: test binaries go to `build/tests/`; scripts got header comments and a clearer layout, `set-latency.sh` runs with `set -euo pipefail`.

## [0.2.0] - hn Audio 8 DJ fork

- Fork of sawada256/Audio8DJ-Mac-Driver with its own identity: device `hn Audio 8 DJ` (UID `hnAudio8DJ:0`), MIDI ports `hn Audio 8 DJ MIDI In/Out`, bundle IDs `de.hn-worx.a8dj.*`.
- macOS 11 Big Sur is the minimum (was 12), Universal arm64 + x86_64.
- MIDI works without audio streaming: a device link keeps the USB interface and EP1 open while no app streams; the stream takes over on StartIO.
- Input controls: input mode (TC vinyl / TC CD-line / phono), ground lift per mode, front-panel switch lock via EP1 WRITE_IO; device state polled with READ_IO; last known state persisted (`/Users/Shared/hn-audio8dj.state`) and restored per connection.
- Custom CoreAudio properties `'hnCT'` (control) and `'hnST'` (status) on the device.
- Default latency profile is `fast`; `safe`/`mid`/`low` reset the input slack explicitly.
- New tools: `a8dj-ctl` (status, get/set controls, watch, MIDI loop test); `a8dj-loopback` is now installed.
- Menu bar app `hn Audio 8 DJ` with settings window.
- Installer detects, backs up and removes the sawada256 and OpenA8DJ drivers.

## [Unreleased upstream changes included in this fork]

- Start-time overload fixed (StartIO now returns after the first device frame). Resync gaps shortened (now+2..now+4; measured 3 ms → 1 ms for the common case), retired transfers requeued promptly, MIDI OUT drops fixed with retries (200-byte SysEx verified on a loopback). Idle MIDI thread wakeups cut from 500/s to 5/s. Channel names published. New opt-in key `in_nbuf`.
- MIDI IN timestamps were always 0, so Cubase placed every recorded note at the start of the take (held notes became long notes up to the stop). Packets now carry the host time they were received.

- Output latency no longer counts the USB queue lead twice; device latency is reported from `hw_latency_in_us` / `hw_latency_out_us`.
- Lost or rescheduled IN packets now advance the clock (as silence) instead of shifting it, which had made drift correction starve the device's output FIFO; OUT skips the same gap.
- Clock is filtered with bus-frame time and a delay-locked loop, keeping callback jitter out of zero timestamps.
- Late capture reads return silence instead of repeating the newest sample.
- Sample-rate changes while running restart USB at the new rate instead of failing.
- Float to 24-bit output uses 2^23 scaling with rounding (bit-exact for 24-bit sources).
- Diagnostics: per-direction resync counts, last-second clock error / completion delay / margins in the status file, and a timestamped event log at `/tmp/a8dj-events.log`.
- Diagnostics fixes: capture margin reports the actual shortfall instead of saturating at -LONG_MAX; output with no CoreAudio writer (input-only use) is counted as idle, not as starvation, with idle/resume events logged.
- New `fast` profile (1 ms × 3, 0.5 ms input slack): 6.7 ms round trip at a 32-frame buffer, 6.0 ms at 16, measured on a loopback.
- The driver re-reads the config while the device is idle and applies it through a configuration change; no coreaudiod restart. The queue never drops below 3 ms (1 ms × 2 measured unschedulable).
- New loopback measurement tool `a8dj-loopback` (latency, dropouts, frequency response).
- New `in_margin_us` / `out_margin_us` keys; `set-latency.sh` keeps non-preset settings.

## [0.1.0] - 2026-09-13

Initial release: 8-channel input/output, USB presence monitoring, MIDI bridge, embedded firmware, Universal builds, ZIP/pkg installers, and Japanese/English guides.

Known limitations: [compatibility](docs/compatibility.md).
