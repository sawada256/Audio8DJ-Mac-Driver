import CoreAudio
import Foundation

/// Talks to the hn Audio 8 DJ driver through its custom CoreAudio properties.
/// The driver owns the USB interface; the app never opens the device itself.
final class DriverClient {
    static let deviceUID = "hnAudio8DJ:0"
    static let controlSelector: AudioObjectPropertySelector = 0x686E_4354   // 'hnCT'
    static let statusSelector: AudioObjectPropertySelector = 0x686E_5354    // 'hnST'

    /// Called on the main queue when the control state or the device list changes.
    var onChange: (() -> Void)?

    private var device = AudioObjectID(kAudioObjectUnknown)
    private var listenedDevice = AudioObjectID(kAudioObjectUnknown)

    init() {
        var devices = Self.address(kAudioHardwarePropertyDevices)
        AudioObjectAddPropertyListenerBlock(AudioObjectID(kAudioObjectSystemObject), &devices, .main) { [weak self] _, _ in
            self?.refreshDevice()
            self?.onChange?()
        }
        refreshDevice()
    }

    var isPresent: Bool { device != kAudioObjectUnknown }

    func control() -> [String: Any]? { dictionary(Self.controlSelector) }

    func status() -> [String: Any]? { dictionary(Self.statusSelector) }

    /// Partial update; "mode" alone also applies the driver's ground-lift preset.
    @discardableResult
    func setControl(_ values: [String: Any]) -> OSStatus {
        guard isPresent else { return OSStatus(kAudioHardwareBadDeviceError) }
        var address = Self.address(Self.controlSelector)
        var plist = values as CFDictionary
        return withUnsafeMutablePointer(to: &plist) {
            AudioObjectSetPropertyData(device, &address, 0, nil, UInt32(MemoryLayout<CFDictionary>.size), $0)
        }
    }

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
        if device != kAudioObjectUnknown && device != listenedDevice {
            listenedDevice = device
            var control = Self.address(Self.controlSelector)
            AudioObjectAddPropertyListenerBlock(device, &control, .main) { [weak self] _, _ in
                self?.onChange?()
            }
        }
    }

    private func dictionary(_ selector: AudioObjectPropertySelector) -> [String: Any]? {
        guard isPresent else { return nil }
        var address = Self.address(selector)
        var ref: Unmanaged<CFDictionary>?
        var size = UInt32(MemoryLayout<Unmanaged<CFDictionary>?>.size)
        guard AudioObjectGetPropertyData(device, &address, 0, nil, &size, &ref) == noErr,
              let dict = ref?.takeRetainedValue() as? [String: Any] else { return nil }
        return dict
    }

    private static func address(_ selector: AudioObjectPropertySelector) -> AudioObjectPropertyAddress {
        AudioObjectPropertyAddress(mSelector: selector, mScope: kAudioObjectPropertyScopeGlobal,
                                   mElement: kAudioObjectPropertyElementMain)
    }
}
