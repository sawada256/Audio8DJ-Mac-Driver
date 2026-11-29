# hnNiA8DJmacOs Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Fork von sawadas Audio8DJ-Mac-Driver. MIDI läuft unabhängig von Audio, die Eingänge (TC Vinyl, CD/Line, Phono) sind per Software schaltbar, Standardprofil ist `fast`, die Mindestversion ist Big Sur (Universal). Dazu kommt eine Menüleisten-App.

**Architecture:** Der HAL-Treiber (C, in `coreaudiod`) bleibt alleiniger USB-Besitzer. Neu ist ein „Device Link“: Solange kein Audio läuft, hält er Interface und EP1 offen (MIDI und Steuerbefehle). Beim Audio-Start übergibt er an den bestehenden Streaming-Pfad. Die App spricht über zwei Custom Properties (CFDictionary) mit dem Treiber. Latenzwerte schreibt sie weiter in `audio8dj.conf`.

**Tech Stack:** C11, CoreAudio AudioServerPlugIn, IOKit IOUSBLib, CoreMIDI, Swift 5 + AppKit (ohne Xcode-Projekt, `swiftc`), bash und python3 für das Packaging.

**Spec:** `PLAN/2026-11-29-hnNiA8DJmacOs-design.md`

## Global Constraints

- Deployment target `11.0` für alle Binaries. Gebaut wird `-arch arm64 -arch x86_64`, der Treiber zusätzlich mit `-Werror=unguarded-availability-new`.
- Names:
  - Audio-Gerät `hn Audio 8 DJ`, UID `hnAudio8DJ:0`, Model-UID `hnAudio8DJ:Model`, Box-UID `hnAudio8DJ:Box`
  - MIDI-Ports `hn Audio 8 DJ MIDI In` und `hn Audio 8 DJ MIDI Out`
  - Bundle-ID-Präfix `de.hn-worx.a8dj.` (`.driver`, `.midid`, `.app`, `.installer`)
  - Bundle `hnAudio8DJ.driver`
- Merge-Fähigkeit mit `upstream`:
  - Keine Datei von sawada umbenennen und keinen Massen-Umbau.
  - Neue Logik gehört in neue Dateien. Neue Engine-Logik mit Zugriff auf `g` liegt in `plugin/device_link_inc.h`, das am Ende von `usb_engine.c` per `#include` eingebunden wird (Muster wie bei `midi_parser_inc.h`).
- Kein Code im RT-Pfad (EP1- oder ISO-Completion) darf blockieren, allozieren oder Dateien anfassen.
- Copyright von sawada256 (MIT) und `THIRD_PARTY_NOTICES.md` sowie `firmware/README.md` bleiben unverändert erhalten.
- Code, Kommentare und Commits auf Englisch, Einrückung 4 Spaces. Die Doku ist zweisprachig (de/en).
- Commit-Messages enden mit `Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>`.

## Review Focus

1. **Audio-Start oder -Stop während MIDI-Verkehr.** Erwartet: Es gibt keinen Absturz und kein Use-after-free auf `g.intf`. Die MIDI-Lücke bei der Übergabe ist auf ≤ 1 Presence-Tick plus Open-Zeit begrenzt. Abgedeckt durch Task 5, `TestLinkHandover`.
2. **Abziehen des Geräts bei offenem Link (ohne Audio).** Erwartet: Der Link baut ab, beim erneuten Anstecken baut er wieder auf. Kein Hängenbleiben in `CFRunLoopRun`. Abgedeckt durch Task 5, `TestLinkDownWithoutDevice`.
3. **`READ_IO`-Antwort mitten im MIDI-Strom.** Erwartet: Sie landet nicht im MIDI-Ring, MIDI-Bytes landen nicht im Steuerzustand. Abgedeckt durch Task 5, `TestReadIoDispatch`.
4. **App setzt ungültige Werte** (mode = 7, falscher Typ). Erwartet: Der Treiber lehnt mit `kAudioHardwareIllegalOperationError` ab, das Gerät bekommt nichts. Abgedeckt durch Task 6, `TestControlPropertyRejectsBadInput`.
5. **Config-Datei mit unbekannten Zeilen oder Kommentaren, App speichert.** Erwartet: Unbekannte Zeilen bleiben erhalten. Abgedeckt durch Task 8, `config_file_test`.

---

### Task 0: Fork anlegen

**Files:**
- Create: `gitRepos/hnNiA8DJmacOs/` (Klon von `../../Audio8DJ-Mac-Driver`, `PLAN/` bleibt erhalten)

- [ ] **Step 1:** `PLAN/` in den Scratchpad verschieben, dann `git clone /Users/tobias/hn-worx/Projekte/NI-Audio8DJ-Drivers/Audio8DJ-Mac-Driver gitRepos/hnNiA8DJmacOs`.
- [ ] **Step 2:** `git remote rename origin local-sawada`, dann `git remote add upstream https://github.com/sawada256/Audio8DJ-Mac-Driver`. Danach den Branch `main` anlegen bzw. prüfen, dass er existiert.
- [ ] **Step 3:** `PLAN/` zurückkopieren, dann `git add PLAN && git commit -m "docs: add design and implementation plan"`.
- [ ] **Step 4:** `make test` ausführen. Erwartet: alle Tests PASS (Baseline).

