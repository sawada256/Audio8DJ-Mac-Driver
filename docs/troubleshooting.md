# Troubleshooting

| Symptom | Check and action |
|---|---|
| Device missing everywhere | Check USB, wait a few seconds, reopen Audio MIDI Setup; try another cable or no hub. `a8dj-ctl status` shows whether the driver sees it. |
| Missing from the menu-bar Sound list | Select it in System Settings → Sound → Output. |
| No MIDI ports | Check Login Items permission and `launchctl print "gui/$(id -u)/de.hn-worx.a8dj.midid"`; log out and back in. |
| MIDI ports exist but no data | Check the DIN cable direction; run `a8dj-ctl midiloop` with OUT cabled to IN. `a8dj-ctl status` shows `ep1Packets` and `midiIn`/`midiOut`. |
| Input mode does not switch | `a8dj-ctl get` must show `known 1`; the front-panel switch may be locked (`lock 1`). |
| Dropouts | First check `a8dj-ctl status` for `foreignClients` (the menu bar app turns yellow and names them): programs that open USB devices, such as Chrome (WebUSB/WebHID/Web MIDI) or UA Connect, delay the audio packets. Measured: with Chrome running every profile drops out, without it `low` ran 5 minutes clean. Quit them. Otherwise increase the DAW buffer, or `bash scripts/set-latency.sh low` (or `safe`); applies once no app uses the device. |
| `undrained-usb-restart-required` or `undrained-link-restart-required` | Quit audio apps and restart system audio (below). This protects USB buffers still owned by pending transfers. |
| `state-file-not-writable` | The driver could not save the input state to `/Users/Shared/hn-audio8dj.state`; it is then only restored until the next audio service restart. |

## Diagnostics

```sh
a8dj-ctl status
bash scripts/set-latency.sh show      # config, /tmp/a8dj-status.txt, event log tail
log show --last 5m --predicate 'eventMessage CONTAINS "Audio8DJ"'
```

`/Users/Shared/audio8dj.conf` also accepts `link_alt=1` to run the idle MIDI link on USB alt setting 1 instead of 0 (for diagnosis; replug to apply).

Restart system audio (interrupts all audio apps):

```sh
sudo killall coreaudiod
```
