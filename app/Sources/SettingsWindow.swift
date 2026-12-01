import AppKit

/// Every individual setting: device name, ground lifts, lock, latency keys, diagnostics.
///
/// The window is built lazily on first ``show()`` and kept (not released) when closed.
final class SettingsWindow: NSObject, NSTextFieldDelegate {
    /// Profile menu title for "no preset" (custom values).
    private static let custom = L("custom")
    /// Keys a preset sets; editing one of them switches the profile menu to ``custom``.
    private static let profileKeys: Set<String> = ["uframes", "nbuf", "in_margin_us"]
    /// UI labels for the latency keys.
    private static let labels: [String: String] = [
        "uframes": L("Transfer size (microframes, 8 = 1 ms)"),
        "nbuf": L("Transfers in flight (OUT)"),
        "in_nbuf": L("Transfers in flight (IN)"),
        "in_margin_us": L("Input margin (µs)"),
        "out_margin_us": L("Output margin (µs)"),
        "hw_latency_in_us": L("Reported HW latency, input (µs)"),
        "hw_latency_out_us": L("Reported HW latency, output (µs)"),
    ]
    /// Boolean control keys with their checkbox titles.
    private static let lifts = [("liftVinyl", L("Ground lift for TC vinyl")), ("liftCdLine", L("Ground lift for TC CD/line")),
                                ("liftPhono", L("Ground lift for phono")), ("lock", L("Lock the front-panel switch"))]
    /// LaunchAgent that starts the app at login; its presence is the checkbox state.
    private static let agentPath = NSHomeDirectory() + "/Library/LaunchAgents/de.hn-worx.a8dj.app.plist"

    private let driver: DriverClient
    private var window: NSWindow?
    private let tabs = NSTabView()
    /// One page per tab; the window is sized for the larger one (``fitWindow()``).
    private var pages: [NSStackView] = []
    /// Checkboxes by control key.
    private var checks: [String: NSButton] = [:]
    /// Text fields by latency key; empty means the driver default.
    private var fields: [String: NSTextField] = [:]
    /// Preset menu: ``ConfigFile/presets`` plus ``custom``.
    private let profile = NSPopUpButton()
    /// Language menu: ``AppLanguage/allCases`` in order.
    private let language = NSPopUpButton()
    /// The connected device's own name (`name.<serial>=`); empty means the default.
    private let nameField = NSTextField(string: "")
    private let nameSave = NSButton(title: L("Save"), target: nil, action: nil)
    private let serialLabel = NSTextField(wrappingLabelWithString: "")
    /// Serial number the name field was loaded for.
    private var nameSerial = ""
    private let diagnostics = NSTextField(labelWithString: "")
    private let loopbackOutput = NSTextView()
    private let loopbackButton = NSButton(title: L("Loopback test…"), target: nil, action: nil)
    private let adoptButton = NSButton(title: L("Use as HW latency"), target: nil, action: nil)
    private let loginCheck = NSButton(checkboxWithTitle: L("Start at login"), target: nil, action: nil)
    /// Hardware latency from the last successful loopback run, ready to adopt.
    private var measured: (inUs: Int, outUs: Int)?
    private var loopbackRunning = false

    /// - Parameter driver: Shared client used for control and status access.
    init(driver: DriverClient) {
        self.driver = driver
        super.init()
    }

    /// Builds the window if needed, reloads the config file and brings the window to front.
    func show() {
        let firstShow = window == nil
        if firstShow { build() }
        loadName()
        loadLatency()
        NSApp.activate(ignoringOtherApps: true)
        window?.makeKeyAndOrderFront(nil)
        refresh()
        if firstShow { window?.center() }   // after fitWindow() gave it its real size
    }

    /// Sizes the window for the larger tab page, so switching tabs never
    /// resizes it. Measured once the labels hold their text: the serial number
    /// hint and the diagnostics are empty while the window is built.
    private func fitWindow() {
        guard let window, let contentView = window.contentView else { return }
        contentView.layoutSubtreeIfNeeded()
        let sizes = pages.map(\.fittingSize)
        let chrome = NSSize(width: contentView.frame.width - tabs.contentRect.width,
                            height: contentView.frame.height - tabs.contentRect.height)
        let size = NSSize(width: (sizes.map(\.width).max() ?? 0) + chrome.width,
                          height: (sizes.map(\.height).max() ?? 0) + chrome.height)
        if size != contentView.frame.size { window.setContentSize(size) }
    }

