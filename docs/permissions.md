# MIDI and macOS permissions

Audio runs in the HAL plug-in inside `coreaudiod`. The virtual MIDI ports come from `a8dj-midid`, a per-user LaunchAgent (`/Library/LaunchAgents/de.hn-worx.a8dj.midid.plist`) that launchd starts at login. It does not use the network.

MIDI works as soon as the Audio 8 DJ is connected; no audio stream is needed. `MIDI In` carries device → Mac, `MIDI Out` carries Mac → device. The virtual ports stay visible without hardware.

If macOS reports a background item, allow it in System Settings → General → Login Items (labels vary by macOS version). Its executable is `/usr/local/bin/a8dj-midid`.

Stop, restart or inspect the MIDI agent (as your login user, not with sudo):

```sh
launchctl bootout "gui/$(id -u)/de.hn-worx.a8dj.midid"
launchctl bootstrap "gui/$(id -u)" /Library/LaunchAgents/de.hn-worx.a8dj.midid.plist
launchctl print "gui/$(id -u)/de.hn-worx.a8dj.midid"
```

Recording apps may need Microphone access under Privacy & Security; grant it to your DAW.

The menu bar app's "start at login" option writes `~/Library/LaunchAgents/de.hn-worx.a8dj.app.plist`.

This is a HAL plug-in, not a kernel or DriverKit extension: no reduced boot security, SIP changes or Full Disk Access are needed.
