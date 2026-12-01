# Plan: Gerätename pro Seriennummer änderbar

Stand: 2026-12-01, Branch `hn/0.3.0`. Umgesetzt (Schritte 1–8), Hardware-Test offen. Umsetzung per TDD (erst roter Test, dann Fix, dann `make test`, `bash tests/sanitize.sh`, `make release`), ein Commit pro Schritt.

## Ziel

- Der Name des Geräts in CoreAudio und die MIDI-Ports lassen sich ändern, ohne neu zu bauen.
- Der Name gilt pro Seriennummer, damit verschiedene Geräte, zum Beispiel für Live und Studio, ihren eigenen Namen behalten.
- Die CoreAudio-UID `hnAudio8DJ:0` bleibt, damit DAWs ihre Zuordnung behalten.
- Mehrere Geräte gleichzeitig sind kein Ziel. Das Format soll das später aber nicht verbauen.

## Format in `/Users/Shared/audio8dj.conf`

```
name=hn Audio 8 DJ            # default for every device
name.SN-KT9FS65MTQ=A8 Live    # per serial number, wins over name=
```

- Die Seriennummer kommt aus `USB Serial Number` (Beispiel: `"SN-KT9FS65MTQ   "`). Leerzeichen am Ende werden abgeschnitten.
- Beim Wert werden Leerzeichen am Anfang und am Ende abgeschnitten. Höchstens 63 Bytes (UTF-8), danach wird gekürzt, ohne ein Zeichen zu zerteilen.
- Ein `=` im Wert ist erlaubt, weil nur am ersten `=` getrennt wird.
- Bei mehreren gleichen Schlüsseln gilt die letzte Zeile, wie bei den Latenz-Schlüsseln.
- Ist der Wert leer oder fehlt der Schlüssel, gilt der Standardname „hn Audio 8 DJ“.

## Schritte

1. **Seriennummer lesen** (`plugin/usb_engine.c`): `ReadyDeviceID` liest `USB Serial Number` des bereiten Geräts. `A8DJ_Stats` bekommt `char serial[32]`, und der Status zeigt es unter `serial`.
   Test: In `tests/usb_lifecycle_test.c` liefert ein Fake-Gerät eine Seriennummer mit Leerzeichen am Ende, im Status steht sie ohne diese Leerzeichen.
2. **Namen auflösen und schreiben**: neuer Header `plugin/device_name_inc.h` nach dem Muster von `midi_parser_inc.h`, den der Treiber und `a8dj-ctl` beide einbinden. Er enthält zwei reine Funktionen ohne Dateizugriff:
   - `A8DJ_ResolveName(const char *configText, const char *serial, char *out, size_t size)`
   - `A8DJ_RenderName(const char *configText, const char *key, const char *name, char *out, size_t size)`: ersetzt die Zeile `key=` oder hängt sie an. Ist `name` leer, entfällt die Zeile. Alle anderen Zeilen bleiben unverändert.
   Tests für Resolve: Standardname ohne Datei; `name=`; `name.<serial>=` gewinnt; ein fremdes Gerät bekommt den Standard; Kommentarzeilen; leerer Wert; letzte Zeile gewinnt; `=` im Wert; Kürzung bei 63 Bytes mit Umlaut an der Grenze.
   Tests für Render: ersetzen, anhängen, entfernen, doppelte Zeilen fallen zu einer zusammen, fremde Zeilen und Kommentare bleiben, eine Datei ohne Zeilenumbruch am Ende.
3. **Name in CoreAudio** (`plugin/Audio8DJ.c`):
   - `kAudioObjectPropertyName` liefert den aufgelösten Namen statt `kDeviceName`.
   - Der Presence-Worker löst den Namen neu auf, wenn sich die Datei oder die Seriennummer ändert. Das gilt auch mitten im Stream, weil der Name die Audio-Geometrie nicht berührt. Danach schickt er `PropertiesChanged` für `kAudioObjectPropertyName` über `gNotifyQueue`.
   - Ohne Gerät bleibt der zuletzt bekannte Name stehen.
   - Test: Nach dem Ändern der Datei kommt genau eine Benachrichtigung, und die Property liefert den neuen Namen.
4. **MIDI-Ports** (`tools/a8dj-midid.c`):
   - `a8dj-midid` liest den Gerätenamen über die UID aus CoreAudio. So gibt es nur eine Stelle, die den Namen auflöst.
   - Die Ports heißen „<Name> MIDI In“ und „<Name> MIDI Out“. Ändert sich der Name, benennt der Listener die Endpoints über `MIDIObjectSetStringProperty` um.
   - Beide Ports bekommen eine feste `kMIDIPropertyUniqueID`.
   - Prüfung: auf der Hardware.
5. **Ports über die ID finden** (`tools/a8dj-ctl.c`): `midiloop` sucht die Ports über die feste ID statt über den Namen. Das betrifft auch `make hwtest`.
   Test: `tests/selftest_test.sh` bleibt grün.
6. **CLI** (`tools/a8dj-ctl.c`):
   - `a8dj-ctl name` zeigt den aktuellen Namen und die Seriennummer.
   - `a8dj-ctl name "A8 Live"` setzt `name.<serial>=` für das angeschlossene Gerät. Ohne Gerät gibt es eine Fehlermeldung mit dem Hinweis auf `--default`.
   - `a8dj-ctl name --default "…"` setzt `name=`.
   - `a8dj-ctl name ""` (oder `--default ""`) entfernt die Zeile.
   - Geschrieben wird über `A8DJ_RenderName`, atomar über eine temporäre Datei und `rename`.
   - Test: Die Argumentbehandlung prüft eine Shell-Probe gegen eine temporäre Config (Umgebungsvariable `A8DJ_CONF` nur für Tests). Das Rendern selbst ist durch die Tests aus Schritt 2 abgedeckt.
7. **App**:
   - `ConfigFile.swift` bekommt `name(for serial:in:)` und `renderName(_:for:preserving:)`. Andere Zeilen bleiben erhalten, auch der `name=` für alle Geräte.
   - Im Settings-Fenster gibt es das Feld „Gerätename“ für das angeschlossene Gerät, mit der Seriennummer als Hinweis daneben. Ist kein Gerät angeschlossen, ist das Feld deaktiviert. Ein leeres Feld entfernt die Zeile.
   - Swift-Tests für Parsen und Schreiben, mit einer fremden Seriennummer und einem Default, die beide erhalten bleiben müssen.
8. **Doku**:
   - README (en, de, ja) und der Kommentar zum Config-Format in `usb_engine.c` bekommen die neuen Schlüssel und den Befehl `a8dj-ctl name`.
   - `docs/troubleshooting.md` bekommt den Hinweis, dass manche DAWs den neuen Namen erst nach einem Neustart zeigen.

## Annahmen, bitte bestätigen

- `a8dj-midid` liest den Namen aus CoreAudio statt aus der Datei. Folge: Ist der Treiber nicht geladen, heißen die Ports wie der Standardname.

## Offen

- Ob Traktor, Bitwig und Ableton die Namensänderung live übernehmen, ist ungetestet.