### Task 1: Big Sur und Universal

**Files:**
- Modify: `plugin/build.sh`, `scripts/build.sh`, `tests/Makefile`: `-mmacosx-version-min=11.0`, im Treiber-Build zusätzlich `-Werror=unguarded-availability-new`
- Modify: `plugin/usb_engine.c:466,508`: `kIOMainPortDefault` wird zu `MACH_PORT_NULL`, mit Kommentar `// MACH_PORT_NULL == default main port; kIOMainPortDefault needs macOS 12`
- Modify: `packaging/install.command`: Prüfung `major -lt 11`. Dieselbe Mindestversion (11.0) in der `Distribution.xml`-Erzeugung von `scripts/package.py`, falls dort vorhanden.

- [ ] **Step 1:** Änderungen vornehmen.
- [ ] **Step 2:** `make test && make build` ausführen. Erwartet: PASS, keine Warnungen zur Verfügbarkeit.
- [ ] **Step 3:** `xcrun vtool -show-build build/Audio8DJ.driver/Contents/MacOS/Audio8DJ` ausführen. Erwartet: zweimal `minos 11.0`, `lipo -archs` zeigt `x86_64 arm64`.
- [ ] **Step 4:** Commit `build: target macOS 11 Big Sur`.

### Task 2: Eigene Identität

**Files:**
- Modify: `plugin/Audio8DJ.c:24-28`: UIDs und Name gemäß Global Constraints. Manufacturer bleibt `Native Instruments`.
- Modify: `plugin/Info.plist`:
  - `CFBundleIdentifier` wird `de.hn-worx.a8dj.driver`, `CFBundleName` wird `hnAudio8DJ`.
  - Factory-UUID neu erzeugen (`uuidgen`), in `CFPlugInFactories` und `CFPlugInTypes`.
  - Version `0.2.0`.
- Modify: `plugin/build.sh`: Bundle `../build/hnAudio8DJ.driver`.
- Modify: `tools/a8dj-midid.c:123-125`: Client `hn Audio 8 DJ`, Ports gemäß Global Constraints.
- Rename (eigene Datei, nicht von sawada): `packaging/com.sawada.audio8dj.midid.plist` wird zu `packaging/de.hn-worx.a8dj.midid.plist`. Label `de.hn-worx.a8dj.midid`.
- Modify: `packaging/manage.sh`, `packaging/install.command`, `packaging/uninstall.command`, `scripts/package.py`, `tests/package_test.py`:
  - Pfade `/Library/Audio/Plug-Ins/HAL/hnAudio8DJ.driver`, `/Library/Application Support/hnAudio8DJ`, LaunchAgent-Label wie oben.
  - Paketname `hnAudio8DJ-<VERSION>`, `IDENTIFIER = 'de.hn-worx.a8dj.installer'`.
- Modify: `VERSION` wird `0.2.0`.
- Test: `tests/lifecycle_test.c`, falls es Name oder UID prüft, auf die neuen Werte anpassen.

- [ ] **Step 1:** Tests anpassen, die Namen oder Pfade prüfen (`tests/package_test.py`, `tests/lifecycle_test.c`), und `make test` ausführen. Erwartet: FAIL an den Namen.
- [ ] **Step 2:** Umbenennung durchführen.
- [ ] **Step 3:** `make release` ausführen. Erwartet: PASS, `dist/hnAudio8DJ-0.2.0*.pkg` und `.zip` existieren. `grep -rn "com.sawada" plugin tools packaging scripts` liefert nur noch den Legacy-Pfad `/Library/Preferences/com.sawada.audio8dj.conf` in `usb_engine.c`, der bewusst bleibt.
- [ ] **Step 4:** Commit `feat: own identity hn Audio 8 DJ`.

### Task 3: Standardprofil `fast`

**Files:**
- Modify: `plugin/usb_engine.c` `LoadConfig()`: Defaults `ApplyProfile(8, 3); gInMarginUs = 500;` statt `16/4/-1`. Der Kommentarblock über `ApplyPreset` erwähnt den Default.
- Modify: `scripts/set-latency.sh`, `docs/development.md`: Default `fast`.
- Test: `tests/usb_lifecycle_test.c`

**Interfaces:**
- Produces: keine.

