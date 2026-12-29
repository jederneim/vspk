// SPDX-License-Identifier: BSL-1.0
import Foundation
import VspkControl

/// What the app says, as far as it depends on what happens.
enum Texts {
    struct Status: Equatable {
        enum Kind { case playing, ready, waiting, problem }
        var kind: Kind
        var title: String
        var detail: String
    }

    static func name(_ tab: SettingsModel.Tab) -> String {
        switch tab {
        case .output: return "Output"
        case .speakers: return "Speakers"
        case .operation: return "Operation"
        }
    }

    // ---- The angles

    static func name(_ pair: SpeakerPair) -> String {
        switch pair {
        case .front: return "Front"
        case .side: return "Side"
        case .rear: return "Rear"
        }
    }

    static func angle(_ pair: SpeakerPair) -> String { "Angle of the \(name(pair).lowercased()) speakers" }

    static func angleRange(_ pair: SpeakerPair) -> String {
        "Enter an angle from \(Int(pair.range.lowerBound)) to \(Int(pair.range.upperBound)) degrees for the "
            + "\(name(pair).lowercased()) speakers."
    }

    // ---- The router

    static func status(_ state: ServiceState) -> Status {
        guard state.settings.output != nil else {
            return Status(kind: .waiting, title: "No output chosen",
                          detail: "Choose one under Output. Until then, Virtual Speakers is hidden from other apps.")
        }
        let output = state.settings.outputName.flatMap { $0.isEmpty ? nil : "“\($0)”" } ?? "The output"
        guard let router = state.router else {
            // Another output or buffer needs a new one, which takes a moment.
            guard let why = state.error else {
                return Status(kind: .waiting, title: "Starting", detail: "\(output) is being started.")
            }
            return Status(kind: .problem, title: "Not running",
                          detail: "\(error(why)) This is tried again every few seconds.")
        }
        switch router.state {
        case .missing:
            return Status(kind: .waiting, title: "Output not connected",
                          detail: "\(output) is not there. The sound goes on when it is back.")
        case .busy:
            return Status(kind: .waiting, title: "In use elsewhere",
                          detail: "Another user or program plays Virtual Speakers now. This one goes on when that ends.")
        case .stopped, .starting, .running, .idle:
            break
        }
        guard router.attached else {
            return Status(kind: .problem, title: "Connecting to the audio driver",
                          detail: "No sound can be played until it answers.")
        }
        switch router.state {
        case .running where router.playing:
            return Status(kind: .playing, title: "Playing", detail: "On \(output).")
        case .running:
            return Status(kind: .ready, title: "Ready", detail: "\(output) is on, and nothing plays.")
        case .idle:
            return Status(kind: .ready, title: "Ready", detail: "\(output) is off until something plays.")
        case .starting:
            return Status(kind: .waiting, title: "Starting", detail: "\(output) is being started.")
        case .stopped, .missing, .busy:
            return Status(kind: .waiting, title: "Stopped", detail: "\(output) starts again when it is needed.")
        }
    }

    /// "48 kHz", "44.1 kHz"
    static func rate(_ hertz: UInt32) -> String {
        let kilohertz = Double(hertz) / 1000
        return kilohertz == kilohertz.rounded()
            ? "\(Int(kilohertz)) kHz" : "\((kilohertz * 1000).rounded() / 1000) kHz"
    }

    static func latency(_ router: RouterStatus) -> String { milliseconds(router.latencyFrames, router.rate) }

    /// Empty if it is not known.
    static func latency(_ step: BufferStep, _ router: RouterStatus?) -> String {
        guard let router = router, router.rate > 0, let frames = router.stepLatencies[step] else { return "" }
        return "about \(milliseconds(frames, router.rate))"
    }

    private static func milliseconds(_ frames: UInt32, _ rate: UInt32) -> String {
        "\(Int((Double(frames) * 1000 / Double(rate)).rounded())) ms"
    }

    // ---- The speaker setup of macOS

