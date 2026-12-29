// SPDX-License-Identifier: BSL-1.0
import Combine
import Foundation
import VspkControl

/// What the main window shows and does, without the window. A change is shown at once and sent to the
/// daemon. If that refuses it, what the daemon has is shown again, together with the reason.
@MainActor
final class SettingsModel: ObservableObject {
    enum Phase: Equatable {
        case connecting
        case connected
        case failed(Connection)
    }

    enum Tab: CaseIterable { case output, speakers, operation }

    /// The boxes in the tabs. Each can have a message of its own.
    enum Section: CaseIterable {
        case setup, output, rendering, speakers, mode, buffer

        var tab: Tab {
            switch self {
            case .setup, .output, .rendering: return .output
            case .speakers: return .speakers
            case .mode, .buffer: return .operation
            }
        }
    }

    struct Delays {
        // A daemon that crashed is back within a second; that is not worth a message.
        var beforeFailure = 2.0
        // The daemon's new state follows its answer. This is only for a state that never comes.
        var beforeForgetting = 2.0
        // While a slider moves.
        var beforeSlider = 0.15
        var beforeSlow = 1.0
        // A new router, as after a change of the buffer, takes less.
        var beforeInterruption = 1.5
    }

    struct OutputRow: Equatable, Identifiable {
        var id: String { uid }
        var uid: String
        var name: String
        var rate: UInt32
        var connected: Bool
    }

    struct HRTFRow: Equatable, Identifiable {
        var id: String  // the value of the setting
        var title: String
        var removable: Bool
    }

    private struct Pending {
        var setting: Setting
        var number: Int
        var accepted = false
    }

    @Published var tab = Tab.output
    @Published private(set) var phase = Phase.connecting
    @Published private(set) var state: ServiceState? { didSet { keepSteady() } }
    /// The state for what tells of the router. It keeps the last router while the daemon replaces it, so that nothing
    /// flickers when a setting needs a new one.
    @Published private(set) var steady: ServiceState?
    @Published private(set) var outputs: [Output]?
    @Published private(set) var messages: [Section: String] = [:]
    @Published private(set) var importing = false
    @Published private(set) var resettingSetup = false
    /// Changes that the daemon has not answered for a while.
    @Published private(set) var slow: Set<Section> = []
    @Published private var pending: [Setting.Kind: Pending] = [:]

    let levels = LevelsModel()
    /// Reads a text out, for people who do not see it appear.
    var announce: (String) -> Void = { _ in }

    private let control: Control
    private let delays: Delays
    private var queue: [Setting.Kind] = []
    private var sending = false
    private var removing: String?  // an HRTF
    private var count = 0
    private var connection: Connection?
    private var failure: Task<Void, Never>?
    private var interruption: Task<Void, Never>?
    private var resting: [Setting.Kind: Task<Void, Never>] = [:]

    init(control: Control, delays: Delays = Delays()) {
        self.control = control
        self.delays = delays
    }

    func start() {
        failAfterDelay(.noService)
        control.open { [weak self] event in self?.receive(event) }
    }

    /// The daemon measures levels only while somebody looks.
    func setVisible(_ visible: Bool) {
        control.wantLevels(visible)
        if !visible { levels.reset() }
    }

    // ---- What is shown

    /// The daemon's settings with the changes that are under way.
    var settings: Settings { shown.settings }

    private var shown: ServiceState {
        var shown = state ?? ServiceState()
        // First which HRTF it is: its own values come with it, and then those that are under way for it.
        if let choice = pending[.hrtf] { shown.apply(choice.setting) }
        for (kind, change) in pending where kind != .hrtf { shown.apply(change.setting) }
        return shown
    }

    var outputRows: [OutputRow] {
        var rows = (outputs ?? []).map {
            OutputRow(uid: $0.uid, name: $0.name, rate: $0.rate, connected: true)
        }
        // What the daemon has, and not a change under way: only that has a name.
        if let saved = state?.settings, let uid = saved.output, !rows.contains(where: { $0.uid == uid }) {
            // Without a list nobody knows whether it is there.
            rows.append(OutputRow(uid: uid, name: saved.outputName.flatMap { $0.isEmpty ? nil : $0 } ?? uid,
                                  rate: 0, connected: outputs == nil))
        }
        return rows
    }