- [ ] **Step 1: Failing test** `TestDefaultIsFast`: Config-Pfad zeigt auf nicht existierende Datei, `LoadConfig()`, dann `assert(gUframes == 8 && gNbuf == 3 && gInMarginUs == 500)`. Das Test-Harness ersetzt `fopen`, `stat` sieht echte Pfade. Deshalb im Test `kConfigPaths` über `#define A8DJ_CONFIG_PATHS` überschreibbar machen: in `usb_engine.c` `#ifndef A8DJ_CONFIG_PATHS` um das Array.
- [ ] **Step 2:** `make -C tests usb_lifecycle_test && ./tests/usb_lifecycle_test` ausführen. Erwartet: FAIL.
- [ ] **Step 3:** Defaults ändern.
- [ ] **Step 4:** `make test` ausführen. Erwartet: PASS.
- [ ] **Step 5:** Commit `feat: default to the fast latency profile`.

### Task 4: Steuerzustand (rein, ohne USB)

**Files:**
- Create: `plugin/a8dj_control.h` (nur `static inline`, keine Abhängigkeiten außer `<stdint.h>`, `<stdbool.h>`, `<stdio.h>`, `<string.h>`)
- Test: `tests/control_test.c`, als Target `control_test` in `tests/Makefile` und in `test:` eintragen

**Interfaces:**
- Produces:
  ```c
  #define A8DJ_CONTROL_BYTES 6
  enum { A8DJ_MODE_TC_VINYL = 0, A8DJ_MODE_TC_CDLINE = 1, A8DJ_MODE_PHONO = 2 };
  typedef struct { uint8_t mode; bool liftVinyl, liftCdLine, liftPhono, lock; } A8DJ_Control;
  static inline A8DJ_Control A8DJ_ControlDecode(const uint8_t raw[A8DJ_CONTROL_BYTES]);
  // Writes raw: keeps unknown bits of base, forces byte1=2, byte2=3, byte4=2 (as Linux snd-usb-caiaq).
  static inline void A8DJ_ControlEncode(A8DJ_Control c, const uint8_t base[A8DJ_CONTROL_BYTES], uint8_t raw[A8DJ_CONTROL_BYTES]);
  static inline bool A8DJ_ControlValid(A8DJ_Control c);              // mode <= 2
  // Mode change with ground-lift preset: only the lift of the new mode is on.
  static inline A8DJ_Control A8DJ_ControlForMode(A8DJ_Control c, uint8_t mode);
  // One line "mode=0 liftVinyl=1 liftCdLine=0 liftPhono=0 lock=0\n"; Parse returns false on malformed input.
  static inline int  A8DJ_ControlFormat(A8DJ_Control c, char *buf, size_t cap);
  static inline bool A8DJ_ControlParse(const char *s, A8DJ_Control *out);
  ```
- Bit-Layout (Spec): mode = `raw[0]`, liftVinyl = `raw[3]` Bit 0, liftCdLine = Bit 1, liftPhono = Bit 2, lock = `raw[5]` Bit 0.

- [ ] **Step 1: Failing tests** in `control_test.c`:
  - `raw={2,2,3,0x05,2,0x01}` wird dekodiert zu `mode==2, liftVinyl==1, liftCdLine==0, liftPhono==1, lock==1`.
  - `Encode({.mode=1,.liftCdLine=1}, base={0,9,9,0xF0,9,0xFE}, raw)` ergibt `raw=={1,2,3,0xF2,2,0xFE}`. Die oberen Bits in Byte 3 und 5 bleiben erhalten, die Bytes 1, 2 und 4 werden gesetzt.
  - `ForMode(c, PHONO)` ergibt `liftPhono=1, liftVinyl=0, liftCdLine=0`, `lock` bleibt unverändert.
  - `Valid` bei mode 3 ist false.
  - Format, dann Parse ergibt wieder dieselben Werte. `Parse("mode=9 ...")` ist false, `Parse("")` ist false.
- [ ] **Step 2:** `make -C tests control_test` ausführen. Erwartet: FAIL (Header fehlt).
- [ ] **Step 3:** Header implementieren.
- [ ] **Step 4:** `make test` ausführen. Erwartet: PASS.
- [ ] **Step 5:** Commit `feat: Audio 8 DJ control-state encoding (from snd-usb-caiaq)`.

### Task 5: Device Link (MIDI ohne Audio) und Steuerbefehle

