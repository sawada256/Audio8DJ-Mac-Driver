import Foundation

/// The latency keys the driver reads from audio8dj.conf (usb_engine.c ApplyKey).
struct LatencyConfig: Equatable {
    /// Value of the `preset=` line, or `nil` if the file has none.
    var preset: String?
    /// Individual keys from ``ConfigFile/keys`` with integer values; absent keys use the driver default.
    var values: [String: Int]
}

/// Reads and writes /Users/Shared/audio8dj.conf without losing lines the app does not own.
enum ConfigFile {
    /// Location of the config file the driver reads.
    static let path = "/Users/Shared/audio8dj.conf"
    /// The keys the app owns, in the order new lines are appended.
    static let keys = ["uframes", "nbuf", "in_nbuf", "in_margin_us", "out_margin_us",
                       "hw_latency_in_us", "hw_latency_out_us"]
    /// Preset names the driver understands, in menu order.
    static let presets = ["fast", "low", "mid", "safe"]

    /// Same numbers as usb_engine.c ApplyPreset.
    ///
    /// - Parameter name: Preset name, one of ``presets``.
    /// - Returns: The keys the preset sets, or `nil` for an unknown name.
    static func profile(_ name: String) -> [String: Int]? {
        switch name {
        case "fast": return ["uframes": 8, "nbuf": 3, "in_margin_us": 500]
        case "low": return ["uframes": 8, "nbuf": 4]
        case "mid": return ["uframes": 16, "nbuf": 3]
        case "safe": return ["uframes": 16, "nbuf": 4]
        default: return nil
        }
    }

    /// Extracts the preset and the known keys from config file text.
    ///
    /// Lines starting with `#` (after leading whitespace), unknown keys and
    /// non-integer values are ignored. A later line wins over an earlier one.
    ///
    /// - Parameter text: Contents of the config file.
    /// - Returns: The parsed configuration; empty if nothing matched.
    static func parse(_ text: String) -> LatencyConfig {
        var config = LatencyConfig(preset: nil, values: [:])
        for raw in text.split(separator: "\n") {
            let line = raw.trimmingCharacters(in: .whitespaces)
            if line.hasPrefix("#") { continue }
            let parts = line.split(separator: "=", maxSplits: 1).map {
                $0.trimmingCharacters(in: .whitespaces)
            }
            guard parts.count == 2 else { continue }
            if parts[0] == "preset" {
                config.preset = parts[1]
            } else if keys.contains(parts[0]), let value = Int(parts[1]) {
                config.values[parts[0]] = value
            }
        }
        return config
    }

    /// Replaces known keys in place, appends new ones, drops known keys the
    /// config no longer sets (the app owns them), keeps everything else.
    /// The preset line goes last: the driver applies presets before keys anyway,
    /// and set-latency.sh writes it the same way.
    ///
    /// Duplicate known keys collapse to one line, and empty lines are dropped.
    ///
    /// - Parameters:
    ///   - config: The settings to write.
    ///   - original: Current file contents whose foreign lines are kept.
    /// - Returns: The new file contents, ending in a newline.
    static func render(_ config: LatencyConfig, preserving original: String) -> String {
        var written = Set<String>()
        var lines: [String] = []
        for raw in original.split(separator: "\n", omittingEmptySubsequences: false) {
            let line = String(raw)
            let key = line.split(separator: "=", maxSplits: 1).first
                .map { $0.trimmingCharacters(in: .whitespaces) } ?? ""
            if key == "preset" { continue }
            if keys.contains(key) {
                if let value = config.values[key], !written.contains(key) {
                    lines.append("\(key)=\(value)")
                    written.insert(key)
                }
            } else if line.isEmpty {
                continue
            } else {
                lines.append(line)
            }
        }
        for key in keys where config.values[key] != nil && !written.contains(key) {
            lines.append("\(key)=\(config.values[key]!)")
        }
        if let preset = config.preset { lines.append("preset=\(preset)") }
        return lines.joined(separator: "\n") + "\n"
    }

    /// Reads and parses the config file.
    ///
    /// - Returns: The parsed configuration and the raw text; both empty if the
    ///   file is missing or unreadable.
    static func load() -> (config: LatencyConfig, text: String) {
        let text = (try? String(contentsOfFile: path, encoding: .utf8)) ?? ""
        return (parse(text), text)
    }

