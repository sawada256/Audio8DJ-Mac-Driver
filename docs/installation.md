# Installation, updates and removal

## Install

You need macOS 11 Big Sur or later (Intel or Apple Silicon) and an administrator password. Quit DAWs, Traktor and other audio apps first: installation restarts system audio.

- **pkg:** open `hnAudio8DJ-<version>-unsigned.pkg` and follow Installer.
- **ZIP:** extract the **whole** release ZIP and run `install.command` (or `bash /path/to/install.command` in Terminal). Keep `payload/` and `SHA256SUMS` next to it. `--dry-run` checks hashes and signatures without installing.

Other Audio 8 DJ drivers (sawada256 Audio8DJ-Mac-Driver, OpenA8DJ) are detected, backed up to `/Library/Application Support/hnAudio8DJ/Backups/` and removed, since only one driver can drive the device. `install.command` asks first; the pkg states it on its first page.

The installer adds:

| Path | Purpose |
|---|---|
| `/Library/Audio/Plug-Ins/HAL/hnAudio8DJ.driver` | Audio driver (Core Audio HAL plug-in) |
| `/Library/LaunchAgents/de.hn-worx.a8dj.midid.plist`, `/usr/local/bin/a8dj-midid` | MIDI agent (virtual MIDI ports) |
| `/Applications/hn Audio 8 DJ.app` | Menu bar app |
| `/usr/local/bin/a8dj-ctl`, `/usr/local/bin/a8dj-loopback` | Command-line control and loopback measurement |
| `/Library/Application Support/hnAudio8DJ/` | Install/uninstall script and backups |

The package is ad-hoc signed and not notarized. If macOS blocks it, right-click → Open, or allow it in System Settings → Privacy & Security.

## Select the device

Connect the Audio 8 DJ and wait a few seconds; its firmware is loaded into device RAM (the EEPROM is never written). Select **hn Audio 8 DJ** in Traktor, your DAW or System Settings → Sound. MIDI ports are `hn Audio 8 DJ MIDI In` and `hn Audio 8 DJ MIDI Out`. Existing setups and MIDI mappings made with another driver must be re-assigned once.

## Update

Install the newer release the same way. The previous version is backed up first.

## Remove

```sh
sudo bash '/Library/Application Support/hnAudio8DJ/manage.sh' uninstall
```

or run `uninstall.command` from the release ZIP. This removes the driver, MIDI agent, tools and app and restarts system audio. Latency settings and backups are kept.
