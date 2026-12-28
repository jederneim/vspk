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
    var rendering = Rendering.binaural
    var hrtf = ""  // "" = the one that is shipped
    var room = 0.5
    var angles = Angles()
}

/// One change of one setting.
enum Setting: Equatable, Sendable {
    case output(String?), mode(Mode), apps([String]), hold(Double)
    case rendering(Rendering), hrtf(String), room(Double)
    case angles([SpeakerPair: Double])  // of these pairs only

    enum Kind: Sendable { case output, mode, apps, hold, rendering, hrtf, room, angles }

    var kind: Kind {
        switch self {
        case .output: return .output
        case .mode: return .mode
        case .apps: return .apps
        case .hold: return .hold
        case .rendering: return .rendering
        case .hrtf: return .hrtf
        case .room: return .room
        case .angles: return .angles
        }
    }

    func apply(to settings: inout Settings) {
        switch self {
        case .output(let uid): settings.output = uid
        case .mode(let mode): settings.mode = mode
        case .apps(let apps): settings.apps = apps
        case .hold(let seconds): settings.hold = seconds
        case .rendering(let rendering): settings.rendering = rendering
        case .hrtf(let name): settings.hrtf = name
        case .room(let amount): settings.room = amount
        case .angles(let angles): for (pair, degrees) in angles { settings.angles[pair] = degrees }
        }
    }

    func isIn(_ settings: Settings) -> Bool {
        var changed = settings
        apply(to: &changed)
        return changed == settings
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
}

struct ServiceState: Equatable, Sendable {
    var version = ""
    var settings = Settings()
    var router: RouterStatus?
    var renderingUsed = Rendering.downmix
    var error: String?
    var hrtfs: [HRTF] = []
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
}
