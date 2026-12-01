# Menüleisten-App

[English](app.md) · [日本語](app.ja.md)

Die App „hn Audio 8 DJ“ sitzt in der Menüleiste. Sie spricht über die CoreAudio-Properties mit dem Treiber. Beenden oder Neustarten der App unterbricht Audio und MIDI nie. Die Screenshots zeigen die englische Oberfläche.

## Menü

<img src="assets/app-menu-item.png" width="440" alt="Menü: Statuszeile, Eingangsmodi, Einstellungen, Beenden">

- **Status:**
  - <img src="assets/dot-gray.svg" width="12" height="12" alt="grau"> nicht verbunden
  - <img src="assets/dot-green.svg" width="12" height="12" alt="grün"> verbunden
  - <img src="assets/dot-yellow.svg" width="12" height="12" alt="gelb"> Aussetzer oder Resyncs in den letzten 10 s, oder ein anderes Programm hält das Gerät
- **Statuszeile:** Samplerate, Latenzprofil, MIDI-Zustand, Aussetzer seit Start des Streams.
- **Eingangsmodus:** Timecode Vinyl, Timecode CD / Line oder Phono. Gesperrt, bis der Treiber den Zustand des Geräts kennt.

Hält ein anderes Programm das Gerät, nennt das Menü es ([Details, englisch](troubleshooting.md#other-programs-holding-the-device)):

<img src="assets/app-menu-warning.png" width="500" alt="Menü mit Warnung, dass Google Chrome auf das Gerät zugreift">

## Einstellungen

### Gerät

<img src="assets/app-device.png" width="560" alt="Einstellungen, Tab Gerät: Name, Seriennummer, Ground Lift, Sperre">

- **Name:** der eigene Name des Geräts, gespeichert über die Seriennummer (`name.<Seriennummer>=` in `/Users/Shared/audio8dj.conf`). Leer heißt Standardname. Greift, sobald keine App das Gerät nutzt; die MIDI-Ports ziehen mit. Entspricht `a8dj-ctl name "…"`.
- **Eingänge:** Ground Lift pro Eingangsmodus und die Sperre des Schalters am Gerät. Wirkt sofort.

### Latenz

<img src="assets/app-latency.png" width="560" alt="Einstellungen, Tab Latenz: Profil und Einzelwerte">

- **Profil:** `low` (Standard), `fast`, `mid`, `safe` oder eigene Werte. Leere Felder nutzen den Treiber-Standard.
- Gespeichert in `/Users/Shared/audio8dj.conf`; greift, sobald keine App das Gerät nutzt. Samplerate und Puffergröße stellt die DAW ein.

### Diagnose

<img src="assets/app-diagnostics.png" width="560" alt="Einstellungen, Tab Diagnose: Zähler, Ereignis-Log, Loopback-Test">

- **Zähler:** Verbindung, Streaming, MIDI, Firmware, Resyncs, Aussetzer, Clock-Abweichung, MIDI-Fehler. Ziel ist überall null.
- **Ereignis-Log öffnen:** `/tmp/a8dj-events.log`, eine Zeile pro Resync und während des Streamings eine Zusammenfassung pro Sekunde:

  <img src="assets/log-window.png" width="560" alt="Ereignis-Log mit Resync-Zeilen">

  Viele `resync`-Zeilen bedeuten gestörtes USB-Timing, siehe [Troubleshooting (englisch)](troubleshooting.md).
- **Loopback-Test:** misst den Roundtrip über ein Kabel von Ausgang 7/8 auf Eingang 7/8 und bietet den Hardware-Anteil als gemeldete Latenz an. Nur ohne laufende Audio-App, das Testsignal ist hörbar.

### App

<img src="assets/app-settings.png" width="560" alt="Einstellungen, Tab App: Sprache und Start beim Anmelden">

- **Sprache:** System (Standard), English, Deutsch, 日本語. Zum Umschalten startet die App neu, Audio und MIDI laufen weiter.
- **Beim Anmelden starten:** legt einen LaunchAgent in `~/Library/LaunchAgents` an.