    static let fullSetup = "“\(SpeakerSetup.rear71.name!)”"

    static func setup(_ setup: SpeakerSetup) -> String {
        let what = setup.name.map { "is set to “\($0)”" } ?? "has speakers that were assigned by hand"
        return "In Audio MIDI Setup, Virtual Speakers \(what). With this, apps leave channels out of surround sound or "
            + "mix them together. \(fullSetup) lets them play all of them."
    }

    // ---- Errors

    /// The daemon's and the router's own texts, in words for people who do not know what a router is. What is
    /// not listed is shown as it is. A test looks for each of them in the sources.
    static let plain = [
        "no such output device": "The output is not connected any more.",
        "this device cannot be the output":
            "This device cannot be used. It may contain Virtual Speakers itself, or have an unusual sample rate or latency.",
        "the output device cannot be started":
            "The output could not be started. Another app may be using it exclusively.",
        "no answer from the broker (is Virtual Speakers installed?)":
            "A part of Virtual Speakers does not answer. If this stays, install Virtual Speakers again.",
        "the broker refuses this program":
            "The parts of Virtual Speakers do not belong together. Install it again.",
        "another router is running": "Another user or program plays Virtual Speakers now.",
        "the settings cannot be saved":
            "The settings could not be saved, so nothing was changed. The disk may be full.",
        "the settings could not be read; the defaults are used":
            "The saved settings could not be read, so everything is back to the defaults.",
        "the broker has gone": "A part of Virtual Speakers stopped. It starts again by itself.",
        "the audio system does not answer": "The audio system of macOS does not answer.",
        "the audio system does not let the Mac sleep":
            "The Mac may stay awake while the output is on.",
        "the file does not contain free-field HRIRs (SimpleFreeFieldHRIR)":
            "This SOFA file does not contain an HRTF that can be used.",
        "not a readable SOFA file": "This is not a SOFA file, or it is damaged.",
        "unsupported SOFA file": "This kind of SOFA file cannot be used.",
        "the import crashed": "The file is probably damaged.",
        "there are too many HRTFs": "There are too many HRTFs. Remove one first.",
        "there is no such HRTF": "This HRTF is not there any more.",
        "Virtual Speakers is hidden": "Virtual Speakers is hidden from other apps at the moment.",
        "macOS refuses the speaker setup":
            "macOS did not accept the speaker setup. Try it in Audio MIDI Setup, under Configure Speakers.",
        "no answer from the daemon": "The background service did not answer. Try again.",
        "the daemon has another version":
            "The app and its background service have different versions. Quit the app and open it again.",
    ]

    /// Parts of longer texts, in the words of the app. The test looks for these too.
    static let parts = [
        "the default HRTF": "the included HRTF",
        "; the default one is used instead": ". The included one is used instead",
        "; the downmix is used instead": ". Plain stereo is used instead",
    ]

    static func error(_ message: String) -> String {
        if let known = plain[message] { return known }
        // Some have more after them, such as the name of a file.
        let start = plain.keys.filter { message.hasPrefix($0) }.max { $0.count < $1.count }
        if let start = start, let known = plain[start] {
            let rest = message.dropFirst(start.count).drop { $0 == "." || $0 == ":" || $0 == " " }
            // A number in parentheses means something to a developer only.
            let isCode = rest.hasPrefix("(") && rest.hasSuffix(")")
                && rest.dropFirst().dropLast().allSatisfy(\.isNumber)
            return rest.isEmpty || isCode ? known : "\(known) \(sentence(String(rest)))"
        }
        return sentence(parts.reduce(message) { $0.replacingOccurrences(of: $1.key, with: $1.value) })
    }

