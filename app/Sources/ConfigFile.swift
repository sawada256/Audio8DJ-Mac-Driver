import Foundation

/// The latency keys the driver reads from audio8dj.conf (usb_engine.c ApplyKey).
struct LatencyConfig: Equatable {
    var preset: String?
    var values: [String: Int]
}

/// Reads and writes /Users/Shared/audio8dj.conf without losing lines the app does not own.
enum ConfigFile {
    static let path = "/Users/Shared/audio8dj.conf"
    static let keys = ["uframes", "nbuf", "in_nbuf", "in_margin_us", "out_margin_us",
                       "hw_latency_in_us", "hw_latency_out_us"]
    static let presets = ["fast", "low", "mid", "safe"]

    /// Same numbers as usb_engine.c ApplyPreset.
    static func profile(_ name: String) -> [String: Int]? {
        switch name {
        case "fast": return ["uframes": 8, "nbuf": 3, "in_margin_us": 500]
        case "low": return ["uframes": 8, "nbuf": 4]
        case "mid": return ["uframes": 16, "nbuf": 3]
        case "safe": return ["uframes": 16, "nbuf": 4]
        default: return nil
        }
    }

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

    static func load() -> (config: LatencyConfig, text: String) {
        let text = (try? String(contentsOfFile: path, encoding: .utf8)) ?? ""
        return (parse(text), text)
    }

    static func save(_ config: LatencyConfig) throws {
        let original = (try? String(contentsOfFile: path, encoding: .utf8)) ?? ""
        try render(config, preserving: original).write(toFile: path, atomically: true, encoding: .utf8)
    }

    /// The converter/FIFO part of a8dj-loopback's round trip ("hardware path ... = X ms"),
    /// split evenly between input and output since one cable cannot tell them apart.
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
