import Foundation

/// Translates an English UI text through Localizable.strings (de.lproj, ja.lproj).
///
/// The English text is the key, so a missing translation, or a build without
/// the bundle (the unit tests), falls back to English.
///
/// - Parameter english: English text, a string literal (tests/localization_test.swift
///   collects these to check the translations).
/// - Returns: The text in the app's current language.
func L(_ english: String) -> String {
    NSLocalizedString(english, comment: "")
}

/// Choice of the language menu, stored as the app's own `AppleLanguages` default.
enum AppLanguage: CaseIterable {
    case system, english, german, japanese

    /// UserDefaults key macOS reads at launch to pick the app's localization.
    static let defaultsKey = "AppleLanguages"

    /// Value for `AppleLanguages`; `nil` removes the override and follows macOS.
    var appleLanguages: [String]? {
        switch self {
        case .system: return nil
        case .english: return ["en"]
        case .german: return ["de"]
        case .japanese: return ["ja"]
        }
    }

    /// Menu title, each language in its own name.
    var title: String {
        switch self {
        case .system: return L("System")
        case .english: return "English"
        case .german: return "Deutsch"
        case .japanese: return "日本語"
        }
    }

    /// The choice an `AppleLanguages` value stands for; unknown values count as system.
    ///
    /// - Parameter appleLanguages: The app's own `AppleLanguages` value, if any.
    init(appleLanguages: [String]?) {
        self = Self.allCases.first { $0 != .system && $0.appleLanguages == appleLanguages } ?? .system
    }

    /// The choice currently stored for this app (not the global macOS setting).
    static var current: AppLanguage {
        AppLanguage(appleLanguages: UserDefaults.standard.persistentDomain(
            forName: Bundle.main.bundleIdentifier ?? "")?[defaultsKey] as? [String])
    }

    /// Stores the choice; it applies at the next launch.
    func store() {
        if let value = appleLanguages {
            UserDefaults.standard.set(value, forKey: Self.defaultsKey)
        } else {
            UserDefaults.standard.removeObject(forKey: Self.defaultsKey)
        }
    }
}
