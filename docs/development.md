# Development

## Layout

| Path | Contents |
|---|---|
| `plugin/` | HAL, USB audio, MIDI FIFO |
| `firmware/` | Embedded device firmware |
| `tools/` | MIDI agent and diagnostics |
| `packaging/` | Shared install/remove logic |
| `scripts/` | Build, package, latency |
| `tests/` | Tests without USB hardware |
| `docs/` | Guides |
| `build/`, `dist/` | Generated, ignored by Git |

## Build

On macOS install Xcode Command Line Tools (`xcode-select --install`) and Python 3. Run `make release` at the repository root for tests, Universal builds, ad-hoc signing, installers and package verification. `make build` and `make test` run separately. `make build` also writes the pkg to `dist/`; `make install` installs that pkg on this Mac with `sudo installer` and builds nothing, so the usual cycle is `make build && make install`.

```sh
sh tests/sanitize.sh address
sh tests/sanitize.sh thread
clang --analyze -Xanalyzer -analyzer-output=text -Iplugin   plugin/Audio8DJ.c plugin/usb_engine.c plugin/midi.c tools/a8dj-midid.c
```

## Architecture

The HAL monitors USB presence and publishes the audio device, loading firmware into device RAM when needed. USB buffers persist for the plug-in lifetime and must not be reused before asynchronous completion. Audio slots carry absolute frame and session tags with nonblocking access; invalid data reads as silence. Rate changes use the CoreAudio host's configuration-change procedure.

The per-user MIDI agent creates CoreMIDI ports and exchanges bytes with the HAL through `/tmp/a8dj-midi-tohost` and `/tmp/a8dj-midi-todev`. Real-time USB completions enqueue data rather than perform filesystem IO.

## Latency

Use `bash scripts/set-latency.sh low` (default in this fork), `fast`, `mid` or `safe`. The profile is stored in `/Users/Shared/audio8dj.conf` and the driver re-reads it once no app is using the device (no coreaudiod restart; `--restart` forces one). Fall back to low or safe if a busy USB bus causes dropouts. The DAW's buffer size is a separate setting.

| Profile | Transfers | | Measured round trip |
|---|---|---|---|
| safe | 2 ms × 4 | 192 / 480 | |
| low | 1 ms × 4 | 96 / 240 | 7.5 ms (16) |
| fast | | 72 / 192 | 6.0 ms (16) |

48

On an M3 Pro / macOS 15 (out 1/2 to in 5/6, buffer 64, 5 minutes, Chrome and UA Connect quit) low ran clean at 9.6 ms, mid at 13.5 ms, while fast resynced about 100 times; with Chrome running every profile, upstream's driver too, dropped out. Upstream measured through an out 7/8 (headphone jack) to in 7/8 loopback: fast ran 5 minutes, and at 44.1 / 48 / 96 kHz, without a dropout (5.8 ms at 96 kHz, buffer 32). 1 ms × 2 never schedules in time, so the driver keeps at least 3 ms queued. 0.25 ms of input slack left one frame to spare; 0 starved.

### Loopback measurement

`build/bin/a8dj-loopback` plays a test signal on an output pair, records an input pair, and reports round-trip latency (hardware path and as seen by an app), 1 ms dropout detection and frequency response relative to 1 kHz with coherence. Connect the output to the input with a cable first.

### Fine tuning

| Key | Default | Meaning |
|---|---|---|
| `in_margin_us` | one transfer | |
| `out_margin_us` | 0 | |
| `hw_latency_in_us` | 0 | |
| `hw_latency_out_us` | 0 | |

| `in_nbuf` | | IN reads in flight; no capture latency cost |

`in_nbuf` applies from the next start.

Set `hw_latency_*` from a loopback measurement; the queue lead is already part of the safety offset and must not be added here. While reducing margins, watch the capture-starve, output-starve and clock-error lines in `/tmp/a8dj-status.txt`.

### Diagnostics log

While streaming, `/tmp/a8dj-events.log` records resyncs (per direction, how far past the planned frame, gap length), rearms, clock deviations over 500 µs and filter restarts, plus a one-second summary for any second in which something happened. `t=` is seconds since streaming started. The status file shows the last second's values and the resync split. `bash scripts/set-latency.sh show` prints both.