**Files:**
- Create: `plugin/device_link_inc.h`, eingebunden am Ende von `plugin/usb_engine.c` (`#include "device_link_inc.h"`)
- Modify: `plugin/usb_engine.c`. Die Eingriffe bleiben minimal:
  - `#define EP1_CMD_READ_IO 4`, `#define EP1_CMD_WRITE_IO 5`. Werte aus caiaq `device.h` und OpenA8DJ, der Spike in Task 7 bestätigt sie.
  - `OpenAndConfigure()` aufteilen in `static int OpenInterface(void)` (bis einschließlich Pipes und `GET_DEVICE_INFO`) und den Rest. Die Antwort auf `GET_DEVICE_INFO` merkt sich `g.fwVersion = reply[1] | reply[2] << 8`, wenn `got >= 3`.
  - Den Close-Block aus `A8DJ_UsbStop()` als `static void CloseInterface(void)` herausziehen (unter `ep1Mutex`).
  - In `MidiRxPost`, `A8DJ_UsbMidiSend` und `A8DJ_UsbMidiActive` wird die Bedingung `g.running` zu `(g.running || g.linkUp)`.
  - In `MidiRxComplete` den Zweig `else if (cmd == EP1_CMD_READ_IO) LinkOnReadIo(g.midiRx + 1, n - 1);` ergänzen, die Stop-Bedingung wird `!g.running && !g.linkUp && g.inflight == 0 && !g.midiPosted`.
  - `A8DJ_UsbStart()` ruft vor `ResetSession()` `A8DJ_UsbLinkDown()` auf. `ResetSession()` setzt die Bulk-Pipes nicht mehr zurück, solange der Link aktiv ist. Ist das nicht nötig, weil `LinkDown` vorher schließt, bleibt dieser Punkt weg.
  - Felder in `g`: `_Atomic int linkUp; pthread_t linkThread; int linkValid; CFRunLoopRef linkRunLoop; uint16_t fwVersion; uint8_t ctlRaw[6]; _Atomic int ctlKnown; _Atomic unsigned ctlGen; A8DJ_Control ctlWanted; int ctlRestorePending;`
- Modify: `plugin/usb_engine.h`: neue API (unten)
- Modify: `plugin/Audio8DJ.c` `RefreshPresence()`:
  - Bei vorhandenem Gerät und `gIORunningCount == 0` `A8DJ_UsbLinkUp()` aufrufen (idempotent).
  - Beim Abziehen vor `A8DJ_UsbStop()` `A8DJ_UsbLinkDown()` aufrufen.
  - Bei jedem Tick `A8DJ_UsbControlPoll()`.
  - Hat sich `A8DJ_UsbControlGeneration()` geändert, `PropertiesChanged` für `kA8DJPropertyControl` asynchron über `gNotifyQueue` auslösen.
- Modify: `plugin/Audio8DJ.c` `Audio8DJ_StopIO`: unverändert. Den Link baut der nächste Presence-Tick wieder auf, das kostet ≤ 250 ms MIDI-Lücke. Mit `// ponytail:` markieren: `link re-established on next presence tick (≤250 ms MIDI gap after StopIO); bring up inline in StopIO if that gap matters`.
- Test: `tests/usb_lifecycle_test.c`

**Interfaces:**
- Consumes: `a8dj_control.h` (Task 4)
- Produces (usb_engine.h):
  ```c
  #include "a8dj_control.h"
  void A8DJ_UsbLinkUp(void);      // no-op if streaming, already up, no device or firmware not ready
  void A8DJ_UsbLinkDown(void);    // blocks until EP1 read drained and interface closed
  int  A8DJ_UsbLinkActive(void);
  int  A8DJ_UsbControlGet(A8DJ_Control *out);   // 0 if known from a READ_IO reply
  int  A8DJ_UsbControlSet(A8DJ_Control c);      // -1 invalid/no link; sends WRITE_IO, persists
  void A8DJ_UsbControlPoll(void);               // sends READ_IO if link or stream up; not on RT thread
  unsigned A8DJ_UsbControlGeneration(void);     // bumps when decoded state changes
  uint16_t A8DJ_UsbFirmwareVersion(void);
  ```
- Persistenz: `A8DJ_UsbControlSet` und jede neue Gerätemeldung (von `ControlPoll` erkannt, nicht im RT-Pfad) schreiben den Zustand mit `A8DJ_ControlFormat` nach `/Users/Shared/hn-audio8dj.state`. Der Pfad ist über `#ifndef A8DJ_STATE_PATH` überschreibbar. Lesen beim ersten `LinkUp`.
- Restore-Regel (Spec): Nach dem ersten `READ_IO` einer Verbindung gilt: Gibt es einen gespeicherten Zustand und weicht er ab, wird er einmal per `WRITE_IO` gesetzt. Gibt es keinen, wird nichts erzwungen. Danach aktualisiert jede Gerätemeldung den gespeicherten Zustand.
- Link-Thread `LinkThread`:
  - `OpenInterface()`, Event-Source auf eigenem Run Loop, `linkUp = 1`, `MidiRxPost()`, dann `READ_IO` senden, danach `CFRunLoopRun()`.
  - `LinkDown`: `linkUp = 0`, `AbortPipe(bulkIn)`, ≤ 1 s auf `!midiPosted` warten, `CFRunLoopStop`, join, `CloseInterface()`.
  - Kein Realtime-Thread-Policy.
- `LinkOnReadIo(const uint8_t *p, size_t n)` läuft auf dem RT-Thread: nur `memcpy` der ersten 6 Bytes nach `ctlRaw`, `ctlKnown = 1`, `ctlGen++` bei Änderung. Kein I/O.