    static func refusal(_ refusal: Refusal) -> String {
        if !refusal.why.isEmpty { return error(refusal.why) }
        switch refusal.result {
        case VSPK_ERROR_NO_DAEMON: return error("no answer from the daemon")
        case VSPK_ERROR_VERSION: return error("the daemon has another version")
        case VSPK_ERROR_DEVICE_NOT_FOUND: return error("no such output device")
        case VSPK_ERROR_DEVICE_REFUSED: return error("this device cannot be the output")
        case VSPK_ERROR_OUTPUT: return error("the output device cannot be started")
        case VSPK_ERROR_SAVE: return error("the settings cannot be saved")
        default: return "This is not possible (error \(refusal.result.rawValue))."
        }
    }

    private static func sentence(_ text: String) -> String {
        guard let first = text.first else { return text }
        let end = text.last.map { ".!?".contains($0) } ?? true
        return first.uppercased() + text.dropFirst() + (end ? "" : ".")
    }

    // ---- Without the daemon

    static func failureTitle(_ why: Connection) -> String {
        why == .otherVersion ? "The app and its background service do not match"
            : "The background service does not answer"
    }

    /// Paragraphs.
    static func failureAdvice(_ why: Connection, backgroundItems: Bool) -> [String] {
        if why == .otherVersion {
            return ["They have different versions, as after an update. Quit this app and open it again.",
                    "If that does not help, log out and in again, or install Virtual Speakers once more."]
        }
        var all = ["Without it, Virtual Speakers plays nothing. It starts by itself when you log in, "
            + "and this window connects to it as soon as it is there."]
        if backgroundItems {
            all.append("If this message stays, check in System Settings, under General > Login Items, "
                + "that Virtual Speakers is allowed in the background. Then log out and in again.")
        } else {
            all.append("If this message stays, log out and in again.")
        }
        all.append("If that does not help, install Virtual Speakers once more.")
        return all
    }

    // ---- Choices

    static func name(_ mode: Mode) -> String {
        switch mode {
        case .onDemand: return "On demand"
        case .always: return "Always"
        case .apps: return "For certain apps"
        }
    }

    static func explanation(_ mode: Mode) -> String {
        switch mode {
        case .onDemand:
            return "The output is on only while something plays, and a little longer. The first sound after a "
                + "pause loses its beginning, usually less than a fifth of a second. Good for music and films."
        case .always:
            return "The output is on all the time, so every sound is complete. Good if you miss the beginning "
                + "of short sounds such as alerts. The Mac can still go to sleep."
        case .apps:
            return "The output is on as long as one of the apps you list is open, so their sounds are complete. "
                + "For everything else it works as on demand. Good for games and calls."
        }
    }

    static func name(_ step: BufferStep) -> String {
        switch step {
        case .lowLatency: return "Low latency"
        case .standard: return "Standard"
        case .stable: return "Stable"
        }
    }

    static func explanation(_ step: BufferStep) -> String {
        switch step {
        case .lowLatency: return "For games and playing instruments. The sound may break up when the Mac is busy."
        case .standard: return "Good for nearly everything."
        case .stable: return "If the sound breaks up with Standard, as it can at high sample rates on a busy Mac."
        }
    }

    static func buffer(frames: UInt32) -> String {
        "The buffer is set to \(frames) frames, which is none of these steps. Choosing one replaces it."
    }

    static func name(_ rendering: Rendering) -> String {
        rendering == .binaural ? "Binaural" : "Plain stereo"
    }

    static func explanation(_ rendering: Rendering) -> String {
        rendering == .binaural
            ? "Each channel sounds like a speaker standing around you. For headphones."
            : "All channels are mixed down to left and right. For loudspeakers, or if you prefer it."
    }

    // ---- Channels, in the order of the ring

    static let channels: [(short: String, long: String)] = [
        ("L", "Front left"), ("R", "Front right"), ("C", "Center"), ("LFE", "Low frequencies"),
        ("Ls", "Side left"), ("Rs", "Side right"), ("Rls", "Rear left"), ("Rrs", "Rear right"),
    ]

    static func level(_ decibels: Double) -> String {
        if decibels <= LevelsModel.floor { return "Silent" }
        return decibels > 0 ? "Above full scale" : "\(Int(decibels.rounded())) decibels"
    }
}