    /// Updates checkboxes, diagnostics and the loopback button from the driver.
    ///
    /// Does nothing while the window is hidden. Checkboxes are disabled until the
    /// driver reports "known"; the loopback test is only offered while the device
    /// is connected and not streaming.
    func refresh() {
        guard let window, window.isVisible else { return }
        let control = driver.control()
        let known = control?["known"] as? Bool == true
        for (key, check) in checks {
            check.state = control?[key] as? Bool == true ? .on : .off
            check.isEnabled = known
        }
        let status = driver.status() ?? [:]
        let serial = status["connected"] as? Bool == true ? status["serial"] as? String ?? "" : ""
        if serial != nameSerial { loadName() }
        let value = { (key: String) in (status[key] as? Int).map(String.init) ?? "–" }
        let yes = { (key: String, on: String, off: String) in status[key] as? Bool == true ? on : off }
        diagnostics.stringValue = [
            String(format: L("Connected %@ · Streaming %@ · MIDI %@ · Firmware %@"),
                   yes("connected", L("yes"), L("no")), yes("streaming", L("yes"), L("no")),
                   yes("midi", L("active"), L("off")), value("firmware")),
            String(format: L("Resyncs IN/OUT %@/%@ · Dropouts IN/OUT %@/%@"),
                   value("resyncsIn"), value("resyncsOut"), value("inStarve"), value("outStarve")),
            String(format: L("Clock deviation max %@ µs · MIDI send errors %@ · MIDI lost %@"),
                   value("clockErrMaxUs"), value("midiSendFails"), value("midiLost")),
        ].joined(separator: "\n")
        // Switching restarts the app, which would kill a running loopback test.
        language.isEnabled = !loopbackRunning
        loopbackButton.isEnabled = !loopbackRunning && status["connected"] as? Bool == true
            && status["streaming"] as? Bool != true
        fitWindow()
    }

