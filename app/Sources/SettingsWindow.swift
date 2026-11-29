import AppKit

/// Every individual setting: ground lifts, lock, latency keys, diagnostics.
final class SettingsWindow: NSObject, NSTextFieldDelegate {
    private static let custom = "eigene"
    private static let profileKeys: Set<String> = ["uframes", "nbuf", "in_margin_us"]
    private static let labels: [String: String] = [
        "uframes": "Transfergröße (Mikroframes, 8 = 1 ms)",
        "nbuf": "Transfers in Flug (OUT)",
        "in_nbuf": "Transfers in Flug (IN)",
        "in_margin_us": "Eingangs-Reserve (µs)",
        "out_margin_us": "Ausgangs-Reserve (µs)",
        "hw_latency_in_us": "HW-Latenz melden, Eingang (µs)",
        "hw_latency_out_us": "HW-Latenz melden, Ausgang (µs)",
    ]
    private static let lifts = [("liftVinyl", "Ground Lift bei TC Vinyl"), ("liftCdLine", "Ground Lift bei TC CD/Line"),
                                ("liftPhono", "Ground Lift bei Phono"), ("lock", "Schalter am Gerät sperren")]
    private static let agentPath = NSHomeDirectory() + "/Library/LaunchAgents/de.hn-worx.a8dj.app.plist"

    private let driver: DriverClient
    private var window: NSWindow?
    private var checks: [String: NSButton] = [:]
    private var fields: [String: NSTextField] = [:]
    private let profile = NSPopUpButton()
    private let diagnostics = NSTextField(labelWithString: "")
    private let loopbackOutput = NSTextView()
    private let loopbackButton = NSButton(title: "Loopback-Test…", target: nil, action: nil)
    private let adoptButton = NSButton(title: "Als HW-Latenz übernehmen", target: nil, action: nil)
    private let loginCheck = NSButton(checkboxWithTitle: "Beim Anmelden starten", target: nil, action: nil)
    private var measured: (inUs: Int, outUs: Int)?
    private var loopbackRunning = false

    init(driver: DriverClient) {
        self.driver = driver
        super.init()
    }

    func show() {
        if window == nil { build() }
        loadLatency()
        refresh()
        NSApp.activate(ignoringOtherApps: true)
        window?.makeKeyAndOrderFront(nil)
    }

    func refresh() {
        guard let window, window.isVisible else { return }
        let control = driver.control()
        let known = control?["known"] as? Bool == true
        for (key, check) in checks {
            check.state = control?[key] as? Bool == true ? .on : .off
            check.isEnabled = known
        }
        let status = driver.status() ?? [:]
        let value = { (key: String) in (status[key] as? Int).map(String.init) ?? "–" }
        diagnostics.stringValue = """
        Verbunden \(status["connected"] as? Bool == true ? "ja" : "nein") · Streaming \(status["streaming"] as? Bool == true ? "ja" : "nein") · MIDI \(status["midi"] as? Bool == true ? "aktiv" : "aus") · Firmware \(value("firmware"))
        Resyncs IN/OUT \(value("resyncsIn"))/\(value("resyncsOut")) · Aussetzer IN/OUT \(value("inStarve"))/\(value("outStarve"))
        Clock-Abweichung max \(value("clockErrMaxUs")) µs · MIDI-Sendefehler \(value("midiSendFails")) · MIDI verloren \(value("midiLost"))
        """
        loopbackButton.isEnabled = !loopbackRunning && status["connected"] as? Bool == true
            && status["streaming"] as? Bool != true
    }