- [ ] **Step 1: Failing tests** mit den vorhandenen Fakes (`FakeRead` und `FakeWrite`, `FakeWrite` speichert den letzten Puffer):
  - `TestMidiWithoutStreaming`: `g.running=0, g.linkUp=1`, `MidiRxPost()` liefert `reads==1`. `A8DJ_UsbMidiSend(note,3)==0`. `A8DJ_UsbMidiActive()==1`.
  - `TestReadIoDispatch`: `midiRx={4, 2,2,3,1,2,0}`, `MidiRxComplete(..., 7)`. Danach gilt: Der MIDI-Ring ist leer, `A8DJ_UsbControlGet` liefert mode 2 und liftVinyl 1, die Generation ist um 1 gestiegen. Dieselbe Meldung noch einmal ändert die Generation nicht.
  - `TestControlSetWrites`: `A8DJ_UsbControlSet({.mode=1,.liftCdLine=1})==0`, der letzte `WritePipeTO`-Puffer beginnt mit `{5,1,2,3,0x02,2,0x00}`. `A8DJ_UsbControlSet({.mode=5})==-1` schreibt nichts.
  - `TestControlRestore`: Der gespeicherte Zustand (Test-State-Pfad im Scratch-tmp) ist mode 0. Die erste `READ_IO`-Meldung mit mode 2 nach `LinkUp` löst genau einen `WRITE_IO` mit mode 0 aus. Ohne State-Datei gibt es keinen Write.
  - `TestLinkHandover`: `linkUp=1`, `A8DJ_UsbLinkDown()` mit Fake-Interface liefert `linkUp==0`, `g.intf==NULL`, MidiSend −1.
  - `TestLinkDownWithoutDevice`: `A8DJ_UsbLinkDown()` ohne Link kehrt sofort zurück, `A8DJ_UsbLinkUp()` ohne Gerät (FindDevice liefert NULL) ist ein No-op ohne Thread.
- [ ] **Step 2:** `make -C tests usb_lifecycle_test && ./tests/usb_lifecycle_test` ausführen. Erwartet: FAIL.
- [ ] **Step 3:** Implementieren wie oben.
- [ ] **Step 4:** `make test` ausführen, außerdem `sh tests/sanitize.sh address` und `sh tests/sanitize.sh thread`. Erwartet: alles PASS, keine TSan-Reports in den neuen Tests.
- [ ] **Step 5:** `clang --analyze -Iplugin plugin/Audio8DJ.c plugin/usb_engine.c plugin/midi.c` ausführen. Erwartet: keine neuen Befunde.
- [ ] **Step 6:** Commit `feat: keep MIDI and device control alive without audio streaming`.

### Task 6: Custom Properties für die App

**Files:**
- Modify: `plugin/Audio8DJ.c`. Neue Selektoren am Device-Objekt (Scope Global, Element Main):
  - `kA8DJPropertyControl = 'hnCT'`: CFDictionary, settable.
  - `kA8DJPropertyStatus = 'hnST'`: CFDictionary, nur lesbar.
  - Beide stehen in `kAudioObjectPropertyCustomPropertyInfoList` mit `kAudioServerPlugInCustomPropertyDataTypeCFPropertyList`. Erweiterung in `ValidatePropertyAddress`, `IsPropertySettable`, `GetPropertyData` und `SetPropertyData`. `GetPropertyData` liefert ein retained `CFDictionaryRef` (Größe `sizeof(CFPropertyListRef)`).
- Modify: `plugin/usb_engine.h/.c`: `typedef struct { int streaming, midi; unsigned resyncsIn, resyncsOut, inStarve, outStarve, midiSendFails, midiLost; long clockErrMaxUs; int uframes, nbuf, inNbuf, inMarginUs, outMarginUs, hwLatencyInUs, hwLatencyOutUs; } A8DJ_Stats; void A8DJ_UsbGetStats(A8DJ_Stats *out);`. Die Werte kommen aus den vorhandenen Zählern in `g` bzw. den `g*`-Konfigvariablen.
- Test: `tests/lifecycle_test.c` (Fakes für die neuen `A8DJ_Usb*`-Funktionen ergänzen)

**Interfaces:**
- Consumes: Task 5 API
- Produces (Vertrag für App und CLI, Dictionary-Keys exakt):
  - Control: `mode` (CFNumber int 0..2), `liftVinyl`, `liftCdLine`, `liftPhono`, `lock` (CFBoolean), `known` (CFBoolean, nur lesbar).
    - Beim Set sind Teil-Dictionaries erlaubt. Fehlende Keys bleiben unverändert.
    - Enthält ein Set nur `mode`, wendet der Treiber `A8DJ_ControlForMode` an, also die Lift-Vorgabe. Enthält es `mode` und Lift-Keys, gelten die Lift-Keys explizit.
  - Status: `connected`, `streaming`, `midi` (CFBoolean); `rate`, `firmware`, `uframes`, `nbuf`, `inNbuf`, `inMarginUs`, `outMarginUs`, `hwLatencyInUs`, `hwLatencyOutUs`, `resyncsIn`, `resyncsOut`, `inStarve`, `outStarve`, `clockErrMaxUs`, `midiSendFails`, `midiLost` (CFNumber).

