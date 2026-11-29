# hnNiA8DJmacOs – Design

Stand: 2026-11-29 · Status: Entwurf, wartet auf Freigabe

## Zweck und Warum

Ein macOS-Treiber für das Native Instruments **Audio 8 DJ** (USB VID `17cc`, PID `1978`) für den eigenen Live-Einsatz:

- **DJing:** Traktor mit Timecode-Vinyl (DVS).
- **Producing:** Traktor, Bitwig, Ableton und weitere Core-Audio-Apps.
- **Rechner:** Intel-Macs und M3 (Apple Silicon), **macOS 11 Big Sur bis zum aktuellen macOS**.

Der Original-NI-Treiber (2.8.0, Kernel-Extension, nur x86_64) läuft ab macOS 10.15 nicht mehr. Von den beiden Open-Source-Treibern, die es gibt, deckt keiner alles ab:

- **sawada256/Audio8DJ-Mac-Driver:** Er hat den besten Audio-Kern, mit ~6 ms Roundtrip, einer DLL-Clock und Universal-Build ab macOS 12. Es fehlt eine GUI, die Eingangsumschaltung fehlt ganz, und MIDI geht nur bei laufendem Audio.
- **fersantxez/OpenA8DJ:** Er hat ein Control Center mit Eingangsprofilen. Er läuft aber nur auf macOS 26 und Apple Silicon, und sein Ausgangspuffer liegt bei ~64 ms. Für DVS ist das zu träge.

Wir kombinieren das Beste aus beiden.

## Ziele

1. **Möglichst kurze Latenz für den Live-Act.** Standardprofil ist `fast` (1 ms × 3 Transfers, gemessen ~6–6,7 ms Roundtrip).
2. **8 Ein- und 8 Ausgänge** bei 44,1, 48, 88,2 und 96 kHz, 24 Bit auf USB-Seite.
3. **MIDI In/Out unabhängig von Audio.** MIDI läuft, sobald das Gerät angesteckt ist, auch wenn keine App Audio streamt.
4. **Eingangswahl** (TC Vinyl, TC CD/Line, Phono) aus der Software, jeder Hardware-Wert einzeln stellbar.
5. **Menüleisten-App** mit zwei Ebenen. Das Menü zeigt Status und Eingangswahl. Ein Einstellungsfenster enthält alle Einzelwerte.
6. **Universal Binary** (arm64 + x86_64), Mindestversion macOS 11.0.

## Nicht-Ziele

- Keine Samplerate- und Puffergrößen-Einstellung in der App. Das regelt die jeweilige DAW, wie bei jedem Core-Audio-Gerät.
- Keine Software-Signalverarbeitung im Treiber (Gain, Gate, Timecode-Decoding). Traktor kalibriert den Timecode selbst.
- Kein DriverKit/AudioDriverKit. Es bräuchte macOS 12+, Entitlements von Apple und eine bezahlte Signierung.
- Kein Windows, kein Linux.
- Kein Developer-ID-Signing und keine Notarisierung in Version 1. Das ist nachrüstbar, ohne den Treiber umzubauen.
- Keine Unterstützung anderer NI-Geräte (Audio 4 DJ, Audio 6/10 usw.).
- Kein Reverse Engineering der Closed-Source-NI-Treiber.

## Anti-Ziele (wäre ein Fehlschlag, auch wenn es technisch läuft)

- Höhere Latenz als bei sawadas `fast`-Profil heute.
- MIDI fällt aus, wenn eine DAW das Audio-Gerät wechselt oder stoppt.
- Regler in der GUI, die in Hardware oder Treiber nichts bewirken.
- Eine Aktion in der App verursacht Knackser oder Aussetzer im laufenden Set. Latenz-Änderungen dürfen deshalb erst greifen, wenn gerade keine App streamt.

## Randbedingungen

