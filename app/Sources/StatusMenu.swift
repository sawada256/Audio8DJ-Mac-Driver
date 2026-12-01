import AppKit

/// Menu bar item: status line, input mode, settings.
final class StatusMenu: NSObject, NSMenuDelegate {
    static let modes = [(0, "Timecode Vinyl"), (1, "Timecode CD / Line"), (2, "Phono")]

    private let driver = DriverClient()
    private let item = NSStatusBar.system.statusItem(withLength: NSStatusItem.variableLength)
    private let menu = NSMenu()
    private lazy var settings = SettingsWindow(driver: driver)
    private var lastTroubleCount = -1
    private var lastTrouble = Date.distantPast

    override init() {
        super.init()
        menu.delegate = self
        menu.autoenablesItems = false
        item.menu = menu
        driver.onChange = { [weak self] in self?.refresh() }
        Timer.scheduledTimer(withTimeInterval: 1, repeats: true) { [weak self] _ in self?.refresh() }
        refresh()
    }

    /// Gray: no device. Green: connected. Yellow: dropouts or resyncs in the last
    /// 10 s, or another program holds the device.
    private func refresh() {
        let status = driver.status()
        var color = NSColor.systemGray
        if let status, status["connected"] as? Bool == true {
            let trouble = ["resyncsIn", "resyncsOut", "inStarve", "outStarve"]
                .reduce(0) { $0 + ((status[$1] as? Int) ?? 0) }
            if lastTroubleCount >= 0 && trouble > lastTroubleCount { lastTrouble = Date() }
            lastTroubleCount = trouble
            let recent = Date().timeIntervalSince(lastTrouble) < 10
            color = recent || DriverClient.foreignWarning(status) != nil ? .systemYellow : .systemGreen
        }
        let title = NSMutableAttributedString(string: "● ", attributes: [.foregroundColor: color])
        title.append(NSAttributedString(string: "A8DJ"))
        item.button?.attributedTitle = title
        settings.refresh()
    }

    func menuNeedsUpdate(_ menu: NSMenu) {
        menu.removeAllItems()
        menu.addItem(disabled(statusLine()))
        if let status = driver.status(), let warning = DriverClient.foreignWarning(status) {
            menu.addItem(disabled(warning))
        }
        menu.addItem(.separator())
        let control = driver.control()
        let mode = control?["mode"] as? Int
        let known = control?["known"] as? Bool == true
        for (value, name) in Self.modes {
            let entry = NSMenuItem(title: name, action: #selector(selectMode(_:)), keyEquivalent: "")
            entry.target = self
            entry.tag = value
            entry.state = known && mode == value ? .on : .off
            entry.isEnabled = known
            menu.addItem(entry)
        }
        menu.addItem(.separator())
        let prefs = NSMenuItem(title: "Einstellungen…", action: #selector(openSettings), keyEquivalent: ",")
        prefs.target = self
        menu.addItem(prefs)
        menu.addItem(NSMenuItem(title: "Beenden", action: #selector(NSApplication.terminate(_:)), keyEquivalent: "q"))
    }

    private func statusLine() -> String {
        guard let s = driver.status(), s["connected"] as? Bool == true else { return "Audio 8 DJ nicht verbunden" }
        let rate = Double((s["rate"] as? Int) ?? 0) / 1000
        let config = ConfigFile.load().config
        let profile = config.preset ?? (config.values.isEmpty ? "fast" : "eigene")
        let midi = s["midi"] as? Bool == true ? "MIDI aktiv" : "MIDI aus"
        let drops = ["inStarve", "outStarve"].reduce(0) { $0 + ((s[$1] as? Int) ?? 0) }
        return String(format: "Verbunden · %g kHz · %@ · %@ · %d Aussetzer", rate, profile, midi, drops)
    }

    private func disabled(_ title: String) -> NSMenuItem {
        let entry = NSMenuItem(title: title, action: nil, keyEquivalent: "")
        entry.isEnabled = false
        return entry
    }

    @objc private func selectMode(_ sender: NSMenuItem) {
        let result = driver.setControl(["mode": sender.tag])
        if result != noErr { NSSound.beep() }
    }

    @objc private func openSettings() {
        settings.show()
    }
}
