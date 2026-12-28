// SPDX-License-Identifier: BSL-1.0
import Foundation

/// A license text from the bundle, complete.
struct License: Identifiable, Equatable {
    var id: String      // the file's name
    var title: String
    var part: String    // what it applies to
    var text: String

    // A test sees to it that every file in LICENSES/ is here. One that is not would still be shown.
    private static let known: [String: (title: String, part: String)] = [
        "LICENSE": ("Virtual Speakers", "The app, the background service and the driver"),
        "NullAudio.txt": ("NullAudio", "Sample code by Apple, on which the driver is based"),
        "SADIE-II.txt": ("SADIE II", "The included HRTF, for binaural rendering"),
        "libmysofa.txt": ("libmysofa", "Reads the SOFA files of imported HRTFs"),
    ]

    static func isKnown(_ file: String) -> Bool { known[file] != nil }

    /// The project's own first, then the others by title.
    static func all(in resources: URL) -> [License] {
        let folder = resources.appendingPathComponent("LICENSES")
        let others = (try? FileManager.default.contentsOfDirectory(atPath: folder.path)) ?? []
        let own = load(resources.appendingPathComponent("LICENSE"))
        return own + others.flatMap { load(folder.appendingPathComponent($0)) }
            .sorted { $0.title.localizedStandardCompare($1.title) == .orderedAscending }
    }

    private static func load(_ file: URL) -> [License] {
        guard let data = try? Data(contentsOf: file) else { return [] }
        let name = file.lastPathComponent
        let entry = known[name] ?? (title: name, part: "")
        return [License(id: name, title: entry.title, part: entry.part,
                        text: String(decoding: data, as: UTF8.self))]
    }
}
