# Menu bar app

[Deutsch](app.de.md) · [日本語](app.ja.md)

The app "hn Audio 8 DJ" lives in the menu bar. It talks to the driver through its CoreAudio properties; quitting or restarting it never interrupts audio or MIDI.

## Menu

<img src="assets/app-menu-item.png" width="440" alt="Menu bar menu: status line, input modes, Settings, Quit">

- **Status:**
  - <img src="assets/dot-gray.svg" width="12" height="12" alt="gray"> not connected
  - <img src="assets/dot-green.svg" width="12" height="12" alt="green"> connected
  - <img src="assets/dot-yellow.svg" width="12" height="12" alt="yellow"> dropouts or resyncs in the last 10 s, or another program holds the device
- **Status line:** sample rate, latency profile, MIDI state, dropouts since the stream started.
- **Input mode:** Timecode Vinyl, Timecode CD / Line or Phono. Disabled until the driver knows the device state.

When another program holds the device, the menu names it ([details](troubleshooting.md#other-programs-holding-the-device)):

<img src="assets/app-menu-warning.png" width="500" alt="Menu with a warning that Google Chrome is accessing the device">

## Settings

### Device

<img src="assets/app-device.png" width="560" alt="Settings, Device tab: name, serial number, ground lifts, lock">

- **Name:** the device's own name, stored by serial number (`name.<serial>=` in `/Users/Shared/audio8dj.conf`). Empty means the default name. Applies once no app uses the device; the MIDI ports follow. Same as `a8dj-ctl name "…"`.
- **Inputs:** ground lift per input mode and the lock for the front-panel switch. Applied immediately.

### Latency

<img src="assets/app-latency.png" width="560" alt="Settings, Latency tab: profile and individual values">

- **Profile:** `low` (default), `fast`, `mid`, `safe`, or custom values. Empty fields use the driver default.
- Saved to `/Users/Shared/audio8dj.conf`; applies once no app uses the device. Sample rate and buffer size are set in the DAW.

### Diagnostics

<img src="assets/app-diagnostics.png" width="560" alt="Settings, Diagnostics tab: counters, event log, loopback test">

- **Counters:** connection, streaming, MIDI, firmware, resyncs, dropouts, clock deviation, MIDI errors. All zero is the goal.
- **Open event log:** `/tmp/a8dj-events.log`, one line per resync and a summary per second while streaming:

  <img src="assets/log-window.png" width="560" alt="Event log with resync lines">

  Many `resync` lines mean the USB timing is disturbed; see [Troubleshooting](troubleshooting.md).
- **Loopback test:** measures the round trip with a cable from output 7/8 to input 7/8, then offers the hardware part as reported latency. Only without a running audio app; the test signal is audible.

### App

<img src="assets/app-settings.png" width="560" alt="Settings, App tab: language and start at login">

- **Language:** System (default), English, Deutsch, 日本語. The app restarts to switch; audio and MIDI keep running.
- **Start at login:** adds a LaunchAgent in `~/Library/LaunchAgents`.