- **Lizenz:** Beide Quellprojekte stehen unter MIT. Copyright-Hinweise von sawada256 bleiben erhalten, OpenA8DJ und Linux `snd-usb-caiaq` werden als Quellen genannt. Die eingebettete Firmware ist **nicht** MIT, deshalb bleiben `THIRD_PARTY_NOTICES.md` und `firmware/README.md` erhalten.
- **USB-Exklusivität:** Das HAL-Plugin läuft in `coreaudiod` und hält das USB-Interface. Die App kann deshalb nicht direkt mit dem Gerät sprechen, alles läuft über den Treiber.
- **Konflikte:** Andere installierte A8DJ-Treiber würden um dasselbe Gerät konkurrieren: `/Library/Audio/Plug-Ins/HAL/Audio8DJ.driver` (sawada) und `OpenA8DJ.driver`. Dazu kommen ihre MIDI-Agenten und LaunchAgents.
- **Lokale Build-Umgebung:** Xcode 26.2 SDK, Apple clang 17.

## Bauweisen (Approaches)

### Grundlage

| | Vorgehen | Bewertung |
|---|---|---|
| **A – Fork von sawada (gewählt)** | `Audio8DJ-Mac-Driver` samt Git-Historie nach `gitRepos/hnNiA8DJmacOs` klonen, sawada als Remote `upstream` behalten, eigene Commits darauf | Kleinster Aufwand. Spätere Fixes von sawada lassen sich per `git merge` übernehmen. Bundle-IDs, Namen und japanische Doku müssen umgestellt werden |
| B – Neues Repo, Code einmalig kopiert | Ein Import-Commit, danach umstrukturieren | Saubere eigene Identität, aber Upstream-Fixes nur noch per Hand |
| C – OpenA8DJ als Basis | sawadas Engine in OpenA8DJ einbauen | Verworfen. OpenA8DJ ist auf macOS 26 und arm64 festgelegt und hat ~93k Zeilen. Wir müssten nach unten portieren |

### Kommunikation zwischen App und Treiber

| | Vorgehen | Bewertung |
|---|---|---|
| **1 – Eigene Core-Audio-Properties (gewählt)** | Der Treiber veröffentlicht eigene Properties am Device. Die App nutzt `AudioObjectGetPropertyData`, `AudioObjectSetPropertyData` und `AudioObjectAddPropertyListener` | Wirkt sofort, kein Polling. Der Treiber meldet Änderungen aktiv, auch wenn jemand den Schalter am Gerät drückt. Etwas mehr Treibercode |
| 2 – Dateien/FIFOs | Die App schreibt Config-Dateien oder Pipes, der Treiber pollt | Verzögerung, Dateirechte in `/tmp`, veraltete Statuswerte |

Ausnahmen, die beim Bestehenden bleiben:

- **Latenzwerte:** Sie bleiben in sawadas Config-Datei `/Users/Shared/audio8dj.conf`, die der Treiber im Leerlauf neu liest. Die App schreibt diese Datei.
- **MIDI:** Der Weg zwischen HAL und MIDI-Agent bleibt sawadas FIFO-Pfad.

## Festgelegtes Design

### Basis-Code (sawada, übernommen)

Übernommen werden der HAL (`plugin/Audio8DJ.c`), die USB-Engine (`plugin/usb_engine.c`) mit DLL-Clock, Resync-Logik und Firmware-Upload, die MIDI-Parser und -Queues, der MIDI-Agent `tools/a8dj-midid.c`, das Loopback-Messtool `tools/a8dj-loopback.c`, die Offline-Tests (`tests/`), das Packaging (pkg/zip) und das Latenz-Skript `scripts/set-latency.sh`.

### Änderung 1 – Big Sur

