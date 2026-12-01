# Plan: Aufräumen nach der Code-Dokumentation

Stand: 2026-12-01, Branch `hn/0.2.0` (nach `bb6c638`). Beim Dokumentieren (nur Kommentare) sind diese Punkte aufgefallen. Sie sind Codeänderungen und werden erst nach Freigabe umgesetzt, jeweils per TDD: erst ein Test, der den Fehler zeigt und fehlschlägt, dann der Fix, dann `make test`, `bash tests/sanitize.sh`, `make release`.

## 1. Fehler: `ForeignAdd` liest vor dem Puffer (`plugin/usb_engine.c`)

`ForeignAdd` prüft bei einem Treffer `p != list` und liest dann `p[-2]`. Liegt der Treffer bei `list + 1`, liest es `list[-1]`. Das passiert, wenn ein Programmname ab dem zweiten Zeichen des ersten Eintrags vorkommt.

- Test in `tests/usb_lifecycle_test.c` (`TestForeignClients`): Liste `"XY"` und Name `"Y"` führen zu `"XY, Y"`, ohne Zugriff außerhalb des Puffers. Der ASan-Lauf in `tests/sanitize.sh` muss den alten Code anmahnen.
- Fix: Die Wortgrenze vorne prüfen mit `p == list || (p >= list + 2 && p[-2] == ',' && p[-1] == ' ')`.

## 2. Toter Code entfernen

| Stelle | Was |
|---|---|
| `plugin/Audio8DJ.c` | Konstante `kBoxUID` wird nie benutzt |
| `plugin/usb_engine.c`, Struktur `g` | `publishTick` wird nur zurückgesetzt, `dllB` und `dllC` werden nie benutzt |
| `plugin/usb_engine.c`, `RateCode` | `case 192000` ist unerreichbar, weil vorher alles über `A8DJ_MAX_RATE` (112000) abgelehnt wird |

Hier gibt es keinen neuen Test, weil sich am Verhalten nichts ändert. Es muss alles weiter bauen, und die Tests müssen grün bleiben.

## 3. Kommentare, die nicht zum Code passen

Diese Kommentare bleiben bewusst bis zu diesem Schritt stehen. Es ist nur Text, aber auf Wunsch gesammelt:

- `tools/a8dj-audio.c`: „Build: make a8dj-audio“. Das Target gibt es nicht, gebaut wird über `scripts/build.sh`.
- `tools/a8dj-loopback.c`, `Dropouts()`: „median-ish via mean of the middle“. Der Code bildet den Mittelwert über alle Blöcke.
- `plugin/usb_engine.c`, `DriftAdjust`: „~1 s time constant“ gilt nur bei 16 Microframes pro Transfer, mit `low` sind es etwa 0,5 s.
- `tests/lifecycle_test.c`: Der Kommentar zu `Flush` („a rate change restarts USB …“) gehört nicht zu dieser No-op-Funktion.
- `tests/midi_test.c`: Header „The parser lives in plugin/midi.c“, richtig ist `plugin/midi_parser_inc.h`. Außerdem stehen dort noch Trennlinien `// ---- … ----`.

## 4. Kleiner Anzeigefehler im Steuerverlauf

`ctlHistory` zeigt `poll+5342646594ms`, wenn die erste Meldung vor der ersten Abfrage kommt, weil `gLastPollSent` dann noch 0 ist. Lösung: In diesem Fall `poll+-` ausgeben. Test im Verlaufstest von `TestEp1Diagnostics`.

## Weiter offen (kein Code)

- PR #1 in `t0b1hh/Audio8DJ-Mac-Driver` mergen
- `make hwtest` komplett ohne Chrome und UA Connect
- `fast` nach einem Reboot noch einmal 5 Minuten messen
- Test auf dem Intel-Mac mit Big Sur