    /// Creates the window with flat tabs: "Device" (name, inputs), "Latency",
    /// "Diagnostics" (status, event log, loopback) and "App" (language, login item).
    private func build() {
        let device = column()
        nameField.widthAnchor.constraint(equalToConstant: 200).isActive = true
        nameSave.target = self
        nameSave.action = #selector(saveName)
        device.addArrangedSubview(row(L("Name"), nameField))
        device.addArrangedSubview(nameSave)
        serialLabel.preferredMaxLayoutWidth = 520
        device.addArrangedSubview(serialLabel)

        device.addArrangedSubview(heading(L("Inputs")))
        for (key, title) in Self.lifts {
            let check = NSButton(checkboxWithTitle: title, target: self, action: #selector(toggleControl(_:)))
            check.identifier = NSUserInterfaceItemIdentifier(key)
            checks[key] = check
            device.addArrangedSubview(check)
        }

        let latency = column()
        profile.addItems(withTitles: ConfigFile.presets + [Self.custom])
        profile.target = self
        profile.action = #selector(selectProfile)
        latency.addArrangedSubview(row(L("Profile"), profile))
        for key in ConfigFile.keys {
            let field = NSTextField(string: "")
            field.placeholderString = L("Driver default")
            field.delegate = self
            field.widthAnchor.constraint(equalToConstant: 120).isActive = true
            fields[key] = field
            latency.addArrangedSubview(row(Self.labels[key] ?? key, field))
        }
        let save = NSButton(title: L("Save"), target: self, action: #selector(saveLatency))
        latency.addArrangedSubview(save)
        latency.addArrangedSubview(note(L("Applies once no app uses the device. Sample rate and buffer size are set in the DAW.")))

        let diagnosis = column()
        diagnosis.addArrangedSubview(diagnostics)
        let log = NSButton(title: L("Open event log"), target: self, action: #selector(openLog))
        loopbackButton.target = self
        loopbackButton.action = #selector(runLoopback)
        adoptButton.target = self
        adoptButton.action = #selector(adoptMeasurement)
        adoptButton.isEnabled = false
        diagnosis.addArrangedSubview(NSStackView(views: [log, loopbackButton, adoptButton]))
        diagnosis.addArrangedSubview(note(L("Loopback: cable from output 7/8 to input 7/8. Only without a running audio app; the test signal is audible.")))
        let scroll = NSScrollView()
        scroll.hasVerticalScroller = true
        scroll.documentView = loopbackOutput
        loopbackOutput.isEditable = false
        loopbackOutput.font = .monospacedSystemFont(ofSize: 10, weight: .regular)
        loopbackOutput.autoresizingMask = [.width]
        scroll.heightAnchor.constraint(equalToConstant: 120).isActive = true
        scroll.widthAnchor.constraint(equalToConstant: 520).isActive = true
        diagnosis.addArrangedSubview(scroll)

        let app = column()
        language.addItems(withTitles: AppLanguage.allCases.map(\.title))
        language.selectItem(at: AppLanguage.allCases.firstIndex(of: AppLanguage.current) ?? 0)
        language.target = self
        language.action = #selector(selectLanguage)
        app.addArrangedSubview(row(L("Language"), language))
        app.addArrangedSubview(note(L("The app restarts to switch the language. Audio and MIDI keep running.")))
        loginCheck.target = self
        loginCheck.action = #selector(toggleLogin)
        loginCheck.state = FileManager.default.fileExists(atPath: Self.agentPath) ? .on : .off
        app.addArrangedSubview(loginCheck)

        let tabPages = [(L("Device"), device), (L("Latency"), latency), (L("Diagnostics"), diagnosis), (L("App"), app)]
        pages = tabPages.map(\.1)
        for (label, column) in tabPages {
            let container = NSView()
            column.translatesAutoresizingMaskIntoConstraints = false
            container.addSubview(column)
            NSLayoutConstraint.activate([column.topAnchor.constraint(equalTo: container.topAnchor),
                                         column.leadingAnchor.constraint(equalTo: container.leadingAnchor)])
            let item = NSTabViewItem(identifier: label)
            item.label = label
            item.view = container
            tabs.addTabViewItem(item)
        }
        tabs.frame = NSRect(x: 0, y: 0, width: 600, height: 800)   // fitWindow() sizes it on show

        let window = NSWindow(contentRect: tabs.frame, styleMask: [.titled, .closable], backing: .buffered, defer: false)
        window.title = "hn Audio 8 DJ"
        window.contentView = tabs
        window.isReleasedWhenClosed = false
        window.center()
        self.window = window
    }

    /// Creates a vertical, left-aligned page for one tab.
    ///
    /// - Returns: The empty stack.
    private func column() -> NSStackView {
        let stack = NSStackView()
        stack.orientation = .vertical
        stack.alignment = .leading
        stack.spacing = 8
        stack.edgeInsets = NSEdgeInsets(top: 16, left: 16, bottom: 16, right: 16)
        return stack
    }

    /// Creates a bold section heading.
    ///
    /// - Parameter text: Heading text.
    /// - Returns: The label.
    private func heading(_ text: String) -> NSTextField {
        let label = NSTextField(labelWithString: text)
        label.font = .boldSystemFont(ofSize: 13)
        return label
    }

    /// Creates a gray, wrapping hint label.
    ///
    /// - Parameter text: Hint text.
    /// - Returns: The label.
    private func note(_ text: String) -> NSTextField {
        let label = NSTextField(wrappingLabelWithString: text)
        label.textColor = .secondaryLabelColor
        label.preferredMaxLayoutWidth = 520
        return label
    }

    /// Creates a row with a fixed-width label followed by a control.
    ///
    /// - Parameters:
    ///   - title: Label text.
    ///   - control: View placed to the right of the label.
    /// - Returns: The horizontal stack.
    private func row(_ title: String, _ control: NSView) -> NSStackView {
        let label = NSTextField(labelWithString: title)
        label.widthAnchor.constraint(equalToConstant: 260).isActive = true
        return NSStackView(views: [label, control])
    }

    /// Sends a checkbox change to the driver; beeps if the driver rejects it.
    ///
    /// - Parameter sender: Checkbox whose identifier is the control key.
    @objc private func toggleControl(_ sender: NSButton) {
        guard let key = sender.identifier?.rawValue else { return }
        if driver.setControl([key: sender.state == .on]) != noErr { NSSound.beep() }
        refresh()
    }

    /// Fills the name field for the connected device from the config file.
    ///
    /// Without a connected device (or a driver that reports no serial number)
    /// the field is disabled, since the name belongs to one device.
    private func loadName() {
        let status = driver.status() ?? [:]
        nameSerial = status["connected"] as? Bool == true ? status["serial"] as? String ?? "" : ""
        let connected = !nameSerial.isEmpty
        nameField.stringValue = connected ? ConfigFile.name(for: nameSerial, in: ConfigFile.load().text) ?? "" : ""
        nameField.placeholderString = status["name"] as? String ?? "hn Audio 8 DJ"
        nameField.isEnabled = connected
        nameSave.isEnabled = connected
        serialLabel.stringValue = connected
            ? String(format: L("Serial number %@ · empty = default name. Applies once no app uses the device; some DAWs show it only after a restart."), nameSerial)
            : L("No device connected.")
        serialLabel.textColor = .secondaryLabelColor
    }

    /// Writes the name field as the connected device's own name.
    @objc private func saveName() {
        guard !nameSerial.isEmpty else { return }
        do {
            try ConfigFile.saveName(nameField.stringValue, for: nameSerial)
        } catch {
            alert(String(format: L("%@ could not be written: %@"), ConfigFile.path, error.localizedDescription))
        }
    }

    /// Fills the latency fields and the profile menu from the config file.
    private func loadLatency() {
        let config = ConfigFile.load().config
        for (key, field) in fields { field.stringValue = config.values[key].map(String.init) ?? "" }
        // No file at all means the driver runs its default, low.
        let name = config.preset ?? (config.values.isEmpty ? "low" : Self.custom)
        profile.selectItem(withTitle: ConfigFile.presets.contains(name) ? name : Self.custom)
    }

    /// Fills the preset-controlled fields with the chosen preset's values.
    ///
    /// Of those fields, the ones the preset does not set are cleared; choosing
    /// ``custom`` changes nothing.
    @objc private func selectProfile() {
        guard let name = profile.titleOfSelectedItem, let values = ConfigFile.profile(name) else { return }
        for key in Self.profileKeys { fields[key]?.stringValue = values[key].map(String.init) ?? "" }
    }

    /// Switches the profile menu to ``custom`` when a preset-controlled field is edited.
    ///
    /// - Parameter notification: Text change notification of a latency field.
    func controlTextDidChange(_ notification: Notification) {
        guard let field = notification.object as? NSTextField,
              let key = fields.first(where: { $0.value === field })?.key,
              Self.profileKeys.contains(key) else { return }
        profile.selectItem(withTitle: Self.custom)
    }

    /// Validates the latency fields and writes them with the selected preset to the config file.
    ///
    /// Empty fields are omitted; a non-integer or negative value shows an alert
    /// and saves nothing.
    @objc private func saveLatency() {
        var values: [String: Int] = [:]
        for (key, field) in fields where !field.stringValue.isEmpty {
            guard let value = Int(field.stringValue), value >= 0 else {
                alert(String(format: L("Invalid value for %@: %@"), Self.labels[key] ?? key, field.stringValue))
                return
            }
            values[key] = value
        }
        let name = profile.titleOfSelectedItem ?? Self.custom
        let preset = ConfigFile.presets.contains(name) ? name : nil
        do {
            try ConfigFile.save(LatencyConfig(preset: preset, values: values))
        } catch {
            alert(String(format: L("%@ could not be written: %@"), ConfigFile.path, error.localizedDescription))
        }
    }

    /// Opens the driver's event log (/tmp/a8dj-events.log) in the default app.
    @objc private func openLog() {
        NSWorkspace.shared.open(URL(fileURLWithPath: "/tmp/a8dj-events.log"))
    }

    /// Runs /usr/local/bin/a8dj-loopback (outputs 7/8 to inputs 7/8, 10 s) and shows its output.
    ///
    /// The process runs asynchronously; on exit the output is parsed with
    /// ``ConfigFile/hwLatencyUs(fromLoopbackOutput:)`` and the adopt button is
    /// enabled if a value was found.
    @objc private func runLoopback() {
        loopbackRunning = true
        measured = nil
        adoptButton.isEnabled = false
        loopbackOutput.string = L("Running …") + "\n"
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
            loopbackOutput.string = String(format: L("a8dj-loopback not found: %@"), error.localizedDescription)
            refresh()
        }
    }

    /// Copies the measured latency into the hw_latency fields (saved with the next save).
    @objc private func adoptMeasurement() {
        guard let measured else { return }
        fields["hw_latency_in_us"]?.stringValue = String(measured.inUs)
        fields["hw_latency_out_us"]?.stringValue = String(measured.outUs)
    }

    /// Stores the chosen language and restarts the app in it.
    ///
    /// A new instance is opened first (`open -n`), then this one quits. Audio and
    /// MIDI run in the driver and the MIDI agent, so they are not interrupted.
    @objc private func selectLanguage() {
        let chosen = AppLanguage.allCases[max(0, language.indexOfSelectedItem)]
        guard chosen != AppLanguage.current else { return }
        chosen.store()
        let open = Process()
        open.executableURL = URL(fileURLWithPath: "/usr/bin/open")
        open.arguments = ["-n", Bundle.main.bundlePath]
        do {
            try open.run()
            open.waitUntilExit()
            NSApp.terminate(nil)
        } catch {
            alert(String(format: L("Could not restart the app: %@"), error.localizedDescription))
        }
    }

    /// Writes or removes the login LaunchAgent at ``agentPath``.
    ///
    /// The agent opens this app bundle at login in the Aqua session. If writing
    /// fails, the checkbox is reset and an alert is shown.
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
                alert(String(format: L("Could not set up start at login: %@"), error.localizedDescription))
            }
        } else {
            try? FileManager.default.removeItem(atPath: Self.agentPath)
        }
    }

    /// Shows a modal alert.
    ///
    /// - Parameter text: Message text.
    private func alert(_ text: String) {
        let alert = NSAlert()
        alert.messageText = text
        alert.runModal()
    }
}
