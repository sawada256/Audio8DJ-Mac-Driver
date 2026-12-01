// Entry point of the hn Audio 8 DJ menu bar app: an accessory app (no Dock
// icon) whose only UI is the StatusMenu item and its settings window.
import AppKit

let app = NSApplication.shared
app.setActivationPolicy(.accessory)
let statusMenu = StatusMenu()
app.run()
