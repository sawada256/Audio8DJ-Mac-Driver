// driver_client_test: control listener follows the device without piling up.
import CoreAudio

@main
struct DriverClientTest {
    /// Checks listener moves and the foreign client warning; a failed precondition traps.
    static func main() {
        let none = AudioObjectID(kAudioObjectUnknown)
        // First device: add only.
        var step = DriverClient.listenerChange(from: none, to: 42)
        precondition(step.remove == nil && step.add == 42)
        // Same device again: nothing to do.
        step = DriverClient.listenerChange(from: 42, to: 42)
        precondition(step.remove == nil && step.add == nil)
        // New device ID after replug: move the listener.
        step = DriverClient.listenerChange(from: 42, to: 43)
        precondition(step.remove == 42 && step.add == 43)
        // Device gone: remove, so the same ID can be listened to again later.
        step = DriverClient.listenerChange(from: 43, to: none)
        precondition(step.remove == 43 && step.add == nil)
        // Other programs holding the device get named; none means no warning.
        precondition(DriverClient.foreignWarning(["foreignClients": "Google Chrome"])
                     == "⚠︎ Google Chrome is accessing the device (dropouts possible)")   // English without the app bundle
        precondition(DriverClient.foreignWarning(["foreignClients": ""]) == nil)
        precondition(DriverClient.foreignWarning([:]) == nil)
        print("PASS: control listener added, moved and removed with the device; foreign client warning")
    }
}