- Die Mindestversion geht von `12.0` auf `11.0`, in `plugin/build.sh`, `scripts/build.sh` und `tests/`.
- `kIOMainPortDefault` (ab macOS 12) wird durch `MACH_PORT_NULL` ersetzt, an zwei Stellen in `usb_engine.c`.
- **Bereits geprüft:** Mit dieser Änderung baut die Kopie mit `-Werror=unguarded-availability-new` fehlerfrei als Universal-Binary mit `minos 11.0`. Die Tools bauen ohne Änderung. Getestet ist nur das Kompilieren, nicht die Laufzeit auf Big Sur.

### Änderung 2 – Standard-Latenzprofil `fast`

- Ohne Config-Datei startet der Treiber mit `fast` statt `safe`.
- Ein Rückfall auf `safe` bleibt per App oder Skript möglich.

### Änderung 3 – MIDI unabhängig von Audio

- **Heute:** Der MIDI-Empfang hängt an `g.running` (`usb_engine.c:793` und folgende). Beim Stoppen des Streams wird das USB-Interface mitsamt EP1 geschlossen.
- **Neu:** Das USB-Interface und der EP1-Bulk-In-Read (MIDI und Steuerantworten) bleiben offen, **solange das Gerät angesteckt ist** und die Firmware geladen ist. Nur die isochronen Audio-Pipes starten und stoppen mit den Apps.
- **Vorbild:** Der Linux-Treiber `snd-usb-caiaq` startet die EP1-IN-URB beim Probe, unabhängig vom PCM-Start.
- Der MIDI-Agent und die virtuellen Ports bleiben wie bei sawada.

### Änderung 4 – Gerätesteuerung (Eingänge)

Die Steuerbytes stammen aus Linux `snd-usb-caiaq` (`control.c`, `device.c`) und decken sich mit OpenA8DJ. Gesendet wird `EP1_CMD_WRITE_IO` mit dem vollständigen 6-Byte-Zustand. Gelesen wird `EP1_CMD_READ_IO`, die Antwort ist derselbe Zustand.

| Byte/Bit | Bedeutung | Werte |
|---|---|---|
| Byte 0 | Eingangsmodus | 0 = TC Vinyl, 1 = TC CD/Line, 2 = Phono |
| Byte 1, 2, 4 | unbekannt, Linux erzwingt 2, 3, 2 | fest |
| Byte 3 Bit 0 | Ground Lift bei TC Vinyl | 0/1 |
| Byte 3 Bit 1 | Ground Lift bei TC CD/Line | 0/1 |
| Byte 3 Bit 2 | Ground Lift bei Phono | 0/1 |
| Byte 5 Bit 0 | Software Lock (sperrt den Modus-Schalter am Gerät) | 0/1 |

Ablauf:

- Beim Anstecken liest der Treiber den Zustand mit `READ_IO` und setzt die Bytes 1, 2 und 4 wie unter Linux.
- Danach spiegelt er den Zustand als Custom Properties: Eingangsmodus, drei Ground-Lift-Werte, Software Lock und die Rohbytes (nur lesbar, für Diagnose).
- Antworten auf `READ_IO`, die von selbst kommen (zum Beispiel nach einem Druck auf den Schalter am Gerät), aktualisieren die Properties und lösen eine Property-Änderung aus.
- **Ground-Lift-Vorgabe** beim Moduswechsel durch die App wie bei OpenA8DJ: TC Vinyl → Lift TC Vinyl an, CD/Line → Lift CD/Line an, Phono → Lift Phono an. Jedes Bit bleibt danach einzeln überschreibbar.
- **Der zuletzt bekannte Zustand gewinnt (Entscheidung des Nutzers):** Wird der Zustand per App gesetzt oder am Gerät umgeschaltet, sobald der Treiber das mitbekommt, speichert der Treiber ihn. Beim nächsten Anstecken setzt er ihn wieder, auch nach einem Neustart von `coreaudiod` oder des Rechners. Handbedienung wird also nie still überschrieben. Ausnahme: Erkennt der Treiber Schalteränderungen nicht (siehe „Am Gerät zu klären“, Punkt 2) und gibt es kein Polling, kann er die letzte Handbedienung nicht kennen. Dann übernimmt er beim Anstecken den Gerätezustand und erzwingt nichts.
- Speicherort des Zustands: Entscheidung des Builders, zum Beispiel neben `audio8dj.conf`.

