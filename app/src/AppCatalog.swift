// SPDX-License-Identifier: BSL-1.0
import AppKit
import UniformTypeIdentifiers

struct AppInfo: Identifiable, Equatable {
    var id: String       // bundle identifier
    var name: String
    var path: String?    // nil: not on this Mac

    @MainActor var icon: NSImage {
        path.map { NSWorkspace.shared.icon(forFile: $0) } ?? NSWorkspace.shared.icon(for: .applicationBundle)
    }
}

/// The apps of this Mac.
@MainActor
enum AppCatalog {
    static func app(_ id: String) -> AppInfo {
        guard let url = NSWorkspace.shared.urlForApplication(withBundleIdentifier: id) else {
            return AppInfo(id: id, name: id, path: nil)
        }
        return AppInfo(id: id, name: name(of: url), path: url.path)
    }

    /// Those with a Dock icon, without this one.
    static func running() -> [AppInfo] {
        var found: [String: AppInfo] = [:]
        for app in NSWorkspace.shared.runningApplications where app.activationPolicy == .regular {
            guard let id = app.bundleIdentifier, id != Bundle.main.bundleIdentifier else { continue }
            found[id] = AppInfo(id: id, name: app.localizedName ?? id, path: app.bundleURL?.path)
        }
        return found.values.sorted { $0.name.localizedStandardCompare($1.name) == .orderedAscending }
    }

    static func identifier(of url: URL) -> String? { Bundle(url: url)?.bundleIdentifier }

    static func name(of url: URL) -> String {
        let name = FileManager.default.displayName(atPath: url.path)
        return name.hasSuffix(".app") ? String(name.dropLast(4)) : name
    }
}
