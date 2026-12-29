// SPDX-License-Identifier: BSL-1.0
import Foundation
import VspkControl

/// The daemon, through vspk/control.h.
final class DaemonControl: Control, @unchecked Sendable {
    // Written once in open(), before anything uses it.
    private var control: OpaquePointer?
    private var receive: (@MainActor @Sendable (ControlEvent) -> Void)?
    // The calls block for up to 30 s, so they stay away from the threads that Swift shares among tasks. An
    // import takes seconds and must not hold up the settings.
    private let changes = DispatchQueue(label: "vspk.app.changes", qos: .userInitiated)
    private let files = DispatchQueue(label: "vspk.app.files", qos: .userInitiated)

    /// Lives as long as the app: the library's callbacks point to it.
    func open(_ receive: @escaping @MainActor @Sendable (ControlEvent) -> Void) {
        self.receive = receive
        var callbacks = vspk_control_callbacks()
        callbacks.size = MemoryLayout<vspk_control_callbacks>.size
        callbacks.context = Unmanaged.passRetained(self).toOpaque()
        callbacks.on_connection = { context, result in
            DaemonControl.from(context).send(.connection(Connection(result)))
        }
        callbacks.on_state = { context, state in
            DaemonControl.from(context).send(.state(ServiceState(state!.pointee)))
        }
        callbacks.on_outputs = { context, outputs, count in
            let all = UnsafeBufferPointer(start: outputs, count: count).map(Output.init)
            DaemonControl.from(context).send(.outputs(all))
        }
        callbacks.on_levels = { context, levels in
            let input = withUnsafeBytes(of: levels!.pointee.input) { Array($0.bindMemory(to: Float.self)) }
            DaemonControl.from(context).send(.levels(input))
        }
        if vspk_control_open(&callbacks, &control) != VSPK_OK { send(.connection(.noService)) }
    }

    private static func from(_ context: UnsafeMutableRawPointer?) -> DaemonControl {
        Unmanaged<DaemonControl>.fromOpaque(context!).takeUnretainedValue()
    }

    private func send(_ event: ControlEvent) {
        guard let receive = receive else { return }
        // Not a task: tasks may overtake each other.
        DispatchQueue.main.async { MainActor.assumeIsolated { receive(event) } }
    }

    func wantLevels(_ wanted: Bool) {
        if control != nil { vspk_control_want_levels(control, wanted) }
    }

    func set(_ setting: Setting) async -> Refusal? {
        await call(on: changes) { control, why, size in
            withC(setting) { vspk_control_set(control, $0, $1.rawValue, why, size) }
        }
    }

    func importHRTF(name: String, from file: URL) async -> Refusal? {
        await call(on: files) { control, why, size in
            // The daemon gets the open file and never learns its path.
            let descriptor = Darwin.open(file.path, O_RDONLY | O_CLOEXEC)
            guard descriptor >= 0 else {
                strlcpy(why, strerror(errno), size)
                return VSPK_ERROR_ARGUMENT
            }
            defer { close(descriptor) }
            return vspk_control_import_hrtf(control, name, descriptor, why, size)
        }
    }

    func deleteHRTF(name: String) async -> Refusal? {
        await call(on: files) { control, why, size in
            vspk_control_delete_hrtf(control, name, why, size)
        }
    }

    func resetSpeakerSetup() async -> Refusal? {
        await call(on: changes) { control, why, size in vspk_control_reset_speaker_setup(control, why, size) }
    }

    private func call(on queue: DispatchQueue,
                      _ body: @escaping @Sendable (OpaquePointer, UnsafeMutablePointer<CChar>, Int)
                          -> vspk_result) async -> Refusal? {
        await withCheckedContinuation { continuation in
            queue.async {
                guard let control = self.control else {
                    return continuation.resume(returning: Refusal(result: VSPK_ERROR_NO_DAEMON))
                }
                var why = [CChar](repeating: 0, count: 1024)
                let result = body(control, &why, why.count)
                continuation.resume(returning: result == VSPK_OK
                    ? nil : Refusal(result: result, why: why.withUnsafeBufferPointer { String(cString: $0.baseAddress!) }))
            }
        }
    }
}

// ---- Between C and Swift. What is pointed to is only valid during the call.