### Änderung 5 – Status-Properties

Nur lesbar:

- Verbunden ja/nein und Firmware-Version
- Aktuelle Samplerate, Streaming ja/nein
- Aktives Latenzprofil und Einzelwerte
- MIDI aktiv
- Zähler: Resyncs IN/OUT, Capture-Starve, Output-Starve, maximale Clock-Abweichung, MIDI-Sendefehler

Die Werte stammen aus den Zählern, die sawadas Engine bereits führt. Die Statusdatei `/tmp/a8dj-status.txt` und das Event-Log `/tmp/a8dj-events.log` bleiben für die Diagnose.

### Änderung 6 – Menüleisten-App

Swift + AppKit (`NSStatusItem`), Universal, ab macOS 11. SwiftUI `MenuBarExtra` scheidet aus, weil es macOS 13 voraussetzt.

```
Menüleiste
 ├ Status: verbunden · 48 kHz · fast · MIDI aktiv · 0 Aussetzer
 ├ Eingang:  ◉ TC Vinyl  ○ TC CD/Line  ○ Phono
 ├ Einstellungen…
 └ Beenden

Einstellungsfenster
 ┌ Eingänge ──────────────────────────────────────┐
 │ Ground Lift bei TC Vinyl / CD-Line / Phono  [x][ ][ ] │
 │ Schalter am Gerät sperren                   [ ]       │
 ├ Latenz ────────────────────────────────────────┤
 │ Profil ◉ fast ○ low ○ mid ○ safe ○ eigene              │
 │ Einzelwerte: Transfergröße, Transfers in Flug, IN extra,│
 │ Eingangs-/Ausgangs-Reserve, HW-Latenz in/out           │
 │ Hinweis: greift, sobald keine App mehr streamt         │
 ├ Diagnose ──────────────────────────────────────┤
 │ Zähler (s. Änderung 5) · [Event-Log öffnen] · [Loopback-Test…] │
 └────────────────────────────────────────────────┘
```

- Die Eingangswahl schaltet sofort über Custom Properties.
- Die Latenzwerte schreibt die App in `audio8dj.conf`. Profile füllen nur die Felder vor. Eine Einzeländerung schaltet auf „eigene“.
- Das Icon zeigt den Zustand: grau = nicht verbunden, grün = verbunden, gelb = Aussetzer in den letzten 10 s.
- Start beim Login ist optional, über LaunchAgent oder Login Item.
- Die Felder für Latenz-Einzelwerte richten sich nach den Keys, die sawadas Treiber liest (`nbuf`, Transfergröße, `in_nbuf`, `in_margin_us`, `out_margin_us`, `hw_latency_in_us`, `hw_latency_out_us`). Kein Feld ohne Gegenstück im Treiber.

### Änderung 7 – Identität und Installer

- **Eigener Name (Entscheidung des Nutzers).** Er gilt durchgängig, also auch für Core-Audio-Name, UID und MIDI-Ports, damit es keine Verwechslung mit sawada oder OpenA8DJ gibt:
  - Audio-Gerät `hn Audio 8 DJ`, UID `hnAudio8DJ:0`
  - MIDI-Ports `hn Audio 8 DJ MIDI In` und `hn Audio 8 DJ MIDI Out`
  - Bundle-IDs mit Präfix `de.hn-worx.a8dj.*` (Treiber, MIDI-Agent, App), dazu passend die Pfade und LaunchAgents
  - Konkrete Schreibweise des Namens: mein Vorschlag, noch zu bestätigen
