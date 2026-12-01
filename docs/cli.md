# Command line

The installer puts `a8dj-ctl` and `a8dj-loopback` into `/usr/local/bin`. Both talk to the installed driver through CoreAudio; the driver owns the USB interface, so they work while a DAW is running. The release ZIP also contains `set-latency.command` and `watch-status.command` (`scripts/set-latency.sh` and `tools/a8dj-watch.sh` in the source).

Exit codes of `a8dj-ctl`: 0 success, 1 device, property or file error, 2 usage error.

## a8dj-ctl

| Command | What it does |
|---|---|
| `a8dj-ctl status` | Driver status: connection, streaming, MIDI, firmware, latency settings, counters (resyncs, dropouts, MIDI errors), `serial`, `name`, `foreignClients` (other programs holding the device) |
| `a8dj-ctl get` | Input controls: `known`, `mode` (0 TC vinyl, 1 TC CD/line, 2 phono), ground lifts, `lock` |
| `a8dj-ctl raw` | The six raw control bytes |
| `a8dj-ctl set KEY=VALUE …` | Change controls: `mode=tc-vinyl\|tc-cd\|phono`, `liftVinyl=0\|1`, `liftCdLine=0\|1`, `liftPhono=0\|1`, `lock=0\|1`. `mode` alone also applies the ground lift preset of that mode |
| `a8dj-ctl watch` | Prints the controls whenever they change (front-panel switch, app), until Ctrl-C |
| `a8dj-ctl midiloop` | MIDI loopback test: cable MIDI OUT to MIDI IN; sends ten notes and counts how many come back. Needs no audio app |
| `a8dj-ctl usb` | USB interfaces and endpoints per alt setting; read-only, does not open the device |
| `a8dj-ctl name` | Shows the device name and serial number |
| `a8dj-ctl name "A8 Live"` | Names the connected device (by serial number); `""` removes its own name |
| `a8dj-ctl name --default "Studio"` | Name for every device without its own name |

### Examples

```sh
# Is the device there, and is anything disturbing it?
a8dj-ctl status

# Switch deck inputs to phono, lock the front-panel switch
a8dj-ctl set mode=phono
a8dj-ctl set lock=1

# Phono without ground lift
a8dj-ctl set mode=phono liftPhono=0

# Follow the front-panel switch live
a8dj-ctl watch

# Name this device for the live setup
a8dj-ctl name "A8 Live"
```

### Device name

Names are stored in `/Users/Shared/audio8dj.conf`:

```
name=Studio                 # every device without its own name
name.SN-XXXXXXXXXX=A8 Live  # one device, by USB serial number
```

The CoreAudio device and the MIDI ports ("<name> MIDI In/Out") take the name once no app uses the device. Some apps show the new name only after a restart, and some ask once to select the device again because they remember it by name. The CoreAudio UID stays `hnAudio8DJ:0`, and the MIDI ports keep fixed unique IDs.

## a8dj-loopback

Measures through a physical cable from an output pair to an input pair: round-trip latency, dropouts (a steady sine checked every millisecond) and frequency response. Quit audio apps first; the test signal is audible.

```
a8dj-loopback [--out 7] [--in 7] [--buffer 64] [--seconds 30]
              [--rate 48000] [--level -12] [--wav file.raw]
```

Channels are 1-based; the pair `n`, `n+1` is used. Example for a cable from output A (1/2) to input C (5/6):

```sh
a8dj-loopback --out 1 --in 5 --seconds 20
```

The line "round trip as seen by apps" is what a DAW waits. The settings window runs the same test on 7/8 and can adopt the hardware part as reported latency.

## Latency profiles

```sh
bash scripts/set-latency.sh low     # 1 ms x 4 (default)
bash scripts/set-latency.sh fast    # 1 ms x 3, 0.5 ms input slack
bash scripts/set-latency.sh mid     # 2 ms x 3
bash scripts/set-latency.sh safe    # 2 ms x 4, most tolerant
bash scripts/set-latency.sh show    # configuration, live status, event log tail
```

The profile is written to `/Users/Shared/audio8dj.conf` and applies once no app uses the device; `--restart` restarts coreaudiod to apply it at once. The DAW buffer size is separate.

## Watching counters

`bash tools/a8dj-watch.sh` prints a line whenever a driver counter moves (resyncs, starvation, MIDI errors). Run it, reproduce a click, and see which counter ticked. The driver's event log is `/tmp/a8dj-events.log`.

## Hardware self-test (source tree)

With loopback cables (MIDI OUT to IN, output A to input C, output B to input D), `make hwtest` checks MIDI without audio, both audio routes (level, round trip, dropouts) and MIDI during streaming. See [hardware-test.md](hardware-test.md).