- [ ] **Step 1: Failing tests** in `lifecycle_test.c`:
  - `TestControlPropertyRoundTrip`: Set `{mode:2}` führt beim Fake-`A8DJ_UsbControlSet` zu `mode==2, liftPhono==1`. Get liefert ein Dictionary mit `mode==2`.
  - `TestControlPropertyRejectsBadInput`: `{mode:7}`, `{mode:"x"}`, Nicht-Dictionary und falsche Größe liefern `kAudioHardwareIllegalOperationError` bzw. `kAudioHardwareBadPropertySizeError`. Der Fake-Set wird nie aufgerufen.
  - `TestStatusProperty`: Das Dictionary enthält alle Status-Keys. `IsPropertySettable` ist false.
  - `TestCustomPropertyInfoList`: zwei Einträge mit den Selektoren `'hnCT'` und `'hnST'`.
- [ ] **Step 2:** `make -C tests lifecycle_test && ./tests/lifecycle_test` ausführen. Erwartet: FAIL.
- [ ] **Step 3:** Implementieren.
- [ ] **Step 4:** `make test` ausführen. Erwartet: PASS.
- [ ] **Step 5:** Commit `feat: control and status custom properties`.

### Task 7: CLI `a8dj-ctl` und Hardware-Testprotokoll

**Files:**
- Create: `tools/a8dj-ctl.c` (CoreAudio, CoreFoundation). Unterbefehle:
  - `status`: druckt alle Status-Keys.
  - `get`
  - `set mode=tc-vinyl|tc-cd|phono [liftVinyl=0|1] [liftCdLine=0|1] [liftPhono=0|1] [lock=0|1]`
  - `watch`: Listener auf `'hnCT'`, druckt jede Änderung mit Zeitstempel.
  - Das Gerät wird über `kAudioHardwarePropertyTranslateUIDToDevice` mit `hnAudio8DJ:0` gesucht. Exit 1 mit Meldung, wenn es fehlt.
- Modify: `scripts/build.sh`: Tool mitbauen. `scripts/package.py` und `tests/package_test.py`: nach `/usr/local/bin/a8dj-ctl` installieren.
- Create: `docs/hardware-test.md` (de/en). Das Protokoll für den Nutzer, jeder Punkt mit Befehl und erwarteter Ausgabe:
  1. Installation und `a8dj-ctl status` zeigt `connected=1`, `midi=1`, `streaming=0`, Firmware-Wert.
  2. `a8dj-ctl watch` läuft, dann den Modus-Schalter am Gerät drücken. Gemeldete Änderung (oder spätestens nach dem 500-ms-Poll) und passende LED-Farbe (grün = Vinyl, gelb = CD/Line, orange = Phono).
  3. `a8dj-ctl set mode=phono` usw. Notieren, ob die LED A und B gemeinsam oder getrennt ändert (Spec-Frage 1).
  4. `set lock=1`, dann ist der Schalter am Gerät gesperrt.
  5. MIDI ohne Audio: keine App nutzt das Gerät. MIDI-Kabel von Out nach In und Test mit `build/bin/a8dj-midi-loop`, falls vorhanden, sonst in Audio-MIDI-Setup mit MIDI-Monitor. Erwartet: Bytes kommen an.
  6. Moduswechsel während Traktor spielt: hörbares Knacken notieren (Spec-Frage 3).
  7. `a8dj-loopback --out 7 --in 7 --buffer 32 --seconds 30` bei 44,1, 48 und 96 kHz. Werte notieren, erwartet ~6–7 ms.
  8. Sleep/Wake mit angeschlossenem Gerät, danach `status` (Spec-Frage 5).
  9. Dasselbe auf Big Sur (Intel) und dem M3 (Spec-Frage 6).
  10. Phono-Gain: Mit `a8dj-ctl raw` (gibt die 6 Rohbytes aus) prüfen, ob sich Byte 1, 2 oder 4 ändert, wenn ein Gain eingestellt wird. Ohne NI-Tool nur notieren (Spec-Frage 4).
  - Dafür kommt zusätzlich der Unterbefehl `raw` in `a8dj-ctl`. Er liest `known` und die Rohbytes aus dem Key `raw` (CFData), den Task 6 im Control-Dictionary nur lesbar ergänzt.
- Test: Keiner automatisiert, weil der Befehl die Hardware braucht. `make build` muss das Tool ohne Warnungen bauen.

- [ ] **Step 1:** Key `raw` (CFData, 6 Bytes, nur lesbar) im Control-Get ergänzen und `TestControlPropertyRoundTrip` um `raw` erweitern. Dann `make test`, erwartet: PASS.
- [ ] **Step 2:** `a8dj-ctl` implementieren und in Build und Package eintragen.
- [ ] **Step 3:** `make release` ausführen. Erwartet: PASS, `a8dj-ctl` ist im Payload.
- [ ] **Step 4:** `docs/hardware-test.md` schreiben.
- [ ] **Step 5:** Commit `feat: a8dj-ctl CLI and hardware test protocol`.
- [ ] **Step 6 (Nutzer):** Protokoll durchführen und Ergebnisse zurückmelden. Die folgenden Tasks blockieren nicht darauf. Kann A/B getrennt geschaltet werden oder gibt es Phono-Gain-Bytes, wird das eine Folge-Task.

