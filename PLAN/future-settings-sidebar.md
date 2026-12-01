# Future: settings window with a sidebar (System Settings style)

Status: idea, not scheduled. Do it together with multi-device support, not before.

## Why

Today the settings window has flat tabs: Device (name, inputs), Latency, Diagnostics, App. That fits one device. With several Audio 8 DJs connected at once, every device needs its own name, inputs, latency and diagnostics. A sidebar like macOS System Settings shows that naturally:

```
+----------------------+------------------------------------+
| DEVICES              |  A8 Live  (SN-KT9FS65MTQ)          |
|   A8 Live         ●  |  [General] [Latency] [Diagnostics] |
|   A8 Studio       ○  |                                    |
| ------------------   |  ...page of the selected section   |
|   App                |                                    |
+----------------------+------------------------------------+
```

- Left: a source list with one entry per known device (name, serial number, connected dot) and a fixed "App" entry.
- Right: the pages of today's tabs for the selected device. Choose one: a segmented control at the top, or sections listed under each device in the sidebar. Never tabs inside tabs.
- Devices that are not connected stay listed (their name and settings live in the config), greyed out.

## Prerequisites (the large part)

The UI is the small part. Multi-device support needs, in the driver:

- one CoreAudio device per Audio 8 DJ with its own UID (today fixed `hnAudio8DJ:0`); keep `:0` for the first one so existing DAW setups keep working
- one USB engine instance per device (today a single global `g` in `usb_engine.c`)
- per-device control state, state file and status (`'hnCT'` / `'hnST'` per device object)
- MIDI ports per device (one a8dj-midid per device, or one agent with ports per device, and unique IDs per serial number)
- latency config per device (`<key>.<serial>=`), like `name.<serial>=` today

## UI plan

1. Replace the `NSTabView` in `app/Sources/SettingsWindow.swift` with an `NSSplitViewController`: sidebar (`NSOutlineView`, source list style, macOS 11 `.sidebar` behaviour) and a detail view controller.
2. Move each current tab page (`column()` stacks) into its own view controller, parameterised by device (UID/serial) instead of the single `DriverClient`.
3. `DriverClient` becomes one instance per CoreAudio device; the list comes from the HAL device list filtered by UID prefix `hnAudio8DJ:`.
4. The window keeps the size of the largest page (see `fitWindow()`), or becomes resizable with a minimum size.
5. Localization: new texts go through `L()`; `tests/localization_test.swift` checks them.

## Not decided yet

- Segmented control on the right vs. sections in the sidebar.
- Whether the menu bar menu lists every device's input mode or only the selected one.
