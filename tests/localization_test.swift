// localization_test: every L("…") text of the app has a German and a Japanese
// translation with the same format placeholders, and the language menu maps
// to AppleLanguages and back.
import Foundation

@main
struct LocalizationTest {
    /// English source texts passed to L(), unescaped like the compiler does.
    static func sourceKeys() -> Set<String> {
        let regex = try! NSRegularExpression(pattern: #"\bL\("((?:[^"\\]|\\.)*)"\)"#)
        var keys = Set<String>()
        let dir = "../app/Sources"
        for file in try! FileManager.default.contentsOfDirectory(atPath: dir) where file.hasSuffix(".swift") {
            let text = try! String(contentsOfFile: "\(dir)/\(file)", encoding: .utf8)
            for match in regex.matches(in: text, range: NSRange(text.startIndex..., in: text)) {
                let raw = String(text[Range(match.range(at: 1), in: text)!])
                keys.insert(raw.replacingOccurrences(of: "\\n", with: "\n")
                               .replacingOccurrences(of: "\\\"", with: "\"")
                               .replacingOccurrences(of: "\\\\", with: "\\"))
            }
        }
        return keys
    }

    /// Format placeholders such as %@, %d, %g or %1$@, without their positions, sorted.
    static func placeholders(_ text: String) -> [String] {
        let regex = try! NSRegularExpression(pattern: #"%(?:\d+\$)?([@dgf])"#)
        return regex.matches(in: text, range: NSRange(text.startIndex..., in: text))
            .map { String(text[Range($0.range(at: 1), in: text)!]) }.sorted()
    }

    /// Checks translations and the language mapping; a failed precondition traps.
    static func main() {
        let keys = sourceKeys()
        precondition(keys.count > 20, "L() texts not found: \(keys.count)")
        for language in ["de", "ja"] {
            let path = "../app/Resources/\(language).lproj/Localizable.strings"
            guard let table = NSDictionary(contentsOfFile: path) as? [String: String] else {
                preconditionFailure("\(path) missing or unreadable")
            }
            let missing = keys.subtracting(table.keys), extra = Set(table.keys).subtracting(keys)
            precondition(missing.isEmpty, "\(language): missing \(missing.sorted())")
            precondition(extra.isEmpty, "\(language): unused \(extra.sorted())")
            for (key, value) in table {
                precondition(placeholders(key) == placeholders(value), "\(language): placeholders differ in \(key)")
                precondition(!value.isEmpty, "\(language): empty translation for \(key)")
            }
        }
        precondition(FileManager.default.fileExists(atPath: "../app/Resources/en.lproj"))

        // Language menu: "system" removes the override, the others pin one language.
        precondition(AppLanguage.system.appleLanguages == nil)
        precondition(AppLanguage.german.appleLanguages == ["de"])
        precondition(AppLanguage(appleLanguages: ["ja"]) == .japanese)
        precondition(AppLanguage(appleLanguages: nil) == .system)
        precondition(AppLanguage(appleLanguages: ["fr"]) == .system)
        for language in AppLanguage.allCases {
            precondition(AppLanguage(appleLanguages: language.appleLanguages) == language)
        }
        print("PASS: \(keys.count) app texts translated (de, ja) with matching placeholders; language menu mapping")
    }
}
