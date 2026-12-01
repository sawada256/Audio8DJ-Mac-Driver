# hn Audio 8 DJ

[Deutsch](README.de.md) · [日本語](README.ja.md) · [App](docs/app.md) · [Command line](docs/cli.md) · [Hardware test](docs/hardware-test.md)

Unofficial audio and MIDI driver for the Native Instruments **Audio 8 DJ** on macOS 11 Big Sur through current macOS, Intel and Apple Silicon. Built for DJing with Traktor (timecode vinyl / DVS) and producing (Traktor, Bitwig, Ableton …). Not an official Native Instruments product.

Fork of [sawada256/Audio8DJ-Mac-Driver](https://github.com/sawada256/Audio8DJ-Mac-Driver) adding:

- **MIDI independent of audio:** MIDI in/out works as soon as the device is plugged in, no audio stream required.
- **Software input selection:** timecode vinyl, timecode CD/line or phono, ground lift per mode, front-panel switch lock. The last known state is restored on the next connection.
- **Low latency by default:** `low` profile (1 ms × 4 transfers), measured 9.6 ms round trip at a 64-frame buffer, 5 minutes without a dropout (M3 Pro, macOS 15). `fast` (1 ms × 3) is still available but was not stable there.
- **Menu bar app** "hn Audio 8 DJ": status and input mode in the menu; a settings window for every individual value (ground lifts, lock, each latency key, diagnostics, loopback measurement).
- **Universal binaries** (arm64 + x86_64), macOS 11 and later.

## Differences from sawada256's original

| | [sawada256/Audio8DJ-Mac-Driver](https://github.com/sawada256/Audio8DJ-Mac-Driver) | hn Audio 8 DJ (this fork) |
|---|---|---|
| macOS | 12 Monterey and later | 11 Big Sur and later |
| Architecture | Universal (arm64 + x86_64), Apple Silicon first | Universal (arm64 + x86_64), Intel and Apple Silicon |
| MIDI | only while an app streams audio | as soon as the device is plugged in, independent of audio |
| Input mode (timecode vinyl / CD-line / phono) | front panel only | also in software (app, `a8dj-ctl`), restored on reconnect |
| Ground lifts, front-panel switch lock | – | adjustable |
| Front-panel switch | firmware counts contact bounce as extra presses | debounced in the driver (400 ms) |
| Menu bar app | – | status and input mode in the menu; settings for device name, ground lifts, lock, latency, diagnostics with loopback measurement; English, German, Japanese ([details](docs/app.md)) |
| Command line | `set-latency.sh`, `a8dj-watch.sh`, `a8dj-loopback` (in the source / ZIP) | also `a8dj-ctl` (status, input controls, MIDI loop test, device name); `a8dj-ctl` and `a8dj-loopback` installed in `/usr/local/bin` ([details](docs/cli.md)) |
| Default latency profile | `safe` (2 ms × 4, 15.5 ms round trip*) | `low` (1 ms × 4, 9.6 ms round trip*) |
| Diagnostics | status file, event log | also `a8dj-ctl status`, warning about other programs holding the device (Chrome, UA Connect), `make hwtest` |
| Installer | – | backs up and removes other Audio 8 DJ drivers (sawada256, OpenA8DJ) |
| Device name | `Audio 8 DJ` | `hn Audio 8 DJ` (re-assign setups and MIDI mappings once); renamable per device by serial number (app, `a8dj-ctl name`, config file), MIDI ports follow |
| Tool and installer language | Japanese / English | English |

\* Measured on an M3 Pro, macOS 15, 48 kHz, buffer 64, output A to input C. The audio engine and firmware upload come from sawada256; both drivers showed the same dropouts while Chrome was running.

## Install

1. Quit DAWs and Traktor.
2. Open `hnAudio8DJ-<version>-unsigned.pkg`, or unzip and run `install.command`.
3. **Other Audio 8 DJ drivers** (sawada256, OpenA8DJ) are backed up and removed, since only one driver can drive the device. `install.command` asks first; the pkg says so on its first page.
4. Plug in the Audio 8 DJ and select **hn Audio 8 DJ** in your DAW or Traktor.
5. Re-assign existing Traktor/DAW setups and MIDI mappings to the new device name once.

Ad-hoc signed, not notarized: macOS may ask on first open (right-click → Open).

Uninstall: `sudo bash '/Library/Application Support/hnAudio8DJ/manage.sh' uninstall`

## Use

Quit Google Chrome and UA Connect while working with the interface: they hold the device and delay its audio. The menu bar app warns when this happens ([details](docs/troubleshooting.md#other-programs-holding-the-device)).

### App

<img src="docs/assets/app-menu-item.png" width="360" alt="Menu bar menu"> <img src="docs/assets/app-device.png" width="420" alt="Settings window, Device tab">

- **Menu bar**
  - **Status:**
    - <img src="docs/assets/dot-gray.svg" width="12" height="12" alt="gray"> not connected
    - <img src="docs/assets/dot-green.svg" width="12" height="12" alt="green"> connected
    - <img src="docs/assets/dot-yellow.svg" width="12" height="12" alt="yellow"> dropouts or resyncs in the last 10 s, or another program holds the device
  - **Input mode:** choose it from the menu.
- **Settings:** device name, ground lifts, lock, latency, diagnostics with loopback measurement. Latency values and the name apply once no app uses the device; sample rate and buffer size are set in the DAW.
- **Language:** English, German or Japanese (Settings → App → Language; default follows macOS, English otherwise). Switching restarts the app; audio and MIDI keep running.

All screens: [docs/app.md](docs/app.md).

### Command line

| Command | What it does |
|---|---|
| `a8dj-ctl status` | Driver status and counters, other programs holding the device |
| `a8dj-ctl get` / `set mode=phono` | Read / change input mode, ground lifts, lock |
| `a8dj-ctl watch` | Follow control changes live (front-panel switch) |
| `a8dj-ctl midiloop` | MIDI loopback test (cable MIDI OUT to IN) |
| `a8dj-ctl name ["NAME"]` | Show or set the device name (per serial number; `--default` for all) |
| `a8dj-loopback --out 1 --in 5` | Measure latency and dropouts through a cable |
| `bash scripts/set-latency.sh low\|fast\|mid\|safe\|show` | Latency profile (`/Users/Shared/audio8dj.conf`) |

```sh
a8dj-ctl set mode=phono lock=1   # phono on both decks, lock the front-panel switch
a8dj-ctl name "A8 Live"          # name this device; MIDI ports become "A8 Live MIDI In/Out"
```

All commands and options: [docs/cli.md](docs/cli.md).

### DAWs

Setup with screenshots: [Logic Pro](docs/logic-pro.md). Tested hardware and software: [compatibility](docs/compatibility.md).

## Build from source

Xcode Command Line Tools and Python 3:

| Command | What it does |
|---|---|
| `make build` | Builds driver, tools and app into `build/` and writes the pkg to `dist/` |
| `make install` | Installs the last built pkg with `sudo installer`; builds nothing |
| `make test` | Tests only, no USB hardware needed |
| `make release` | Tests, build and package checks (ZIP, pkg, checksums), for distributable packages |
| `make hwtest` | Device self-test with loopback cables: MIDI OUT→IN, output A 1/2→input C 5/6, B 3/4→D 7/8. Checks MIDI with and without audio, latency, level, dropouts |

Usual cycle:

```sh
make build && make install
```

`make install` first prints the pkg's build time so a forgotten `make build` stands out; without a pkg it stops with "run make build first". Replug the device afterwards.

## Origin and license

Original code and documentation (sawada256's and this fork's additions) are [MIT](LICENSE). The embedded firmware is not MIT, see [THIRD_PARTY_NOTICES](THIRD_PARTY_NOTICES.md). The control byte layout comes as protocol knowledge from Linux `snd-usb-caiaq` and OpenA8DJ; no code was taken from either.

Thanks to [sawada256](https://github.com/sawada256/Audio8DJ-Mac-Driver) for the driver this fork builds on, and to [OpenA8DJ](https://github.com/fersantxez/OpenA8DJ) for documenting the Audio 8 DJ's controls.
