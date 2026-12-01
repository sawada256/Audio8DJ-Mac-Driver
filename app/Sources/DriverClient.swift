import CoreAudio
import Foundation

/// Talks to the hn Audio 8 DJ driver through its custom CoreAudio properties.
/// The driver owns the USB interface; the app never opens the device itself.
final class DriverClient {
    /// CoreAudio UID the driver publishes for the device.
    static let deviceUID = "hnAudio8DJ:0"
    /// Read/write control dictionary (input mode, ground lifts, lock).
    static let controlSelector: AudioObjectPropertySelector = 0x686E_4354   // 'hnCT'
    /// Read-only status dictionary (connection, streaming, counters).
    static let statusSelector: AudioObjectPropertySelector = 0x686E_5354    // 'hnST'

    /// Called on the main queue when the control state or the device list changes.
    var onChange: (() -> Void)?

    /// The driver's device, or `kAudioObjectUnknown` while it is not present.
    private var device = AudioObjectID(kAudioObjectUnknown)
    /// The device the control listener is currently installed on.
    private var listenedDevice = AudioObjectID(kAudioObjectUnknown)
    /// Forwards control property changes to ``onChange``.
    ///
    /// - Note: Stored because the exact block must be passed back to remove the listener.
    private lazy var controlListener: AudioObjectPropertyListenerBlock = { [weak self] _, _ in
        self?.onChange?()
    }

    /// Starts listening for device list changes and looks up the device once.
    init() {
        var devices = Self.address(kAudioHardwarePropertyDevices)
        AudioObjectAddPropertyListenerBlock(AudioObjectID(kAudioObjectSystemObject), &devices, .main) { [weak self] _, _ in
            self?.refreshDevice()
            self?.onChange?()
        }
        refreshDevice()
    }

    /// Whether the driver's device is currently published by CoreAudio.
    var isPresent: Bool { device != kAudioObjectUnknown }

    /// Reads the control dictionary ('hnCT').
    ///
    /// - Returns: The current control state, or `nil` if the device is absent or the read fails.
    func control() -> [String: Any]? { dictionary(Self.controlSelector) }

    /// Reads the status dictionary ('hnST').
    ///
    /// - Returns: The current status, or `nil` if the device is absent or the read fails.
    func status() -> [String: Any]? { dictionary(Self.statusSelector) }

    /// Menu line when other programs hold the device; their requests delay audio.
    ///
    /// - Parameter status: A status dictionary from ``status()``.
    /// - Returns: The warning text naming the programs from "foreignClients",
    ///   or `nil` if that entry is missing or empty.
    static func foreignWarning(_ status: [String: Any]) -> String? {
        guard let names = status["foreignClients"] as? String, !names.isEmpty else { return nil }
        return String(format: L("⚠︎ %@ is accessing the device (dropouts possible)"), names)
    }

    /// Partial update; "mode" alone also applies the driver's ground-lift preset.
    ///
    /// - Parameter values: Control keys to change, e.g. `["mode": 2]` or `["lock": true]`.
    /// - Returns: `noErr` on success, `kAudioHardwareBadDeviceError` if the device
    ///   is absent, otherwise the error from `AudioObjectSetPropertyData`.
    @discardableResult
    func setControl(_ values: [String: Any]) -> OSStatus {
        guard isPresent else { return OSStatus(kAudioHardwareBadDeviceError) }
        var address = Self.address(Self.controlSelector)
        var plist = values as CFDictionary
        return withUnsafeMutablePointer(to: &plist) {
            AudioObjectSetPropertyData(device, &address, 0, nil, UInt32(MemoryLayout<CFDictionary>.size), $0)
        }
    }

    /// Looks the device up by UID and moves the control listener to it.
    private func refreshDevice() {
        var address = Self.address(kAudioHardwarePropertyTranslateUIDToDevice)
        var uid = Self.deviceUID as CFString
        var found = AudioObjectID(kAudioObjectUnknown)
        var size = UInt32(MemoryLayout<AudioObjectID>.size)
        let status = withUnsafeMutablePointer(to: &uid) {
            AudioObjectGetPropertyData(AudioObjectID(kAudioObjectSystemObject), &address,
                                       UInt32(MemoryLayout<CFString>.size), $0, &size, &found)
        }
        device = status == noErr ? found : AudioObjectID(kAudioObjectUnknown)
        let step = Self.listenerChange(from: listenedDevice, to: device)
        var control = Self.address(Self.controlSelector)
        if let old = step.remove {
            AudioObjectRemovePropertyListenerBlock(old, &control, .main, controlListener)
        }
        if let new = step.add {
            AudioObjectAddPropertyListenerBlock(new, &control, .main, controlListener)
        }
        listenedDevice = device
    }

    /// One control listener, on the current device only: moved on a new device
    /// ID, dropped when the device goes away.
    ///
    /// - Parameters:
    ///   - old: Device the listener is installed on, or `kAudioObjectUnknown`.
    ///   - new: Device just looked up, or `kAudioObjectUnknown`.
    /// - Returns: The device to remove the listener from and the device to add
    ///   it to; `nil` means no action. Both are `nil` if the device did not change.
    static func listenerChange(from old: AudioObjectID, to new: AudioObjectID)
        -> (remove: AudioObjectID?, add: AudioObjectID?) {
        guard old != new else { return (nil, nil) }
        let none = AudioObjectID(kAudioObjectUnknown)
        return (old == none ? nil : old, new == none ? nil : new)
    }

    /// Reads a dictionary-valued global property from the device.
    ///
    /// - Parameter selector: ``controlSelector`` or ``statusSelector``.
    /// - Returns: The dictionary, or `nil` if the device is absent or the read fails.
    private func dictionary(_ selector: AudioObjectPropertySelector) -> [String: Any]? {
        guard isPresent else { return nil }
        var address = Self.address(selector)
        var ref: Unmanaged<CFDictionary>?
        var size = UInt32(MemoryLayout<Unmanaged<CFDictionary>?>.size)
        guard AudioObjectGetPropertyData(device, &address, 0, nil, &size, &ref) == noErr,
              let dict = ref?.takeRetainedValue() as? [String: Any] else { return nil }
        return dict
    }

    /// Builds a global-scope, main-element property address.
    ///
    /// - Parameter selector: Property selector.
    /// - Returns: The address for `selector`.
    private static func address(_ selector: AudioObjectPropertySelector) -> AudioObjectPropertyAddress {
        AudioObjectPropertyAddress(mSelector: selector, mScope: kAudioObjectPropertyScopeGlobal,
                                   mElement: kAudioObjectPropertyElementMain)
    }
}