    /// Writes the configuration atomically, keeping the file's other lines.
    ///
    /// - Parameter config: The settings to write.
    /// - Throws: The file system error if the file cannot be written.
    static func save(_ config: LatencyConfig) throws {
        let original = (try? String(contentsOfFile: path, encoding: .utf8)) ?? ""
        try render(config, preserving: original).write(toFile: path, atomically: true, encoding: .utf8)
    }

    /// Splits a config line into trimmed key and value; `nil` for comments and lines without `=`.
    private static func keyValue(_ raw: Substring) -> (key: String, value: String)? {
        let line = raw.trimmingCharacters(in: .whitespaces)
        if line.hasPrefix("#") { return nil }
        let parts = line.split(separator: "=", maxSplits: 1, omittingEmptySubsequences: false)
        guard parts.count == 2 else { return nil }
        return (parts[0].trimmingCharacters(in: .whitespaces),
                parts[1].trimmingCharacters(in: .whitespaces))
    }

    /// The device's own name (`name.<serial>=`), as the driver reads it
    /// (plugin/device_name_inc.h): the last line wins, an empty value counts as absent.
    ///
    /// - Parameters:
    ///   - serial: USB serial number from the driver status.
    ///   - text: Contents of the config file.
    /// - Returns: The name, or `nil` if the device has none of its own.
    static func name(for serial: String, in text: String) -> String? {
        var name: String?
        for raw in text.split(separator: "\n") {
            if let line = keyValue(raw), line.key == "name.\(serial)" {
                name = line.value.isEmpty ? nil : line.value
            }
        }
        return name
    }

    /// Sets the device's `name.<serial>=` line like `a8dj-ctl name`: the first
    /// line is replaced, duplicates are dropped, a missing line is appended,
    /// and an empty name removes it. Only the first line of `name` counts.
    ///
    /// - Parameters:
    ///   - name: New name.
    ///   - serial: USB serial number from the driver status.
    ///   - original: Current file contents whose other lines are kept.
    /// - Returns: The new file contents, ending in a newline unless empty.
    static func renderName(_ name: String, for serial: String, preserving original: String) -> String {
        let key = "name.\(serial)"
        let value = (name.split(whereSeparator: \.isNewline).first.map(String.init) ?? "")
            .trimmingCharacters(in: .whitespaces)
        var written = value.isEmpty
        var lines: [String] = []
        for raw in original.split(separator: "\n") {
            if keyValue(raw)?.key == key {
                if !written { lines.append("\(key)=\(value)") }
                written = true
            } else {
                lines.append(String(raw))
            }
        }
        if !written { lines.append("\(key)=\(value)") }
        return lines.isEmpty ? "" : lines.joined(separator: "\n") + "\n"
    }

    /// Writes the device's name atomically, keeping the file's other lines.
    ///
    /// - Parameters:
    ///   - name: New name, empty to remove the device's own name.
    ///   - serial: USB serial number from the driver status.
    /// - Throws: The file system error if the file cannot be written.
    static func saveName(_ name: String, for serial: String) throws {
        let original = (try? String(contentsOfFile: path, encoding: .utf8)) ?? ""
        try renderName(name, for: serial, preserving: original).write(toFile: path, atomically: true, encoding: .utf8)
    }

    /// The converter/FIFO part of a8dj-loopback's round trip ("hardware path ... = X ms"),
    /// split evenly between input and output since one cable cannot tell them apart.
    ///
    /// - Parameter output: Complete stdout/stderr text of an a8dj-loopback run.
    /// - Returns: Half of the measured hardware path in microseconds for each
    ///   direction, or `nil` if no parsable "hardware path" line is found.
    static func hwLatencyUs(fromLoopbackOutput output: String) -> (inUs: Int, outUs: Int)? {
        for line in output.split(separator: "\n") where line.contains("hardware path") {
            guard let eq = line.range(of: "= "), let ms = line.range(of: " ms", range: eq.upperBound..<line.endIndex),
                  let value = Double(line[eq.upperBound..<ms.lowerBound]) else { continue }
            let half = Int((value * 1000 / 2).rounded())
            return (half, half)
        }
        return nil
    }
}
