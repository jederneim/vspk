// SPDX-License-Identifier: BSL-1.0
import Foundation
import VspkControl

/// Stands in for the daemon, for the tests and the demo. Behaves like it, but plays nothing.
final class FakeControl: Control, @unchecked Sendable {
    // Everything below is only used on the main thread.
    private var receive: (@MainActor @Sendable (ControlEvent) -> Void)?
    var state = ServiceState()
    var outputs: [Output] = []
    var connection = Connection.connected
    /// How long an answer takes, in seconds.
    var delay = 0.0
    /// What the next changes are answered with instead of being carried out.
    var refusal: Refusal?
    var importRefusal: Refusal?
    var deleteRefusal: Refusal?
    var setupRefusal: Refusal?
    /// The new state comes only with sendState().
    var holdsState = false

    private(set) var changes: [Setting] = []
    private(set) var imported: [String] = []
    private(set) var deleted: [String] = []
    private(set) var levelsWanted = false

    func open(_ receive: @escaping @MainActor @Sendable (ControlEvent) -> Void) {
        self.receive = receive
        DispatchQueue.main.async { self.connect() }
    }

    func connect() {
        send(.connection(connection))
        guard connection == .connected else { return }
        sendState()
        send(.outputs(outputs))
    }

    func sendState() { if connection == .connected { send(.state(state)) } }

    func send(_ event: ControlEvent) {
        MainActor.assumeIsolated { receive?(event) }
    }

    func wantLevels(_ wanted: Bool) { levelsWanted = wanted }

    @MainActor func set(_ setting: Setting) async -> Refusal? {
        changes.append(setting)
        // As they are now, not when the answer comes.
        let refusal = self.refusal
        await wait()
        if connection != .connected { return Refusal(result: VSPK_ERROR_NO_DAEMON) }
        if let refusal = refusal { return refusal }
        if case .output(let uid?) = setting, uid != state.settings.output {
            guard let output = outputs.first(where: { $0.uid == uid }) else {
                return Refusal(result: VSPK_ERROR_DEVICE_NOT_FOUND, why: "no such output device")
            }
            state.settings.outputName = output.name
        }
        var named = setting.kind.owner
        if case .hrtf(let name) = setting { named = name }
        if let hrtf = named, !hrtf.isEmpty, hrtf != state.settings.hrtf,
           !state.hrtfs.contains(where: { $0.name == hrtf }) {
            return Refusal(result: VSPK_ERROR_ARGUMENT, why: "there is no such HRTF")
        }
        state.apply(setting)
        if state.settings.output == nil {
            state.settings.outputName = nil
            state.router = nil
        } else if state.router == nil {
            state.router = RouterStatus(state: .idle, attached: true, playing: false, rate: 48000,
                                        latencyFrames: 1500)
        }
        if case .buffer(let step) = setting, let frames = state.router?.stepLatencies[step] {
            state.router?.latencyFrames = frames
        }
        state.renderingUsed = state.settings.rendering
        if !holdsState { sendState() }
        return nil
    }

    @MainActor func importHRTF(name: String, from file: URL) async -> Refusal? {
        await wait()
        if let refusal = importRefusal { return refusal }
        imported.append(name)
        // One of the same name is replaced, and its values stay.
        if !state.hrtfs.contains(where: { $0.name == name }) { state.hrtfs.append(HRTF(name: name, shipped: false)) }
        sendState()
        return nil
    }

    @MainActor func deleteHRTF(name: String) async -> Refusal? {
        await wait()
        guard state.hrtfs.contains(where: { $0.name == name && !$0.shipped }) else {
            return Refusal(result: VSPK_ERROR_ARGUMENT, why: "there is no such HRTF")
        }
        if let refusal = deleteRefusal { return refusal }
        deleted.append(name)
        if state.settings.hrtf == name { state.apply(.hrtf("")) }
        state.hrtfs.removeAll { $0.name == name }
        sendState()
        return nil
    }

    @MainActor func resetSpeakerSetup() async -> Refusal? {
        await wait()
        if let refusal = setupRefusal { return refusal }
        state.speakerSetup = .rear71
        sendState()
        return nil
    }

    private func wait() async {
        if delay > 0 { try? await Task.sleep(nanoseconds: UInt64(delay * 1e9)) }
    }
}