    var hrtfRows: [HRTFRow] {
        let all = state?.hrtfs ?? []
        let shipped = all.first { $0.shipped }
        var rows = [HRTFRow(id: "", title: shipped.map { "\($0.name) (included)" } ?? "Included",
                            removable: false)]
        rows += all.filter { $0 != shipped }.map {
            HRTFRow(id: $0.name, title: $0.name, removable: !$0.shipped)
        }
        if !rows.contains(where: { $0.id == selectedHRTF }) {
            rows.append(HRTFRow(id: selectedHRTF, title: "\(selectedHRTF) (missing)", removable: false))
        }
        return rows
    }

    /// The shipped one can be set by its name too.
    var selectedHRTF: String { shown.chosenHRTF }

    /// Set when something else plays than was chosen, although a router is there to play.
    var otherRenderingUsed: Rendering? {
        guard let state = state, state.router != nil, pending[.rendering] == nil,
              state.renderingUsed != state.settings.rendering else { return nil }
        return state.renderingUsed
    }

    // ---- What the user does

    func choose(output uid: String?) { change(.output(uid)) }
    func choose(mode: Mode) { change(.mode(mode)) }
    func choose(buffer step: BufferStep) { change(.buffer(step)) }
    func choose(rendering: Rendering) { change(.rendering(rendering)) }
    func choose(hrtf name: String) { change(.hrtf(name)) }

    func add(apps ids: [String]) {
        var apps = settings.apps
        for id in ids where !apps.contains(id) { apps.append(id) }
        change(.apps(apps))
    }

    func remove(app id: String) { change(.apps(settings.apps.filter { $0 != id })) }

    /// False if the text is not a hold time. Then the old one stays.
    @discardableResult
    func setHold(_ text: String) -> Bool {
        guard let seconds = NumberText.parse(text, in: 0...86400) else {
            show("Enter a number of seconds from 0 to 86400 (one day).", in: .mode)
            return false
        }
        change(.hold(seconds))
        return true
    }

    // The room and the angles belong to an HRTF. A control names the one it shows, since another may have been
    // chosen by the time its value comes; without a name it is the one that is selected.

    func setRoom(_ amount: Double, of hrtf: String? = nil) {
        slide(.room(min(max(amount, 0), 1), of: hrtf ?? selectedHRTF))
    }

    /// From the pointer: whole degrees are fine enough for the hand.
    func setAngle(_ pair: SpeakerPair, _ degrees: Double, of hrtf: String? = nil) {
        slide(.angles([pair: min(max(degrees.rounded(), pair.range.lowerBound), pair.range.upperBound)],
                      of: hrtf ?? selectedHRTF))
    }

    /// To the next whole degree, larger (1) or smaller (-1). It starts from what is set now, since a key can repeat
    /// faster than the window is drawn.
    func stepAngle(_ pair: SpeakerPair, _ direction: Int, of hrtf: String) {
        guard direction != 0 else { return }
        let now = shown.angles(of: hrtf)[pair]
        setAngle(pair, direction > 0 ? now.rounded(.down) + 1 : now.rounded(.up) - 1, of: hrtf)
    }

    /// False if the text is not an angle for this pair. Then the old one stays.
    @discardableResult
    func setAngle(_ pair: SpeakerPair, text: String, of hrtf: String? = nil) -> Bool {
        guard let degrees = NumberText.parse(text, in: pair.range) else {
            show(Texts.angleRange(pair), in: .speakers)
            return false
        }
        change(.angles([pair: degrees], of: hrtf ?? selectedHRTF))
        return true
    }

    /// One change, so that the daemon computes only once.
    func resetAngles(of hrtf: String? = nil) {
        let normal = Angles()
        change(.angles(Dictionary(uniqueKeysWithValues: SpeakerPair.allCases.map { ($0, normal[$0]) }),
                       of: hrtf ?? selectedHRTF))
    }

    /// Shown at once, sent when the slider rests for a moment: the daemon computes something for each.
    private func slide(_ setting: Setting) {
        guard !shown.has(setting) else { return }
        let number = note(setting)
        resting[setting.kind]?.cancel()
        resting[setting.kind] = Task { [weak self, delays] in
            await pause(delays.beforeSlider)
            guard !Task.isCancelled else { return }
            self?.send(setting.kind, number)
        }
    }

    func importHRTF(from file: URL) async {
        guard !importing else { return }
        messages[.speakers] = nil
        importing = true
        defer { importing = false }
        let name = HRTFName.make(from: file.lastPathComponent, taken: state?.hrtfs.map(\.name) ?? [])
        if let refusal = await control.importHRTF(name: name, from: file) {
            return show("“\(file.lastPathComponent)” was not imported. \(Texts.refusal(refusal))",
                        in: .speakers)
        }
        // Whoever imports one wants to hear it.
        change(.hrtf(name))
    }