### Task 8: Menüleisten-App

**Files:**
- Create: `app/Info.plist` (`CFBundleIdentifier de.hn-worx.a8dj.app`, `LSUIElement true`, `LSMinimumSystemVersion 11.0`, Name `hn Audio 8 DJ`)
- Create: `app/Sources/main.swift`: `NSApplication` und AppDelegate
- Create: `app/Sources/DriverClient.swift`:
  - Device suchen über die UID.
  - `func control() -> [String: Any]?`, `func setControl(_ d: [String: Any]) -> OSStatus`, `func status() -> [String: Any]?`.
  - Listener auf `'hnCT'` sowie auf `kAudioHardwarePropertyDevices`, um An- und Abstecken zu erkennen.
- Create: `app/Sources/ConfigFile.swift`: reine Logik, liest und schreibt `audio8dj.conf`.
  - `struct LatencyConfig { var preset: String?; var values: [String: Int] }`
  - `static func parse(_ text: String) -> LatencyConfig`
  - `static func render(_ c: LatencyConfig, preserving original: String) -> String`. Unbekannte Zeilen und Kommentare bleiben in ihrer Reihenfolge erhalten. Bekannte Keys werden ersetzt bzw. angehängt, `preset=` steht als letzte Zeile.
  - Bekannte Keys exakt: `uframes`, `nbuf`, `in_nbuf`, `in_margin_us`, `out_margin_us`, `hw_latency_in_us`, `hw_latency_out_us`.
  - Presets wie im Treiber: `safe`=16/4, `mid`=16/3, `low`=8/4, `fast`=8/3 plus `in_margin_us=500`.
- Create: `app/Sources/StatusMenu.swift`: `NSStatusItem` gemäß Spec-Skizze (Menüleiste).
  - Icon: grau = nicht verbunden, grün = verbunden, gelb = `resyncsIn + resyncsOut + inStarve + outStarve` ist in den letzten 10 s gestiegen.
  - Status-Poll alle 1 s per Timer.
- Create: `app/Sources/SettingsWindow.swift`: `NSWindow` mit den drei Abschnitten der Spec.
  - **Eingänge:** schreiben sofort per `setControl`.
  - **Latenz:** Profil-Radio plus Felder. Eine Feldänderung schaltet auf „eigene“. „Speichern“ schreibt die Config-Datei. Hinweistext: „Greift, sobald keine App das Gerät nutzt.“
  - **Diagnose:**
    - Zähler und „Event-Log öffnen“ (`NSWorkspace.open` auf `/tmp/a8dj-events.log`).
    - „Loopback-Test…“ ist nur aktiv, wenn `streaming == false`. Er startet `/usr/local/bin/a8dj-loopback --out 7 --in 7 --buffer 32 --seconds 10` per `Process` und zeigt die Ausgabe.
    - „Als HW-Latenz übernehmen“ parst die Hardware-Pfad-Latenz aus der Ausgabe. Das Format steht in `tools/a8dj-loopback.c`, der Parser kommt in `ConfigFile.swift` als `static func hwLatencyUs(fromLoopbackOutput:) -> (inUs: Int, outUs: Int)?`. Die Aufteilung zwischen in und out ist Entscheidung des Builders nach Lesen des Tools, zum Beispiel halbiert. Die Werte landen in den Feldern, gespeichert wird erst per „Speichern“.
  - **Login-Start:** Checkbox „Beim Anmelden starten“ schreibt bzw. entfernt `~/Library/LaunchAgents/de.hn-worx.a8dj.app.plist`. `SMAppService` geht nicht, weil es macOS 13 braucht.
- Create: `scripts/build-app.sh`:
  - `swiftc -O -target arm64-apple-macos11` und `-target x86_64-apple-macos11`, dann `lipo` zu `build/hn Audio 8 DJ.app`.
  - Ad-hoc `codesign`.
  - Wird von `scripts/build.sh` aufgerufen.
- Create: `tests/config_file_test.swift`, kompiliert mit `ConfigFile.swift` per `swiftc`. In `tests/Makefile` als Target `config_file_test`, im `test:`-Target eingetragen.
- Modify: `scripts/package.py`, `tests/package_test.py`: App nach `/Applications/hn Audio 8 DJ.app`.

**Interfaces:**
- Consumes: Property-Vertrag aus Task 6, Config-Keys aus `usb_engine.c` `ApplyKey`.