- Bestehende DAW-Setups und Controller-Mappings müssen einmal neu auf diesen Namen zugewiesen werden.
- Zwei A8DJ-Treiber können nicht gleichzeitig dasselbe USB-Gerät bedienen. Der Installer erkennt deshalb sawadas und OpenA8DJs Treiber und Agenten, warnt deutlich, entfernt sie auf Bestätigung und startet `coreaudiod` neu. Lehnt der Nutzer ab, bricht die Installation ab.
- Ad-hoc-signiertes `.pkg` wie bei sawada.
- Die Doku wird auf Deutsch und Englisch umgestellt, die japanische Doku bleibt im `upstream`-Zweig.

## Weitere Entscheidungen (nach Builder-Check)

- **Merge-Fähigkeit mit upstream hat Vorrang (meine Entscheidung, weil Ansatz A genau dafür gewählt wurde).** Eingriffe in `usb_engine.c` und `Audio8DJ.c` bleiben klein. Neue Logik (Steuerzustand, Custom Properties, EP1-Lebenszyklus) kommt nach Möglichkeit in neue Dateien. Wir benennen keine Dateien um und machen keinen Massen-Umbau.
- Die japanischen Texte in Status-Datei und Event-Log übersetzen wir nicht. Die App liest die Werte über Properties und nicht über die Textdatei.
- **Loopback-Test aus der App (meine Entscheidung):** Der Knopf ist nur aktiv, wenn keine andere App das Gerät nutzt, denn das Testsignal auf Ausgang 7/8 wäre im Set hörbar. Die App zeigt das Ergebnis an. Ein Knopf „Als HW-Latenz übernehmen“ schreibt `hw_latency_in_us` und `hw_latency_out_us`, automatisch passiert nichts.
- **Tests am Gerät macht der Nutzer.** Der Builder liefert dafür Prüf-Builds und Skripte mit klarer Anleitung und eindeutiger Ausgabe. Die Fragen unter „Am Gerät zu klären“ kommen als Spike an den Anfang. Bis die Ergebnisse da sind, arbeitet der Builder an Teilen, die nicht davon abhängen: Big-Sur-Build, Umbenennung, Installer und Gerüst der App.

## Am Gerät zu klären (erste Schritte der Umsetzung)

1. Gilt der Eingangsmodus (Byte 0) für A und B gemeinsam oder lassen sie sich getrennt schalten? Traktor zeigt zwei Menüs, Linux kennt nur ein Byte. Falls getrennt möglich, bekommen A und B je eine eigene Auswahl.
2. Meldet das Gerät eine Änderung am Hardware-Schalter von selbst (unsolicited `READ_IO`, eventuell erst nach `EP1_CMD_AUTO_MSG`)? Falls nicht, liest der Treiber den Zustand im Leerlauf alle ~500 ms per `READ_IO` nach.
3. Knackt oder bricht ein Moduswechsel während des Streamings ab? Falls ja, warnt die App vor dem Umschalten.
4. Ist die Phono-Gain-Stufe aus dem NI Settings Tool über Byte 1, 2 oder 4 steuerbar? Nur wenn ja, bekommt sie einen Regler.
5. Hat EP1 dauerhaft offen Nebenwirkungen auf Sleep/Wake oder den Stromverbrauch?
6. Läuft alles zur Laufzeit auf Big Sur (Intel) und dem aktuellen macOS (M3)? Samplerates, `fast`-Profil mit Loopback-Messung, MIDI ohne Audio, Hot-Plug.

## Dem Builder überlassen

- Interne Struktur des Codes, die genauen Property-Selektoren (FourCC) und das Datenformat der Properties.
- Aufbau des Xcode- bzw. Build-Setups für die Swift-App, solange `make build` alles baut.
- Testumfang über die bestehenden Offline-Tests hinaus. Mindestens: Unit-Test für das Kodieren und Dekodieren des Steuerzustands und ein Test, dass MIDI-Init ohne Stream-Start läuft (Mock).