    private func build() {
        let stack = NSStackView()
        stack.orientation = .vertical
        stack.alignment = .leading
        stack.spacing = 8
        stack.edgeInsets = NSEdgeInsets(top: 16, left: 16, bottom: 16, right: 16)

        stack.addArrangedSubview(heading("Eingänge"))
        for (key, title) in Self.lifts {
            let check = NSButton(checkboxWithTitle: title, target: self, action: #selector(toggleControl(_:)))
            check.identifier = NSUserInterfaceItemIdentifier(key)
            checks[key] = check
            stack.addArrangedSubview(check)
        }

        stack.addArrangedSubview(heading("Latenz"))
        profile.addItems(withTitles: ConfigFile.presets + [Self.custom])
        profile.target = self
        profile.action = #selector(selectProfile)
        stack.addArrangedSubview(row("Profil", profile))
        for key in ConfigFile.keys {
            let field = NSTextField(string: "")
            field.placeholderString = "Treiber-Standard"
            field.delegate = self
            field.widthAnchor.constraint(equalToConstant: 120).isActive = true
            fields[key] = field
            stack.addArrangedSubview(row(Self.labels[key] ?? key, field))
        }
        let save = NSButton(title: "Speichern", target: self, action: #selector(saveLatency))
        stack.addArrangedSubview(save)
        stack.addArrangedSubview(note("Greift, sobald keine App das Gerät mehr nutzt. Samplerate und Puffergröße stellt die DAW ein."))

        stack.addArrangedSubview(heading("Diagnose"))
        stack.addArrangedSubview(diagnostics)
        let log = NSButton(title: "Ereignis-Log öffnen", target: self, action: #selector(openLog))
        loopbackButton.target = self
        loopbackButton.action = #selector(runLoopback)
        adoptButton.target = self
        adoptButton.action = #selector(adoptMeasurement)
        adoptButton.isEnabled = false
        stack.addArrangedSubview(NSStackView(views: [log, loopbackButton, adoptButton]))
        stack.addArrangedSubview(note("Loopback: Kabel von Ausgang 7/8 auf Eingang 7/8. Nur ohne laufende Audio-App, das Testsignal ist hörbar."))
        let scroll = NSScrollView()
        scroll.hasVerticalScroller = true
        scroll.documentView = loopbackOutput
        loopbackOutput.isEditable = false
        loopbackOutput.font = .monospacedSystemFont(ofSize: 10, weight: .regular)
        loopbackOutput.autoresizingMask = [.width]
        scroll.heightAnchor.constraint(equalToConstant: 120).isActive = true
        scroll.widthAnchor.constraint(equalToConstant: 520).isActive = true
        stack.addArrangedSubview(scroll)

        loginCheck.target = self
        loginCheck.action = #selector(toggleLogin)
        loginCheck.state = FileManager.default.fileExists(atPath: Self.agentPath) ? .on : .off
        stack.addArrangedSubview(loginCheck)

        let window = NSWindow(contentRect: .zero, styleMask: [.titled, .closable], backing: .buffered, defer: false)
        window.title = "hn Audio 8 DJ"
        window.contentView = stack
        window.isReleasedWhenClosed = false
        window.center()
        self.window = window
    }

    private func heading(_ text: String) -> NSTextField {
        let label = NSTextField(labelWithString: text)
        label.font = .boldSystemFont(ofSize: 13)
        return label
    }

    private func note(_ text: String) -> NSTextField {
        let label = NSTextField(wrappingLabelWithString: text)
        label.textColor = .secondaryLabelColor
        label.preferredMaxLayoutWidth = 520
        return label
    }

    private func row(_ title: String, _ control: NSView) -> NSStackView {
        let label = NSTextField(labelWithString: title)
        label.widthAnchor.constraint(equalToConstant: 260).isActive = true
        return NSStackView(views: [label, control])
    }

    @objc private func toggleControl(_ sender: NSButton) {
        guard let key = sender.identifier?.rawValue else { return }
        if driver.setControl([key: sender.state == .on]) != noErr { NSSound.beep() }
        refresh()
    }

    private func loadLatency() {
        let config = ConfigFile.load().config
        for (key, field) in fields { field.stringValue = config.values[key].map(String.init) ?? "" }
        // No file at all means the driver runs its default, fast.
        let name = config.preset ?? (config.values.isEmpty ? "fast" : Self.custom)
        profile.selectItem(withTitle: ConfigFile.presets.contains(name) ? name : Self.custom)
    }

    @objc private func selectProfile() {
        guard let name = profile.titleOfSelectedItem, let values = ConfigFile.profile(name) else { return }
        for key in Self.profileKeys { fields[key]?.stringValue = values[key].map(String.init) ?? "" }
    }

    func controlTextDidChange(_ notification: Notification) {
        guard let field = notification.object as? NSTextField,
              let key = fields.first(where: { $0.value === field })?.key,
              Self.profileKeys.contains(key) else { return }
        profile.selectItem(withTitle: Self.custom)
    }

    @objc private func saveLatency() {
        var values: [String: Int] = [:]
        for (key, field) in fields where !field.stringValue.isEmpty {
            guard let value = Int(field.stringValue), value >= 0 else {
                alert("Ungültiger Wert für \(Self.labels[key] ?? key): \(field.stringValue)")
                return
            }
            values[key] = value
        }
        let name = profile.titleOfSelectedItem ?? Self.custom
        let preset = ConfigFile.presets.contains(name) ? name : nil
        do {
            try ConfigFile.save(LatencyConfig(preset: preset, values: values))
        } catch {
            alert("\(ConfigFile.path) konnte nicht geschrieben werden: \(error.localizedDescription)")
        }
    }

    @objc private func openLog() {
        NSWorkspace.shared.open(URL(fileURLWithPath: "/tmp/a8dj-events.log"))
    }

    @objc private func runLoopback() {
        loopbackRunning = true
        measured = nil
        adoptButton.isEnabled = false
        loopbackOutput.string = "Läuft …\n"
        refresh()
        let process = Process()
        process.executableURL = URL(fileURLWithPath: "/usr/local/bin/a8dj-loopback")
        process.arguments = ["--out", "7", "--in", "7", "--buffer", "32", "--seconds", "10"]
        let pipe = Pipe()
        process.standardOutput = pipe
        process.standardError = pipe
        process.terminationHandler = { [weak self] _ in
            let text = String(data: pipe.fileHandleForReading.readDataToEndOfFile(), encoding: .utf8) ?? ""
            DispatchQueue.main.async {
                guard let self else { return }
                self.loopbackRunning = false
                self.loopbackOutput.string = text
                self.measured = ConfigFile.hwLatencyUs(fromLoopbackOutput: text)
                self.adoptButton.isEnabled = self.measured != nil
                self.refresh()
            }
        }
        do {
            try process.run()
        } catch {
            loopbackRunning = false
            loopbackOutput.string = "a8dj-loopback nicht gefunden: \(error.localizedDescription)"
            refresh()
        }
    }

    @objc private func adoptMeasurement() {
        guard let measured else { return }
        fields["hw_latency_in_us"]?.stringValue = String(measured.inUs)
        fields["hw_latency_out_us"]?.stringValue = String(measured.outUs)
    }

    @objc private func toggleLogin() {
        if loginCheck.state == .on {
            let plist: [String: Any] = [
                "Label": "de.hn-worx.a8dj.app",
                "ProgramArguments": ["/usr/bin/open", "-a", Bundle.main.bundlePath],
                "RunAtLoad": true,
                "LimitLoadToSessionType": "Aqua",
            ]
            do {
                try FileManager.default.createDirectory(atPath: (Self.agentPath as NSString).deletingLastPathComponent,
                                                        withIntermediateDirectories: true)
                let data = try PropertyListSerialization.data(fromPropertyList: plist, format: .xml, options: 0)
                try data.write(to: URL(fileURLWithPath: Self.agentPath))
            } catch {
                loginCheck.state = .off
                alert("Login-Start konnte nicht eingerichtet werden: \(error.localizedDescription)")
            }
        } else {
            try? FileManager.default.removeItem(atPath: Self.agentPath)
        }
    }

    private func alert(_ text: String) {
        let alert = NSAlert()
        alert.messageText = text
        alert.runModal()
    }
}
