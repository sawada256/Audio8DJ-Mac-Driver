// config_file_test: audio8dj.conf round trip and loopback parsing for the menu bar app.

@main
struct ConfigFileTest {
    /// Checks parse, render, profiles and loopback output parsing; a failed precondition traps.
    static func main() {
        let parsed = ConfigFile.parse("# c\nuframes=8\nfoo=1\npreset=low\n")
        precondition(parsed.preset == "low")
        precondition(parsed.values["uframes"] == 8)
        precondition(parsed.values["foo"] == nil, "unknown keys are not values")

        let rendered = ConfigFile.render(LatencyConfig(preset: nil, values: ["nbuf": 3, "uframes": 8]),
                                         preserving: "# c\nfoo=1\nnbuf=4\n")
        let lines = rendered.split(separator: "\n").map(String.init)
        precondition(lines.contains("# c") && lines.contains("foo=1"))
        precondition(lines.filter { $0.hasPrefix("nbuf=") } == ["nbuf=3"])
        precondition(lines.contains("uframes=8"))
        precondition(!lines.contains { $0.hasPrefix("preset=") })

        let withPreset = ConfigFile.render(LatencyConfig(preset: "fast", values: [:]),
                                           preserving: "preset=safe\nin_margin_us=100\n")
        let presetLines = withPreset.split(separator: "\n").map(String.init)
        precondition(presetLines.last == "preset=fast")
        precondition(presetLines.filter { $0.hasPrefix("preset=") }.count == 1)
        precondition(!presetLines.contains("in_margin_us=100"), "the app owns the latency keys")

        // Profiles fill in the same numbers the driver uses.
        precondition(ConfigFile.profile("fast") == ["uframes": 8, "nbuf": 3, "in_margin_us": 500])
        precondition(ConfigFile.profile("safe")?["uframes"] == 16)
        precondition(ConfigFile.profile("nope") == nil)

        let output = """
        latency:
          hardware path (output sample time -> input sample time): 101 frames = 2.104 ms (correlation 0.99)
          round trip as seen by apps ~ 322 frames = 6.71 ms
        """
        let hw = ConfigFile.hwLatencyUs(fromLoopbackOutput: output)
        precondition(hw?.inUs == 1052 && hw?.outUs == 1052)
        precondition(ConfigFile.hwLatencyUs(fromLoopbackOutput: "garbage") == nil)
        // Per-device names: read and written by serial number, other lines kept.
        let names = "name=Studio\nname.SN-A = Live \nname.SN-B=Other\n# name.SN-A=Old\n"
        precondition(ConfigFile.name(for: "SN-A", in: names) == "Live")
        precondition(ConfigFile.name(for: "SN-C", in: names) == nil, "the default is not the device's own name")
        precondition(ConfigFile.name(for: "SN-A", in: "name.SN-A=\n") == nil)
        let renamed = ConfigFile.renderName("Stage", for: "SN-A", preserving: names)
        precondition(renamed == "name=Studio\nname.SN-A=Stage\nname.SN-B=Other\n# name.SN-A=Old\n")
        precondition(ConfigFile.renderName(" Two\nLines ", for: "SN-C", preserving: "uframes=8")
                     == "uframes=8\nname.SN-C=Two\n")
        precondition(ConfigFile.renderName("", for: "SN-A", preserving: "name.SN-A=Live\nname.SN-A=Dup\nnbuf=3\n")
                     == "nbuf=3\n")
        print("PASS: config parse/render keeps unknown lines, presets, profiles, loopback latency parse, device names")
    }
}
