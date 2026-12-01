# hn Audio 8 DJ

[English](README.md) · [日本語](README.ja.md) · [App](docs/app.de.md) · [Kommandozeile](docs/cli.md) · [Hardware-Test](docs/hardware-test.de.md)

Inoffizieller Audio- und MIDI-Treiber für das Native Instruments **Audio 8 DJ** auf macOS 11 Big Sur bis zum aktuellen macOS, für Intel und Apple Silicon. Gedacht für DJing mit Traktor (Timecode-Vinyl/DVS) und Producing (Traktor, Bitwig, Ableton …). Kein offizielles Produkt von Native Instruments.

Fork von [sawada256/Audio8DJ-Mac-Driver](https://github.com/sawada256/Audio8DJ-Mac-Driver) mit:

- **MIDI unabhängig von Audio:** MIDI In/Out läuft, sobald das Gerät angesteckt ist. Es muss keine App Audio streamen.
- **Eingangswahl per Software:** Timecode Vinyl, Timecode CD/Line oder Phono. Dazu Ground Lift pro Modus und eine Sperre für den Schalter am Gerät. Der zuletzt bekannte Zustand wird beim nächsten Anstecken wiederhergestellt.
- **Niedrige Latenz als Standard:** Profil `low` (1 ms × 4 Transfers), gemessen 9,6 ms Roundtrip bei Puffer 64, 5 Minuten ohne Aussetzer (M3 Pro, macOS 15). `fast` (1 ms × 3) gibt es weiter, lief dort aber nicht stabil.
- **Menüleisten-App** „hn Audio 8 DJ“: Status und Eingangswahl im Menü. Im Einstellungsfenster stehen alle Einzelwerte: Ground Lift, Sperre, jeder Latenz-Parameter, Diagnose, Loopback-Messung.
- **Universal Binary** (arm64 + x86_64), ab macOS 11.

## Unterschiede zum Original von sawada256

| | [sawada256/Audio8DJ-Mac-Driver](https://github.com/sawada256/Audio8DJ-Mac-Driver) | hn Audio 8 DJ (dieser Fork) |
|---|---|---|
| macOS | ab 12 Monterey | ab 11 Big Sur |
| Architektur | Universal (arm64 + x86_64), Schwerpunkt Apple Silicon | Universal (arm64 + x86_64), Intel und Apple Silicon |
| MIDI | nur solange eine App Audio streamt | sobald das Gerät angesteckt ist, unabhängig von Audio |
| Eingangswahl (Timecode Vinyl / CD-Line / Phono) | nur am Gerät | auch per Software (App, `a8dj-ctl`), Zustand wird beim Anstecken wiederhergestellt |
| Ground Lift, Sperre des Geräteschalters | – | einstellbar |
| Geräteschalter | Firmware zählt Prellen als mehrere Drücke | Entprellung im Treiber (400 ms) |
| Menüleisten-App | – | Status und Eingangswahl im Menü; Einstellungen für Gerätename, Ground Lift, Sperre, Latenz, Diagnose mit Loopback-Messung; Englisch, Deutsch, Japanisch ([Details](docs/app.de.md)) |
| Kommandozeile | `set-latency.sh`, `a8dj-watch.sh`, `a8dj-loopback` (im Quellcode / ZIP) | zusätzlich `a8dj-ctl` (Status, Eingänge, MIDI-Loop-Test, Gerätename); `a8dj-ctl` und `a8dj-loopback` in `/usr/local/bin` installiert ([Details](docs/cli.md)) |
| Standard-Latenzprofil | `safe` (2 ms × 4, 15,5 ms Roundtrip*) | `low` (1 ms × 4, 9,6 ms Roundtrip*) |
| Diagnose | Statusdatei, Event-Log | zusätzlich `a8dj-ctl status`, Warnung bei fremden USB-Zugriffen (Chrome, UA Connect), `make hwtest` |
| Installer | – | sichert und entfernt andere Audio-8-DJ-Treiber (sawada256, OpenA8DJ) |
| Gerätename | `Audio 8 DJ` | `hn Audio 8 DJ` (Setups und MIDI-Mappings einmal umstellen); pro Gerät über die Seriennummer umbenennbar (App, `a8dj-ctl name`, Config-Datei), MIDI-Ports ziehen mit |
| Sprache von Tools und Installer | Japanisch / Englisch | Englisch |

\* Gemessen auf einem M3 Pro mit macOS 15, 48 kHz, Puffer 64, Ausgang A → Eingang C. Audio-Engine und Firmware-Upload stammen von sawada256; beide Treiber zeigten bei laufendem Chrome dieselben Aussetzer.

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

Beende Google Chrome und UA Connect, während du mit dem Interface arbeitest. Sie halten das Gerät offen und verzögern dessen Audio. Die Menüleisten-App warnt, wenn das passiert ([Details, englisch](docs/troubleshooting.md#other-programs-holding-the-device)).

### App

<img src="docs/assets/app-menu-item.png" width="360" alt="Menu bar menu"> <img src="docs/assets/app-device.png" width="420" alt="Settings window, Device tab">

- **Menüleiste**
  - **Status:**
    - <img src="docs/assets/dot-gray.svg" width="12" height="12" alt="grau"> nicht verbunden
    - <img src="docs/assets/dot-green.svg" width="12" height="12" alt="grün"> verbunden
    - <img src="docs/assets/dot-yellow.svg" width="12" height="12" alt="gelb"> Aussetzer oder Resyncs in den letzten 10 s, oder ein anderes Programm hält das Gerät
  - **Eingangsmodus:** wählst du im Menü.
- **Einstellungen:** Gerätename, Ground Lift, Sperre, Latenz und Diagnose mit Loopback-Messung. Latenzwerte und Name greifen, sobald keine App mehr das Gerät nutzt. Samplerate und Puffergröße stellt die DAW ein.
- **Sprache:** Englisch, Deutsch oder Japanisch, unter Einstellungen → App → Sprache. Standard ist die Sprache von macOS, sonst Englisch. Beim Umschalten startet die App neu, Audio und MIDI laufen weiter.

Alle Ansichten: [docs/app.de.md](docs/app.de.md).

### Kommandozeile

| Befehl | Wirkung |
|---|---|
| `a8dj-ctl status` | Status und Zähler des Treibers, andere Programme am Gerät |
| `a8dj-ctl get` / `set mode=phono` | Eingangsmodus, Ground Lift und Sperre lesen oder ändern |
| `a8dj-ctl watch` | Änderungen live verfolgen (Schalter am Gerät) |
| `a8dj-ctl midiloop` | MIDI-Loopback-Test (Kabel von MIDI OUT nach IN) |
| `a8dj-ctl name ["NAME"]` | Gerätenamen zeigen oder setzen (pro Seriennummer; `--default` für alle) |
| `a8dj-loopback --out 1 --in 5` | Latenz und Aussetzer über ein Kabel messen |
| `bash scripts/set-latency.sh low\|fast\|mid\|safe\|show` | Latenzprofil (`/Users/Shared/audio8dj.conf`) |

```sh
a8dj-ctl set mode=phono lock=1   # Phono auf beiden Decks, Schalter am Gerät sperren
a8dj-ctl name "A8 Live"          # Gerät benennen; MIDI-Ports heißen dann "A8 Live MIDI In/Out"
```

Alle Befehle und Optionen (englisch): [docs/cli.md](docs/cli.md).

### DAWs

Einrichtung mit Screenshots (englisch): [Logic Pro](docs/logic-pro.md). Getestete Hard- und Software: [Kompatibilität (englisch)](docs/compatibility.md).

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

Danke an [sawada256](https://github.com/sawada256/Audio8DJ-Mac-Driver) für den Treiber, auf dem dieser Fork aufbaut, und an [OpenA8DJ](https://github.com/fersantxez/OpenA8DJ) für die Dokumentation der Steuerung des Audio 8 DJ.

Entwicklung: [docs/development.md](docs/development.md) · Design und Plan: [PLAN/](PLAN/) · Änderungen: [CHANGELOG.md](CHANGELOG.md)