    func removeHRTF(_ name: String) async {
        messages[.speakers] = nil
        // What is under way for it waits: with the HRTF it is void, otherwise it still counts. If it is the chosen
        // one, the daemon chooses the shipped one, or changes nothing at all.
        removing = name
        let refusal = await control.deleteHRTF(name: name)
        removing = nil
        let waiting = pending.filter { Self.concerns($0.value.setting, name) }
        if let refusal = refusal {
            show("“\(name)” was not removed. \(Texts.refusal(refusal))", in: .speakers)
            for (kind, change) in waiting where !change.accepted { send(kind, change.number) }
        } else {
            for kind in waiting.keys { pending[kind] = nil }
        }
    }

    /// The setup that apps should not have, if it is one.
    var poorSetup: SpeakerSetup? { state.map(\.speakerSetup).flatMap { $0.losesChannels ? $0 : nil } }

    func resetSpeakerSetup() async {
        guard !resettingSetup else { return }
        messages[.setup] = nil
        resettingSetup = true
        let refusal = await control.resetSpeakerSetup()
        resettingSetup = false
        // It may have become right by itself, or Virtual Speakers is hidden now.
        if let refusal = refusal, poorSetup != nil { show(Texts.refusal(refusal), in: .setup) }
        // The box goes, with the button in it.
        if refusal == nil { announce("The speaker setup is \(Texts.fullSetup) now.") }
    }

    private static func concerns(_ setting: Setting, _ hrtf: String) -> Bool {
        setting.kind.owner == hrtf || setting == .hrtf(hrtf)
    }

    func show(_ message: String, in section: Section) {
        messages[section] = message
        announce(message)
    }

    func dismissMessage(in section: Section) { messages[section] = nil }

    func hasMessage(in tab: Tab) -> Bool { messages.keys.contains { $0.tab == tab } }

    // ---- Changes. One is sent at a time; of several for one setting only the last.

    private func change(_ setting: Setting) {
        guard !shown.has(setting) else { return }
        send(setting.kind, note(setting))
    }

    private func note(_ setting: Setting) -> Int {
        var setting = setting
        // Those of another pair may still be under way.
        if case .angles(let new, let hrtf) = setting,
           case .angles(let others, _)? = pending[setting.kind]?.setting {
            setting = .angles(others.merging(new) { $1 }, of: hrtf)
        }
        messages[setting.kind.section] = nil
        count += 1
        pending[setting.kind] = Pending(setting: setting, number: count)
        return count
    }

    private func send(_ kind: Setting.Kind, _ number: Int) {
        guard pending[kind]?.number == number else { return }
        if !queue.contains(kind) { queue.append(kind) }
        sendNext()
    }

    private func sendNext() {
        guard !sending, !queue.isEmpty else { return }
        guard let next = pending[queue.removeFirst()] else { return sendNext() }
        if let hrtf = removing, Self.concerns(next.setting, hrtf) { return sendNext() }
        sending = true
        let section = next.setting.kind.section
        let slowly = Task { [weak self, delays] in
            await pause(delays.beforeSlow)
            if !Task.isCancelled { self?.slow.insert(section) }
        }
        Task {
            let refusal = await control.set(next.setting)
            slowly.cancel()
            slow.remove(section)
            sending = false
            answered(next, refusal)
            sendNext()
        }
    }

    private func answered(_ sent: Pending, _ refusal: Refusal?) {
        let kind = sent.setting.kind
        // Otherwise the user has chosen something else meanwhile, and that is what counts.
        guard pending[kind]?.number == sent.number else { return }
        if let refusal = refusal {
            pending[kind] = nil
            // Nobody misses the values of an HRTF that is not used any more and has gone.
            if let owner = kind.owner, !owner.isEmpty, owner != selectedHRTF,
               state?.hrtfs.contains(where: { $0.name == owner }) != true { return }
            return show(Texts.refusal(refusal), in: kind.section)
        }
        pending[kind]?.accepted = true
        forgetArrived()
        Task { [weak self, delays] in
            await pause(delays.beforeForgetting)
            guard let self = self, self.pending[kind]?.number == sent.number else { return }
            self.pending[kind] = nil
        }
    }

    /// A state that was on its way before the change must not make the control jump back and forth. So a
    /// change is kept until the daemon's state has it.
    private func forgetArrived() {
        guard let state = state else { return }
        let arrived = pending.filter { $0.value.accepted && state.has($0.value.setting) }
        for kind in arrived.keys { pending[kind] = nil }
    }

