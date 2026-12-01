# hn Audio 8 DJ

[English](README.en.md) · [Japanese (upstream original)](README.ja.md) · [Hardware-Test](docs/hardware-test.md)

Inoffizieller Audio- und MIDI-Treiber für das Native Instruments **Audio 8 DJ** auf macOS 11 Big Sur bis zum aktuellen macOS, für Intel und Apple Silicon. Gedacht für DJing mit Traktor (Timecode-Vinyl/DVS) und Producing (Traktor, Bitwig, Ableton …). Kein offizielles Produkt von Native Instruments.

Fork von [sawada256/Audio8DJ-Mac-Driver](https://github.com/sawada256/Audio8DJ-Mac-Driver) mit:

- **MIDI unabhängig von Audio:** MIDI In/Out läuft, sobald das Gerät angesteckt ist. Es muss keine App Audio streamen.
- **Eingangswahl per Software:** Timecode Vinyl, Timecode CD/Line oder Phono. Dazu Ground Lift pro Modus und eine Sperre für den Schalter am Gerät. Der zuletzt bekannte Zustand wird beim nächsten Anstecken wiederhergestellt.
- **Niedrige Latenz als Standard:** Profil `low` (1 ms × 4 Transfers), gemessen 9,6 ms Roundtrip bei Puffer 64, 5 Minuten ohne Aussetzer (M3 Pro, macOS 15). `fast` (1 ms × 3) gibt es weiter, lief dort aber nicht stabil.
- **Menüleisten-App** „hn Audio 8 DJ“: Status und Eingangswahl im Menü. Im Einstellungsfenster stehen alle Einzelwerte: Ground Lift, Sperre, jeder Latenz-Parameter, Diagnose, Loopback-Messung.
- **Universal Binary** (arm64 + x86_64), ab macOS 11.

## Funktionen

- 8 Eingänge und 8 Ausgänge (Stereo-Paare A–D), 44,1 / 48 / 88,2 / 96 kHz, 24 Bit auf USB-Seite.
- Gerät und MIDI-Ports heißen `hn Audio 8 DJ`, `hn Audio 8 DJ MIDI In` und `hn Audio 8 DJ MIDI Out`.
- Die Firmware wird beim Anstecken in den RAM des Geräts geladen. Das EEPROM wird nicht beschrieben.
- Kanäle C und D sind am Gerät nur Line-Eingänge. Die Eingangswahl betrifft A und B.

## Installation

1. DAWs und Traktor beenden.
2. `hnAudio8DJ-<Version>-unsigned.pkg` öffnen oder das ZIP entpacken und `install.command` ausführen.
3. **Andere Audio-8-DJ-Treiber** (sawada256, OpenA8DJ) werden gesichert und entfernt, weil nur ein Treiber das Gerät bedienen kann. `install.command` fragt vorher nach. Beim pkg weist der Installer darauf hin.
4. Audio 8 DJ anstecken, ein paar Sekunden warten und in der DAW bzw. in Traktor **hn Audio 8 DJ** wählen.
5. Bestehende Traktor- und DAW-Setups und MIDI-Mappings einmal auf den neuen Gerätenamen umstellen.

Das Paket ist ad-hoc signiert und nicht notarisiert. macOS fragt beim ersten Öffnen eventuell nach (Rechtsklick → Öffnen).

Deinstallation: `sudo bash '/Library/Application Support/hnAudio8DJ/manage.sh' uninstall`

## Bedienung

- **Menüleiste:** Der Punkt zeigt den Zustand: grau = nicht verbunden, grün = verbunden, gelb = Aussetzer oder Resyncs in den letzten 10 s. Im Menü wählst du den Eingangsmodus.
- **Einstellungen:** Hier stellst du Ground Lift, Sperre und Latenz ein. Latenzwerte greifen, sobald keine App mehr das Gerät nutzt. Samplerate und Puffergröße stellt die DAW ein.
- **Terminal:** `a8dj-ctl status | get | set mode=phono | watch | midiloop`, siehe `a8dj-ctl` ohne Argumente.
- **Aussetzer:** Google Chrome und UA Connect beenden. Sie halten das Gerät offen und verzögern dessen Audio. Die Menüleisten-App warnt, wenn das passiert ([Details, englisch](docs/troubleshooting.md#other-programs-holding-the-device)).
- **Latenzprofile:** `bash scripts/set-latency.sh low|fast|mid|safe|show`. Die Werte stehen in `/Users/Shared/audio8dj.conf`.

## Aus dem Quellcode bauen

Xcode Command Line Tools und Python 3:

| Befehl | Was er macht |
|---|---|
| `make build` | Baut Treiber, Tools und App nach `build/` und legt das pkg in `dist/` |
| `make install` | Installiert nur das zuletzt gebaute pkg per `sudo installer`, baut nichts |
| `make test` | Nur die Tests, ohne USB-Hardware |
| `make release` | Tests, Build und Paketprüfung (ZIP, pkg, Prüfsummen), für verteilbare Pakete |
| `make hwtest` | Selbsttest am Gerät mit Loopback-Kabeln: MIDI OUT→IN, Ausgang A 1/2→Eingang C 5/6, B 3/4→D 7/8. Prüft MIDI ohne und mit Audio, Latenz, Pegel, Aussetzer |

Üblicher Ablauf:

```sh
make build && make install
```

`make install` zeigt vorher das Build-Datum des pkg an, damit ein vergessenes `make build` auffällt. Fehlt das pkg, bricht es mit „run make build first“ ab. Danach das Gerät neu anstecken.

## Herkunft und Lizenz

Eigener Code und Doku stehen unter [MIT](LICENSE). Das gilt für den Code von sawada256 und für die Ergänzungen dieses Forks. Die eingebettete Firmware ist nicht MIT, siehe [THIRD_PARTY_NOTICES](THIRD_PARTY_NOTICES.md). Die Belegung der Steuerbytes stammt als Protokollwissen aus Linux `snd-usb-caiaq` und OpenA8DJ, Code wurde daraus nicht übernommen.

Entwicklung: [docs/development.md](docs/development.md) · Design und Plan: [PLAN/](PLAN/) · Änderungen: [CHANGELOG.md](CHANGELOG.md)
