# Hardware-Test hn Audio 8 DJ 0.2.0

[English](hardware-test.md)

Dieses Protokoll klärt die offenen Gerätefragen aus dem Design (`PLAN/…-design.md`, Abschnitt „Am Gerät zu klären“) und prüft die neuen Funktionen. Jeder Schritt hat einen Befehl und das erwartete Ergebnis. Bitte die Ergebnisse unten in die Tabelle eintragen und zurückmelden.

## Vorbereitung

1. DAWs und Traktor beenden.
2. Bauen und installieren:
   ```sh
   make build && make install
   ```
   Ist der sawada- oder OpenA8DJ-Treiber installiert, vorher entfernen. Ab 0.2.0 übernimmt das der Installer selbst (Task 9).
3. Audio 8 DJ anstecken und 5 s warten.

## Schnelltest

Kabel: MIDI OUT → MIDI IN, Ausgang A 1/2 → Eingang C 5/6, Ausgang B 3/4 → Eingang D 7/8. Audio-Apps sowie Chrome und UA Connect beenden (sie verursachen Aussetzer), Lautsprecher leise (auf A und B liegt Testsignal), dann:

```sh
make hwtest
```

Prüft MIDI ohne Audio, dann je Strecke Latenz, Pegel und Aussetzer, mit MIDI-Loop während des Audiostroms. Am Ende `all checks passed` oder die Zahl der Fehler. Er deckt die Schritte 6, 9 und 11 ab.

## Schritte

| # | Befehl / Aktion | Erwartet |
|---|---|---|
| 0 | `a8dj-ctl usb` (öffnet das Gerät nicht) | Liste der Interfaces/Alt-Settings mit Endpunkten. **Notieren:** letzte Zeile `EP1 (MIDI/control) on alt 0: yes/no`. Bei `yes` kann der Treiber im Leerlauf ohne reservierte Audio-Bandbreite laufen |
| 1 | `a8dj-ctl status` | `connected 1`, `midi 1`, `streaming 0`, `firmware` ≠ 0, `uframes 8`, `nbuf 4` (Profil `low`), `linkAlt 0` (Leerlauf ohne Audio-Bandbreite; `1` = Firmware antwortet auf alt 0 nicht, Rückfall aktiv: bitte melden) |
| 2 | `a8dj-ctl get` | `known 1`, `mode` passend zur LED (<img src="assets/dot-green.svg" width="12" height="12" alt="grün"> 0 TC Vinyl, <img src="assets/dot-yellow.svg" width="12" height="12" alt="gelb"> 1 CD/Line, <img src="assets/dot-orange.svg" width="12" height="12" alt="orange"> 2 Phono) |
| 3 | `a8dj-ctl watch` laufen lassen, Modus-Schalter am Gerät drücken | Innerhalb von ≤ 0,5 s erscheint ein neuer Block mit geändertem `mode` |
| 4 | `a8dj-ctl set mode=phono`, dann `mode=tc-cd`, dann `mode=tc-vinyl` | LED wechselt jeweils. **Notieren:** Wechseln A und B gemeinsam oder nur einer? |
| 5 | `a8dj-ctl set lock=1`, dann Schalter am Gerät drücken | Modus bleibt (Schalter gesperrt). Danach `a8dj-ctl set lock=0` |
| 6 | MIDI-Kabel von MIDI OUT nach MIDI IN, **keine** Audio-App offen: `a8dj-ctl midiloop` | `midiloop: 10/10 notes came back` |
| 7 | Gerät ab- und wieder anstecken, `a8dj-ctl get` | Der zuletzt gesetzte Modus ist wieder aktiv |
| 8 | Traktor starten, Deck spielen lassen, `a8dj-ctl set mode=phono` und zurück | **Notieren:** hörbares Knacken oder Aussetzer? |
| 9 | Während Traktor läuft: `a8dj-ctl midiloop` | 10/10 (MIDI während Audio) |
| 10 | Traktor beenden, innerhalb 1 s `a8dj-ctl midiloop` | 10/10, höchstens einzelne fehlen (Übergabe ≤ 250 ms) |
| 11 | Ausgang 7/8 (Kopfhörer) per Kabel auf Eingang 7/8: `a8dj-loopback --out 7 --in 7 --buffer 32 --seconds 30` bei 44,1 / 48 / 96 kHz (`--rate 96000`) | 0 Aussetzer, 0 Resyncs; Roundtrip notieren |
| 12 | Mac in den Ruhezustand, aufwecken, `a8dj-ctl status` | `connected 1`, `midi 1` |
| 13 | `a8dj-ctl raw` bei jedem Modus notieren | Rohbytes für die Phono-Gain-Suche: Ändern sich Byte 1, 2 oder 4 je nach Situation? |
| 14 | Schritte 1–7 und 11 auf dem Intel-Mac mit Big Sur wiederholen | wie oben |
| 15 | Traktor beenden, dann Modus-Schalter am Gerät drücken, 2 s warten, `a8dj-ctl get` | Der am Gerät gewählte Modus bleibt (wird nicht zurückgesetzt) |
| 16 | `a8dj-ctl set mode=phono`, dann `sudo killall coreaudiod`, 5 s warten, `a8dj-ctl get`; zusätzlich `ls -l /Users/Shared/hn-audio8dj.state` | `mode 2`; die Datei existiert (sonst zeigt `bash scripts/set-latency.sh show` „state-file-not-writable“) |

## Ergebnisse

| # | Mac / macOS | Ergebnis | Notiz |
|---|---|---|---|
| 0 | | | EP1 auf alt 0? |
| 1 | | | |
| 2 | | | |
| 3 | | | |
| 4 | | | A/B gemeinsam? |
| 5 | | | |
| 6 | | | |
| 7 | | | |
| 8 | | | Knacken? |
| 9 | | | |
| 10 | | | |
| 11 | | | ms bei 44,1 / 48 / 96 |
| 12 | | | |
| 13 | | | Rohbytes |
| 14 | | | |
| 15 | | | |
| 16 | | | Datei vorhanden? |

## Bei Problemen

- `bash scripts/set-latency.sh show` zeigt Config, Status-Datei und Event-Log.
- `log stream --predicate 'eventMessage CONTAINS "Audio8DJ"'` zeigt die Treiber-Logs.
- Zurück zu ruhigeren Latenzen: `bash scripts/set-latency.sh safe`.