- [ ] **Step 1: Failing test** `config_file_test.swift`:
  - `parse("# c\nuframes=8\nfoo=1\npreset=low\n")` ergibt `preset=="low"`, `values["uframes"]==8`.
  - `render(LatencyConfig(preset:nil, values:["nbuf":3,"uframes":8]), preserving:"# c\nfoo=1\nnbuf=4\n")` enthält `# c`, `foo=1`, `nbuf=3`, `uframes=8`, und zwar genau einmal `nbuf`. Kein `preset=`, wenn `preset == nil` ist.
  - Mit `preset` ist die letzte nicht leere Zeile `preset=fast`.
  - `hwLatencyUs(fromLoopbackOutput:)` liefert für eine aus `a8dj-loopback.c` abgeleitete Beispielausgabe die erwarteten Werte und für Müll `nil`.
- [ ] **Step 2:** `make -C tests config_file_test` ausführen. Erwartet: FAIL.
- [ ] **Step 3:** `ConfigFile.swift` implementieren und die Tests auf PASS bringen.
- [ ] **Step 4:** Restliche App-Dateien und Build-Skript implementieren.
- [ ] **Step 5:** `make release` ausführen. Erwartet: PASS. `lipo -archs "build/hn Audio 8 DJ.app/Contents/MacOS/hn Audio 8 DJ"` liefert `x86_64 arm64`, `vtool` zeigt `minos 11.0`.
- [ ] **Step 6:** Commit `feat: menu bar app`.
- [ ] **Step 7 (Nutzer):** Die App am Gerät gegen die Spec-Skizze prüfen: Eingangswahl, Ground Lift, Sperre, Latenz speichern, Loopback, Icon-Zustände.

### Task 9: Installer-Konflikte, Doku, Lizenz

**Files:**
- Modify: `packaging/manage.sh` `prepare()`:
  - Andere Treiber erkennen:
    - sawada: `/Library/Audio/Plug-Ins/HAL/Audio8DJ.driver`, `/Library/LaunchAgents/com.sawada.audio8dj.midid.plist`, `/usr/local/bin/a8dj-midid` nur dann, wenn das sawada-Plist existiert.
    - OpenA8DJ: `/Library/Audio/Plug-Ins/HAL/OpenA8DJ.driver`, `/Library/LaunchAgents/org.opena8dj.midid.plist`, `/usr/local/bin/opena8dj-*`, `/Applications/OpenA8DJ Control Center.app`.
  - Funktion `remove_conflicts()`: Erst sichern wie die bestehenden Backups, dann `launchctl bootout` für die fremden Labels, dann löschen.
  - Gibt es `/usr/local/bin/opena8dj-uninstall`, stattdessen dieses aufrufen.
- Modify: `packaging/install.command`: Findet es Konflikte, listet es sie auf, fragt `Entfernen und fortfahren? [y/N]` und bricht bei Nein mit Exit 1 ab.
- Modify: `scripts/package.py`:
  - Die `Distribution.xml` bekommt eine `welcome`- bzw. `readme`-Seite mit deutlichem Hinweis. Klickt man in der pkg-Variante auf „Installieren“, gilt das als Bestätigung, und `preinstall` entfernt die Konflikte.
  - Mindest-OS 11.0.
- Create: `tests/conflict_test.sh`: `manage.sh remove_conflicts` mit `ROOT=$tmp` als Präfix gegen eine Fake-Verzeichnisstruktur. Erwartet: Fremde Pfade sind weg, ein Backup existiert. Dafür alle absoluten Pfade in `manage.sh` mit `${ROOT:-}` präfixieren. Das ist nur in unserem Teil nötig, `upstream`-Konflikte bleiben dadurch gering.
- Modify: `README.md` neu (de) und `README.en.md`:
  - Zielgruppe, Funktionen, Installation, App, Latenz, MIDI.
  - Herkunft: Fork von sawada256/Audio8DJ-Mac-Driver (MIT). Steuerbytes nach Linux `snd-usb-caiaq` und OpenA8DJ.
  - Die japanische README bleibt als `README.ja.md`.
- Modify: `THIRD_PARTY_NOTICES.md`: Ergänzung um OpenA8DJ (MIT, nur Erkenntnisse und Profilwerte, kein Code) und Linux caiaq (GPL, nur Protokollwerte, kein Code). Der bestehende Text bleibt.
- Modify: `CHANGELOG.md`: Eintrag `0.2.0`.

- [ ] **Step 1: Failing test** `tests/conflict_test.sh` anlegen und in `make test` einhängen. Ausführen, erwartet: FAIL.
- [ ] **Step 2:** `remove_conflicts` und `ROOT`-Präfix implementieren, `install.command`-Prompt, `Distribution.xml`.
- [ ] **Step 3:** `make release` ausführen. Erwartet: PASS.
- [ ] **Step 4:** Doku und Lizenzdateien schreiben.
- [ ] **Step 5:** Commit `feat: remove conflicting Audio 8 DJ drivers on install; docs 0.2.0`.
- [ ] **Step 6 (Nutzer):** pkg auf einem Mac mit installiertem sawada- oder OpenA8DJ-Treiber installieren. Danach ist nur `hn Audio 8 DJ` in Audio-MIDI-Setup sichtbar.