/// Calls `body` with a setting as vspk_control_set takes it.
func withC<Result>(_ setting: Setting,
                   _ body: (UnsafePointer<vspk_settings>, vspk_setting) -> Result) -> Result {
    var settings = vspk_settings()
    settings.size = MemoryLayout<vspk_settings>.size
    var copies: [UnsafeMutablePointer<CChar>] = []
    defer { copies.forEach { free($0) } }
    func copy(_ text: String) -> UnsafePointer<CChar> {
        copies.append(strdup(text))
        return UnsafePointer(copies.last!)
    }
    switch setting {
    case .output(let uid):
        settings.output = uid.map(copy)
        return body(&settings, VSPK_SETTING_OUTPUT)
    case .mode(let mode):
        settings.mode = vspk_mode(mode.rawValue)
        return body(&settings, VSPK_SETTING_MODE)
    case .apps(let apps):
        let ids: [UnsafePointer<CChar>?] = apps.map(copy)
        return ids.withUnsafeBufferPointer {
            settings.apps = $0.baseAddress
            settings.app_count = $0.count
            return body(&settings, VSPK_SETTING_APPS)
        }
    case .hold(let seconds):
        settings.hold_seconds = seconds
        return body(&settings, VSPK_SETTING_HOLD)
    case .buffer(let step):
        settings.buffer = vspk_buffer(step.rawValue)
        return body(&settings, VSPK_SETTING_BUFFER)
    case .rendering(let rendering):
        settings.rendering = vspk_rendering(rendering.rawValue)
        return body(&settings, VSPK_SETTING_RENDERING)
    case .hrtf(let name):
        settings.hrtf = copy(name)
        return body(&settings, VSPK_SETTING_HRTF)
    case .room(let amount, let hrtf):
        settings.hrtf = copy(hrtf)
        settings.room = amount
        return body(&settings, vspk_setting(VSPK_SETTING_OF_HRTF.rawValue | VSPK_SETTING_ROOM.rawValue))
    case .angles(let angles, let hrtf):
        settings.hrtf = copy(hrtf)
        var which = VSPK_SETTING_OF_HRTF.rawValue
        if let front = angles[.front] {
            settings.front_angle = front
            which |= VSPK_SETTING_FRONT_ANGLE.rawValue
        }
        if let side = angles[.side] {
            settings.side_angle = side
            which |= VSPK_SETTING_SIDE_ANGLE.rawValue
        }
        if let rear = angles[.rear] {
            settings.rear_angle = rear
            which |= VSPK_SETTING_REAR_ANGLE.rawValue
        }
        return body(&settings, vspk_setting(which))
    }
}

private func text(_ c: UnsafePointer<CChar>?) -> String? { c.map { String(cString: $0) } }

extension Connection {
    init(_ result: vspk_result) {
        switch result {
        case VSPK_OK: self = .connected
        case VSPK_ERROR_VERSION: self = .otherVersion
        default: self = .noService
        }
    }
}

extension Output {
    init(_ c: vspk_output) {
        self.init(uid: text(c.uid) ?? "", name: text(c.name) ?? "", rate: c.rate)
    }
}

extension RouterStatus {
    init(_ c: vspk_status) {
        self.init(state: RouterState(rawValue: c.state.rawValue) ?? .stopped, attached: c.attached,
                  playing: c.playing, rate: c.sample_rate, latencyFrames: c.reported_latency_frames)
        let latencies = withUnsafeBytes(of: c.step_latency_frames) { Array($0.bindMemory(to: UInt32.self)) }
        for step in BufferStep.allCases {
            let frames = latencies[Int(step.rawValue - VSPK_BUFFER_LOW_LATENCY.rawValue)]
            if frames > 0 { stepLatencies[step] = frames }
        }
    }
}

extension Settings {
    init(_ c: vspk_settings) {
        output = text(c.output)
        outputName = text(c.output_name)
        mode = Mode(rawValue: c.mode.rawValue) ?? .onDemand
        apps = UnsafeBufferPointer(start: c.apps, count: c.app_count).compactMap(text)
        hold = c.hold_seconds
        buffer = BufferStep(rawValue: c.buffer.rawValue).map(Buffer.step) ?? .frames(c.buffer_frames)
        rendering = Rendering(rawValue: c.rendering.rawValue) ?? .binaural
        hrtf = text(c.hrtf) ?? ""
        room = c.room
        angles = Angles(front: c.front_angle, side: c.side_angle, rear: c.rear_angle)
    }
}

extension ServiceState {
    init(_ c: vspk_control_state) {
        version = text(c.version) ?? ""
        settings = Settings(c.settings.pointee)
        router = c.status.map { RouterStatus($0.pointee) }
        renderingUsed = Rendering(rawValue: c.rendering_used.rawValue) ?? .downmix
        error = text(c.error)
        // One of a later version is not known here either.
        speakerSetup = SpeakerSetup(rawValue: c.speaker_setup.rawValue) ?? .unknown
        hrtfs = UnsafeBufferPointer(start: c.hrtfs, count: c.hrtf_count).map {
            HRTF(name: text($0.name) ?? "", shipped: $0.shipped, room: $0.room,
                 angles: Angles(front: $0.front_angle, side: $0.side_angle, rear: $0.rear_angle))
        }
    }
}
