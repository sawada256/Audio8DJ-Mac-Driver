# Troubleshooting

| Symptom | Check and action |
|---|---|
| Device missing everywhere | Check USB, wait a few seconds, reopen Audio MIDI Setup; try another cable or no hub. `a8dj-ctl status` shows whether the driver sees it. |
| Missing from the menu-bar Sound list | Select it in System Settings → Sound → Output. |
| No MIDI ports | Check Login Items permission and `launchctl print "gui/$(id -u)/de.hn-worx.a8dj.midid"`; log out and back in. |
| MIDI ports exist but no data | Check the DIN cable direction; run `a8dj-ctl midiloop` with OUT cabled to IN. `a8dj-ctl status` shows `ep1Packets` and `midiIn`/`midiOut`. |
| New device name not shown | The name applies once no app uses the device. Check `a8dj-ctl name`; restart the DAW if it still shows the old name. Some hosts save the selection by name and ask once for the device again. |
| Input mode does not switch | `a8dj-ctl get` must show `known 1`; the front-panel switch may be locked (`lock 1`). |
| Dropouts | First check `a8dj-ctl status` for `foreignClients` (the menu bar dot turns yellow <img src="assets/dot-yellow.svg" width="12" height="12" alt="yellow"> and the menu names them): programs that open USB devices, such as Chrome (WebUSB/WebHID/Web MIDI) or UA Connect, delay the audio packets. Measured: with Chrome running every profile drops out, without it `low` ran 5 minutes clean. Quit them. Otherwise increase the DAW buffer, or `bash scripts/set-latency.sh low` (or `safe`); applies once no app uses the device. |
| `undrained-usb-restart-required` or `undrained-link-restart-required` | Quit audio apps and restart system audio (below). This protects USB buffers still owned by pending transfers. |
| `state-file-not-writable` | The driver could not save the input state to `/Users/Shared/hn-audio8dj.state`; it is then only restored until the next audio service restart. |

## Other programs holding the device

Some programs keep a USB connection open to every attached device. Their requests delay the driver's isochronous audio packets, which shows up as resyncs ("isochronous I/O request for distant past" in `/tmp/a8dj-events.log`) and audible dropouts. The driver cannot prevent this; it can only report it. In the event log (Settings → Diagnostics → Open event log) it looks like this:

<img src="assets/log-window.png" width="560" alt="Event log full of resync lines">

- **How to see it:** `a8dj-ctl status` lists them under `foreignClients`. The menu bar dot turns yellow <img src="assets/dot-yellow.svg" width="12" height="12" alt="yellow"> and the menu shows e.g. "⚠︎ Google Chrome is accessing the device (dropouts possible)":

  <img src="assets/app-menu-warning.png" width="500" alt="Menu with a warning that Google Chrome is accessing the device">
 `make hwtest` refuses to run while one is present.
- **Known programs:** Google Chrome (its USB service enumerates devices, even without a site using WebUSB) and UA Connect.
- **Measured** on an M3 Pro / macOS 15, 5 minutes per run: with Chrome running, every latency profile resynced and dropped out, upstream's original driver too; with Chrome and UA Connect quit, `low` and `mid` ran without a single resync.
- **What to do:** quit these programs while working with the interface, for live sets and recording in any case.

Chrome can be told to stay away from USB devices, but that changes browser settings, and blocking WebUSB per profile alone did not release the device in our test. If you want to try:

```sh
# Applies to all Chrome profiles; check chrome://policy after restarting Chrome.
defaults write com.google.Chrome DefaultWebUsbGuardSetting -int 2
defaults write com.google.Chrome DefaultWebHidGuardSetting -int 2
# Undo:
defaults delete com.google.Chrome DefaultWebUsbGuardSetting
defaults delete com.google.Chrome DefaultWebHidGuardSetting
```

DevTools' Android device discovery (`chrome://inspect/#devices`, "Discover USB devices") also scans all USB devices; untick it if you use it. `chrome://device-log` shows when Chrome touches the device.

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
