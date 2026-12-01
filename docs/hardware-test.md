# Hardware test hn Audio 8 DJ 0.2.0

[Deutsch](hardware-test.de.md)

This protocol answers the open device questions from the design (`PLAN/…-design.md`, section "Am Gerät zu klären") and checks the new features. Each step has a command and the expected result. Please fill in the results table below and report back.

## Preparation

1. Quit DAWs and Traktor.
2. Build and install:
   ```sh
   make build && make install
   ```
   The installer backs up and removes the sawada256 or OpenA8DJ driver if one is installed.
3. Plug in the Audio 8 DJ and wait 5 s.

## Quick test

Cabling: MIDI OUT → MIDI IN, output A 1/2 → input C 5/6, output B 3/4 → input D 7/8. Quit audio apps as well as Chrome and UA Connect (they cause dropouts), turn speakers down (A and B carry a test signal), then:

```sh
make hwtest
```

Checks MIDI without audio, then latency, level and dropouts per route, with a MIDI loop while the audio stream runs. Ends with `all checks passed` or the number of failures. Covers steps 6, 9 and 11.

## Steps

| # | Command / action | Expected |
|---|---|---|
| 0 | `a8dj-ctl usb` (does not open the device) | Interfaces/alt settings with endpoints. **Note:** last line `EP1 (MIDI/control) on alt 0: yes/no`. With `yes` the driver can idle without reserved audio bandwidth |
| 1 | `a8dj-ctl status` | `connected 1`, `midi 1`, `streaming 0`, `firmware` ≠ 0, `uframes 8`, `nbuf 4` (profile `low`), `linkAlt 0` (idle without audio bandwidth; `1` = firmware silent on alt 0, fallback active: please report) |
| 2 | `a8dj-ctl get` | `known 1`, `mode` matching the LED (<img src="assets/dot-green.svg" width="12" height="12" alt="green"> 0 TC vinyl, <img src="assets/dot-yellow.svg" width="12" height="12" alt="yellow"> 1 CD/line, <img src="assets/dot-orange.svg" width="12" height="12" alt="orange"> 2 phono) |
| 3 | Run `a8dj-ctl watch`, press the mode switch on the device | Within ≤ 0.5 s a new block with the changed `mode` appears; one press switches one step |
| 4 | `a8dj-ctl set mode=phono`, then `mode=tc-cd`, then `mode=tc-vinyl` | The LED follows each time. **Note:** do A and B switch together or only one? |
| 5 | `a8dj-ctl set lock=1`, then press the switch on the device | Mode stays (switch locked). Afterwards `a8dj-ctl set lock=0` |
| 6 | MIDI cable from MIDI OUT to MIDI IN, **no** audio app open: `a8dj-ctl midiloop` | `midiloop: 10/10 notes came back` |
| 7 | Unplug and replug the device, `a8dj-ctl get` | The last set mode is active again |
| 8 | Start Traktor, play a deck, `a8dj-ctl set mode=phono` and back | **Note:** audible click or dropout? |
| 9 | While Traktor plays: `a8dj-ctl midiloop` | 10/10 (MIDI during audio) |
| 10 | Quit Traktor, within 1 s `a8dj-ctl midiloop` | 10/10, at most single notes missing (handover ≤ 250 ms) |
| 11 | Output 7/8 (headphones) cabled to input 7/8: `a8dj-loopback --out 7 --in 7 --buffer 32 --seconds 30` at 44.1 / 48 / 96 kHz (`--rate 96000`) | 0 dropouts, 0 resyncs; note the round trip |
| 12 | Put the Mac to sleep, wake it, `a8dj-ctl status` | `connected 1`, `midi 1` |
| 13 | Note `a8dj-ctl raw` in each mode | Raw bytes for the phono gain search: do bytes 1, 2 or 4 change with the situation? |
| 14 | Repeat steps 1–7 and 11 on the Intel Mac with Big Sur | as above |
| 15 | Quit Traktor, press the mode switch on the device, wait 2 s, `a8dj-ctl get` | The mode chosen on the device stays (is not reset) |
| 16 | `a8dj-ctl set mode=phono`, then `sudo killall coreaudiod`, wait 5 s, `a8dj-ctl get`; also `ls -l /Users/Shared/hn-audio8dj.state` | `mode 2`; the file exists (otherwise `bash scripts/set-latency.sh show` reports "state-file-not-writable") |

## Results

| # | Mac / macOS | Result | Note |
|---|---|---|---|
| 0 | | | EP1 on alt 0? |
| 1 | | | |
| 2 | | | |
| 3 | | | |
| 4 | | | A/B together? |
| 5 | | | |
| 6 | | | |
| 7 | | | |
| 8 | | | Click? |
| 9 | | | |
| 10 | | | |
| 11 | | | ms at 44.1 / 48 / 96 |
| 12 | | | |
| 13 | | | Raw bytes |
| 14 | | | |
| 15 | | | |
| 16 | | | File present? |

## If something goes wrong

- `bash scripts/set-latency.sh show` prints the config, status file and event log.
- `log stream --predicate 'eventMessage CONTAINS "Audio8DJ"'` shows the driver logs.
- `a8dj-ctl status` lists programs holding the device under `foreignClients`.
- Back to more relaxed latencies: `bash scripts/set-latency.sh safe`.
