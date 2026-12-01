# Plan: App-Sprache einstellbar (DE/EN/JA)

Stand: 2026-12-01, Branch `hn/0.3.0`. Umgesetzt, Test der App auf dem Gerät offen. Umsetzung per TDD, ein Commit pro Schritt, danach `make test`, `make release`.

## Ziel

- Die Menüleisten-App gibt es auf Deutsch, Englisch und Japanisch.
- Standard ist „System“, also die Sprache von macOS. Fehlt eine Sprache oder ein Text, gilt Englisch.
- In den Einstellungen gibt es ein Menü „Sprache“ mit System, English, Deutsch und 日本語. Nach der Wahl startet die App kurz neu.
- Nicht übersetzt werden die CLI-Tools, die Installer-Texte und die Logs. Die bleiben Englisch.

## Ansatz

- **Schlüssel:** Der englische Text ist der Schlüssel, wie in der klassischen Cocoa-Lokalisierung. Fehlt ein Eintrag, zeigt die App automatisch den englischen Text. Deshalb braucht es keine `en.lproj`-Datei mit Inhalt. Ein leeres `en.lproj` legt Englisch trotzdem als Sprache fest.
- **Hilfsfunktion:** `func L(_ english: String) -> String` in `app/Sources/Localization.swift`, gebaut auf `NSLocalizedString`. Texte mit Werten laufen über `String(format: L("Seriennummer %@"), …)`, wobei der Schlüssel natürlich der englische Text ist.
- **Sprachdateien:** `app/Resources/de.lproj/Localizable.strings`, `app/Resources/ja.lproj/Localizable.strings` und ein leeres `app/Resources/en.lproj/`.
- **Info.plist:** `CFBundleDevelopmentRegion=en` und `CFBundleLocalizations=[en, de, ja]`.
- **Sprachwahl:** `UserDefaults` der App, Schlüssel `AppleLanguages`. Bei „System“ wird der Schlüssel entfernt, sonst steht dort zum Beispiel `["de"]`. Danach startet die App neu: eine neue Instanz über `open -n <Bundle>`, dann beendet sich die alte.

## Schritte

1. **Test zuerst** (`tests/localization_test.swift`, im tests-Makefile):
   - Liest alle `L("…")`-Schlüssel aus `app/Sources/*.swift`.
   - Prüft, dass `de.lproj` und `ja.lproj` genau diese Schlüssel enthalten, keiner fehlt und keiner übrig ist.
   - Prüft, dass jede Übersetzung dieselben Format-Platzhalter (`%@`, `%d`) in derselben Reihenfolge hat wie ihr Schlüssel.
   - RED: Die Sprachdateien fehlen.
2. **Texte umstellen:**
   - `StatusMenu.swift`, `SettingsWindow.swift` und `DriverClient.foreignWarning` bekommen englische Schlüssel über `L()`.
   - `de.lproj` übernimmt die heutigen deutschen Texte.
   - `driver_client_test` prüft die Warnung künftig auf Englisch, denn ohne Bundle gilt der Rückfall.
3. **Japanisch:** `ja.lproj` übersetze ich selbst. Das sollte jemand mit Japanisch-Kenntnissen gegenlesen, das steht dann im Commit und in der README.
4. **Sprachmenü:**
   - Popup im Settings-Fenster im Bereich „Allgemein“, bei der Option „Beim Anmelden starten“.
   - Die Logik (Auswahl ↔ `AppleLanguages`) ist eine kleine reine Funktion mit Test.
   - Neustart über `Process` und `/usr/bin/open -n`.
5. **Build:** `scripts/build-app.sh` kopiert `app/Resources/*.lproj` nach `Contents/Resources`. `tests/package_test.py` prüft, dass die drei `.lproj` im pkg liegen.
6. **Doku:** README (en, de, ja) bekommt einen Satz zur Sprachwahl, dazu ein CHANGELOG-Eintrag unter 0.3.0.

## Annahmen

- Beim Umschalten startet die App neu. Eine Umschaltung ohne Neustart wäre spürbar mehr Code, weil Menü und Fenster komplett neu gebaut werden müssten.
- Der Neustart stört das Audio nicht: Audio und MIDI laufen im Treiber (coreaudiod) und im MIDI-Agent, die App liest nur Properties. Einzige Ausnahme ist ein Loopback-Test, den die App gerade ausführt. Solange der läuft, ist das Sprachmenü gesperrt.
- Bei der Seriennummer, den Latenz-Schlüsseln und den Profilnamen (`low` usw.) gibt es nichts zu übersetzen.
