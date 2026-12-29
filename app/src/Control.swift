// SPDX-License-Identifier: BSL-1.0
//
// What the app knows of the daemon (docs/SPEC.md 12), as Swift values. DaemonControl is the real thing; the
// tests and the demo have another.
import Foundation
import VspkControl

enum Mode: UInt32, CaseIterable, Sendable {
    case always = 0, onDemand, apps
}

enum Rendering: UInt32, CaseIterable, Sendable {
    case binaural = 0, downmix
}

/// How large the IO buffer of the output is (docs/SPEC.md 5.1).
enum BufferStep: UInt32, CaseIterable, Sendable {
    case lowLatency = 1, standard, stable
}

enum Buffer: Equatable, Sendable {
    case step(BufferStep)
    case frames(UInt32)  // from the command line or an old settings file; the app only shows it
}

/// Two speakers with the same angle, one on each side.
enum SpeakerPair: CaseIterable, Sendable {
    case front, side, rear

    /// In degrees.
    var range: ClosedRange<Double> {
        switch self {
        case .front: return VSPK_FRONT_ANGLE_MIN...VSPK_FRONT_ANGLE_MAX
        case .side: return VSPK_SIDE_ANGLE_MIN...VSPK_SIDE_ANGLE_MAX
        case .rear: return VSPK_REAR_ANGLE_MIN...VSPK_REAR_ANGLE_MAX
        }
    }
}

struct Angles: Equatable, Sendable {
    var front = VSPK_FRONT_ANGLE_DEFAULT
    var side = VSPK_SIDE_ANGLE_DEFAULT
    var rear = VSPK_REAR_ANGLE_DEFAULT

    subscript(pair: SpeakerPair) -> Double {
        get {
            switch pair {
            case .front: return front
            case .side: return side
            case .rear: return rear
            }
        }
        set {
            switch pair {
            case .front: front = newValue
            case .side: side = newValue
            case .rear: rear = newValue
            }
        }
    }
}

struct Settings: Equatable, Sendable {
    var output: String?
    var outputName: String?
    var mode = Mode.onDemand
    var apps: [String] = []
    var hold = 10.0
    var buffer = Buffer.step(.standard)
    var rendering = Rendering.binaural
    var hrtf = ""  // "" = the one that is shipped
    var room = 0.5
    var angles = Angles()
}

/// One change of one setting. HRTFs have the names of the setting: "" = the shipped one.
enum Setting: Equatable, Sendable {
    case output(String?), mode(Mode), apps([String]), hold(Double), buffer(BufferStep)
    case rendering(Rendering), hrtf(String)
    // These belong to an HRTF, which need not be the chosen one by the time the daemon gets them.
    case room(Double, of: String)
    case angles([SpeakerPair: Double], of: String)  // of these pairs only

    /// Of several changes of one kind only the last counts.
    enum Kind: Hashable, Sendable {
        case output, mode, apps, hold, buffer, rendering, hrtf, room(of: String), angles(of: String)

        /// The HRTF that it belongs to.
        var owner: String? {
            switch self {
            case .room(let hrtf), .angles(let hrtf): return hrtf
            default: return nil
            }
        }
    }

    var kind: Kind {
        switch self {
        case .output: return .output
        case .mode: return .mode
        case .apps: return .apps
        case .hold: return .hold
        case .buffer: return .buffer
        case .rendering: return .rendering
        case .hrtf: return .hrtf
        case .room(_, let hrtf): return .room(of: hrtf)
        case .angles(_, let hrtf): return .angles(of: hrtf)
        }
    }
}

struct Output: Equatable, Sendable {
    var uid: String
    var name: String
    var rate: UInt32
}

struct HRTF: Equatable, Sendable {
    var name: String
    var shipped: Bool
    // What the settings have when it is chosen.
    var room = 0.5
    var angles = Angles()
}

enum RouterState: UInt32, Sendable {
    case stopped = 0, starting, running, missing, idle, busy
}

/// Only what the app shows, so that equal values mean that nothing has to be drawn again.
struct RouterStatus: Equatable, Sendable {
    var state: RouterState
    var attached: Bool
    var playing: Bool
    var rate: UInt32           // Hz, 0 = not known
    var latencyFrames: UInt32
    /// What the latency is or would be with each step. Those that are not known are missing.
    var stepLatencies: [BufferStep: UInt32] = [:]
}