    // ---- What the daemon says

    private func receive(_ event: ControlEvent) {
        switch event {
        case .connection(let new):
            connection = new
            if new == .connected {
                failure?.cancel()
                failure = nil
                if state != nil { phase = .connected }
            } else {
                levels.reset()
                if case .failed = phase { phase = .failed(new) } else { failAfterDelay(new) }
            }
        case .state(let new):
            if new != state { state = new }
            if poorSetup == nil, messages[.setup] != nil { messages[.setup] = nil }
            forgetArrived()
            if connection == .connected, phase != .connected { phase = .connected }
        case .outputs(let new):
            if new != outputs { outputs = new }
        case .levels(let new):
            levels.receive(new)
        }
    }

    private func keepSteady() {
        guard let new = state, let old = steady?.router, let known = steady,
              known.settings.output == new.settings.output, new.error == nil,
              Self.interrupts(new.router, old, already: interruption != nil) else {
            interruption?.cancel()
            interruption = nil
            if steady != state { steady = state }
            return
        }
        var kept = new
        kept.router = old
        if steady != kept { steady = kept }
        guard interruption == nil else { return }
        interruption = Task { [weak self, delays] in
            await pause(delays.beforeInterruption)
            guard !Task.isCancelled, let self = self else { return }
            self.interruption = nil
            self.steady = self.state
        }
    }

    /// Whether `new` is on its way to what `old` was. A new router plays only some time after it is there.
    private static func interrupts(_ new: RouterStatus?, _ old: RouterStatus, already: Bool) -> Bool {
        guard old.attached, old.state == .running || old.state == .idle else { return false }
        guard let new = new else { return true }
        switch new.state {
        case .stopped, .starting: return true
        case .missing, .busy: return false
        case .running, .idle: return !new.attached || (already && old.playing && !new.playing)
        }
    }

    private func failAfterDelay(_ why: Connection) {
        failure?.cancel()
        failure = Task { [weak self, delays] in
            await pause(delays.beforeFailure)
            guard !Task.isCancelled, let self = self else { return }
            self.phase = .failed(why)
            self.state = nil
            self.outputs = nil
        }
    }
}

private func pause(_ seconds: Double) async {
    try? await Task.sleep(nanoseconds: UInt64(seconds * 1e9))
}

extension Setting.Kind {
    var section: SettingsModel.Section {
        switch self {
        case .output: return .output
        case .mode, .apps, .hold: return .mode
        case .buffer: return .buffer
        case .rendering: return .rendering
        case .hrtf, .room, .angles: return .speakers
        }
    }
}

/// Numbers as people type and read them.
enum NumberText {
    static func parse(_ text: String, in range: ClosedRange<Double>, locale: Locale = .current) -> Double? {
        let formatter = NumberFormatter()
        formatter.locale = locale
        formatter.numberStyle = .decimal
        let trimmed = text.trimmingCharacters(in: .whitespaces)
        guard let number = formatter.number(from: trimmed)?.doubleValue ?? Double(trimmed),
              range.contains(number) else { return nil }
        return number
    }

    static func text(_ number: Double, locale: Locale = .current) -> String {
        let formatter = NumberFormatter()
        formatter.locale = locale
        formatter.numberStyle = .decimal
        formatter.usesGroupingSeparator = false
        formatter.maximumFractionDigits = 3
        return formatter.string(from: NSNumber(value: number)) ?? "\(number)"
    }
}

/// Names for imported HRTFs, as the daemon accepts them: at most 128 bytes, no path, and not one that differs
/// from another only in case. One of the same name would replace that one.
enum HRTFName {
    static let maxBytes = 128

    static func make(from fileName: String, taken: [String]) -> String {
        var base = (fileName as NSString).deletingPathExtension
        base = String(base.map { c in
            c == "/" || c == ":" || c.unicodeScalars.contains { $0.value < 0x20 || $0.value == 0x7F }
                ? "-" : c
        })
        while base.hasPrefix(".") { base.removeFirst() }
        if base.isEmpty { base = "HRTF" }
        var name = cut(base, to: maxBytes)
        var number = 2
        while taken.contains(where: { $0.caseInsensitiveCompare(name) == .orderedSame }) {
            let suffix = " \(number)"
            name = cut(base, to: maxBytes - suffix.utf8.count) + suffix
            number += 1
        }
        return name
    }

    private static func cut(_ text: String, to bytes: Int) -> String {
        var short = text
        while short.utf8.count > bytes { short.removeLast() }
        return short
    }
}
