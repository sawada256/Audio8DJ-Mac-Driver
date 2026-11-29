import AppKit

let app = NSApplication.shared
app.setActivationPolicy(.accessory)
let statusMenu = StatusMenu()
app.run()