/// The speakers that Audio MIDI Setup has for Virtual Speakers (docs/SPEC.md 11).
enum SpeakerSetup: UInt32, CaseIterable, Sendable {
    case unknown = 0, rear71, surround51, stereo, quadraphonic, surround61, surround71, hexagonal, octagonal, other

    /// As Audio MIDI Setup calls it. Nil: it has no name.
    var name: String? {
        self == .other ? nil : vspk_speaker_setup_name(vspk_speaker_setup(rawValue)).map { String(cString: $0) }
    }

    /// Apps leave out or mix together what would be sound of its own. 5.1 can be a sensible choice (F-147).
    var losesChannels: Bool { ![.unknown, .rear71, .surround51].contains(self) }
}

struct ServiceState: Equatable, Sendable {
    var version = ""
    var settings = Settings()
    var router: RouterStatus?
    var renderingUsed = Rendering.downmix
    var error: String?
    var hrtfs: [HRTF] = []
    var speakerSetup = SpeakerSetup.unknown

    /// The chosen HRTF, "" for the shipped one also if it was set by its name.
    var chosenHRTF: String {
        hrtfs.first { $0.shipped }?.name == settings.hrtf ? "" : settings.hrtf
    }

    private func index(of hrtf: String) -> Int? {
        hrtfs.firstIndex { hrtf.isEmpty ? $0.shipped : $0.name == hrtf && !$0.shipped }
    }

    func angles(of hrtf: String) -> Angles {
        hrtf == chosenHRTF ? settings.angles : index(of: hrtf).map { hrtfs[$0].angles } ?? Angles()
    }

    /// Changes it as the daemon would.
    mutating func apply(_ setting: Setting) {
        switch setting {
        case .output(let uid): settings.output = uid
        case .mode(let mode): settings.mode = mode
        case .apps(let apps): settings.apps = apps
        case .hold(let seconds): settings.hold = seconds
        case .buffer(let step): settings.buffer = .step(step)
        case .rendering(let rendering): settings.rendering = rendering
        case .hrtf(let name):
            guard name != settings.hrtf else { return }
            settings.hrtf = name
            // One that is not in the list has just been imported.
            let own = index(of: chosenHRTF).map { hrtfs[$0] } ?? HRTF(name: name, shipped: false)
            settings.room = own.room
            settings.angles = own.angles
        case .room(let amount, let hrtf):
            if hrtf == chosenHRTF { settings.room = amount }
            if let index = index(of: hrtf) { hrtfs[index].room = amount }
        case .angles(let angles, let hrtf):
            for (pair, degrees) in angles {
                if hrtf == chosenHRTF { settings.angles[pair] = degrees }
                if let index = index(of: hrtf) { hrtfs[index].angles[pair] = degrees }
            }
        }
    }

    func has(_ setting: Setting) -> Bool {
        var changed = self
        changed.apply(setting)
        return changed == self
    }
}

enum Connection: Equatable, Sendable {
    case connected, noService, otherVersion
}

/// Why something was not done. `why` is the daemon's own text and may be empty.
struct Refusal: Error, Equatable, Sendable {
    var result: vspk_result
    var why = ""

    static func == (a: Refusal, b: Refusal) -> Bool {
        a.result.rawValue == b.result.rawValue && a.why == b.why
    }
}

enum ControlEvent: Sendable {
    case connection(Connection)
    case state(ServiceState)
    case outputs([Output])
    case levels([Float])  // 8 channels, 1 = full scale
}

protocol Control: AnyObject, Sendable {
    /// Once, before anything else. The events come in order.
    func open(_ receive: @escaping @MainActor @Sendable (ControlEvent) -> Void)
    func wantLevels(_ wanted: Bool)
    // These may take as long as the audio system does. Nil: done.
    func set(_ setting: Setting) async -> Refusal?
    func importHRTF(name: String, from file: URL) async -> Refusal?
    func deleteHRTF(name: String) async -> Refusal?
    /// To "7.1 Rear Surround"
    func resetSpeakerSetup() async -> Refusal?
}
