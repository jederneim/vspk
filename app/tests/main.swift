// SPDX-License-Identifier: BSL-1.0
//
// Tests the app without its windows, against a stand-in for the daemon.
//
//   app_test SOURCE_DIR
import AppKit
import Combine
import SwiftUI
import VspkControl

nonisolated(unsafe) var failures = 0

func check(_ condition: Bool, _ what: String = "", line: Int = #line) {
    if !condition {
        print("FAIL line \(line) \(what)")
        failures += 1
    }
}
func equal<T: Equatable>(_ a: T, _ b: T, line: Int = #line) {
    check(a == b, "\(a) is not \(b)", line: line)
}

let ear = HRTF(name: "Mine", shipped: false)

@MainActor
struct Fixture {
    let control = FakeControl()
    let model: SettingsModel

    init(output: String? = "A", start: Bool = true) {
        control.outputs = [Output(uid: "A", name: "First", rate: 48000),
                           Output(uid: "B", name: "Second", rate: 44100)]
        control.state.settings.output = output
        control.state.settings.outputName = output.map { _ in "First" }
        control.state.hrtfs = [HRTF(name: "KU100", shipped: true), ear]
        model = SettingsModel(control: control, delays: SettingsModel.Delays(
            beforeFailure: 0.1, beforeForgetting: 0.2, beforeSlider: 0.05, beforeSlow: 0.05, beforeInterruption: 0.2))
        if start { model.start() }
    }
    static func connected(output: String? = "A") async -> Fixture {
        let f = Fixture(output: output)
        await until { f.model.phase == .connected && f.model.outputs != nil }
        return f
    }
}

func wait(_ seconds: Double) async { try? await Task.sleep(nanoseconds: UInt64(seconds * 1e9)) }

@MainActor
func until(line: Int = #line, _ condition: () -> Bool) async {
    for _ in 0..<200 {
        if condition() { return }
        await wait(0.01)
    }
    check(false, "did not happen", line: line)
}

@MainActor
func connecting() async {
    let f = Fixture(start: false)
    f.control.connection = .noService
    f.model.start()
    equal(f.model.phase, .connecting)
    await until { f.model.phase == .failed(.noService) }
    f.control.connection = .otherVersion
    f.control.connect()
    await until { f.model.phase == .failed(.otherVersion) }
    f.control.connection = .connected
    f.control.connect()
    await until { f.model.phase == .connected }
    equal(f.model.settings.output, "A")

    // A daemon that is back at once is not worth a message; what is shown stays.
    f.control.send(.connection(.noService))
    await wait(0.03)
    equal(f.model.phase, .connected)
    f.control.connect()
    await wait(0.2)
    equal(f.model.phase, .connected)
    // One that stays away is.
    f.control.connection = .noService
    f.control.connect()
    await until { f.model.phase == .failed(.noService) }
    check(f.model.state == nil && f.model.outputs == nil)
}

@MainActor
func changes() async {
    let f = await Fixture.connected()
    f.control.delay = 0.05
    f.model.choose(output: "B")
    equal(f.model.settings.output, "B")  // at once
    await until { f.control.state.settings.output == "B" }
    await until { f.model.state?.settings.outputName == "Second" }
    f.model.choose(output: "B")          // is so already
    f.model.choose(mode: .always)
    f.model.choose(rendering: .downmix)
    check(f.model.setHold(" 2.5 "))
    f.model.add(apps: ["x", "y", "x"])
    f.model.remove(app: "x")
    await until { f.control.state.settings.apps == ["y"] }
    equal(f.control.changes, [.output("B"), .mode(.always), .rendering(.downmix), .hold(2.5), .apps(["y"])])
    equal(f.model.settings, f.control.state.settings)
    f.model.choose(output: nil)
    await until { f.model.state?.router == nil && f.model.settings.output == nil }
    equal(f.model.messages, [:])

    // What others change, for instance with vspk set.
    f.control.state.settings.mode = .apps
    f.control.sendState()
    equal(f.model.settings.mode, .apps)
}

@MainActor
func refusals() async {
    let f = await Fixture.connected()
    var spoken: [String] = []
    f.model.announce = { spoken.append($0) }
    f.control.delay = 0.03
    f.control.refusal = Refusal(result: VSPK_ERROR_OUTPUT, why: "the output device cannot be started")
    f.model.choose(output: "B")
    equal(f.model.settings.output, "B")
    await until { f.model.messages[.output] != nil }
    equal(f.model.settings.output, "A")
    check(f.model.messages[.output]!.hasPrefix("The output could not be started."))
    equal(spoken, [f.model.messages[.output]!])
    equal(f.model.messages[.mode], nil)

    // One that has gone meanwhile
    f.control.refusal = nil
    f.model.choose(output: "gone")
    equal(f.model.messages[.output], nil)
    await until { f.model.messages[.output] == "The output is not connected any more." }
    equal(f.model.settings.output, "A")

    // A refusal of what the user has replaced meanwhile says nothing.
    f.control.refusal = Refusal(result: VSPK_ERROR_SAVE)
    f.model.choose(mode: .always)
    await wait(0.01)
    f.control.refusal = nil
    f.model.choose(mode: .apps)
    await until { f.control.state.settings.mode == .apps }
    equal(f.model.settings.mode, .apps)
    equal(f.model.messages[.mode], nil)

    // Not a hold time: nothing is sent.
    let before = f.control.changes.count
    for text in ["", "abc", "-1", "86401", "nan", "1 2"] { check(!f.model.setHold(text), text) }
    check(f.model.messages[.mode] != nil)
    equal(f.control.changes.count, before)
    f.model.dismissMessage(in: .mode)
    equal(f.model.messages[.mode], nil)

    f.control.connection = .noService
    f.model.choose(rendering: .downmix)
    await until { f.model.messages[.rendering] == "The background service did not answer. Try again." }
    equal(f.model.settings.rendering, .binaural)
    check(f.model.hasMessage(in: .output) && !f.model.hasMessage(in: .speakers))
}

@MainActor
func buffer() async {
    let f = await Fixture.connected()
    equal(f.model.settings.buffer, .step(.standard))
    f.control.refusal = Refusal(result: VSPK_ERROR_SAVE)
    f.model.choose(buffer: .stable)
    equal(f.model.settings.buffer, .step(.stable))  // at once
    await until { f.model.messages[.buffer] != nil }
    equal(f.model.settings.buffer, .step(.standard))
    check(f.model.hasMessage(in: .operation) && f.model.messages[.mode] == nil)
    // A number of frames, as from the command line: none of the steps, until one is chosen, also the default one.
    f.control.refusal = nil
    f.control.state.settings.buffer = .frames(128)
    f.control.sendState()
    equal(f.model.settings.buffer, .frames(128))
    f.model.choose(buffer: .standard)
    equal(f.model.messages[.buffer], nil)
    await until { f.control.state.settings.buffer == .step(.standard) }
    let count = f.control.changes.count
    f.model.choose(buffer: .standard)  // is so already
    await wait(0.05)
    equal(f.control.changes.count, count)
}

/// A change of the buffer needs a new router. What tells of it must not flicker meanwhile.
@MainActor
func interruptions() async {
    let f = await Fixture.connected()
    func tell(_ router: RouterStatus?, error: String? = nil) {
        f.control.state.router = router
        f.control.state.error = error
        f.control.sendState()
    }
    let old = RouterStatus(state: .running, attached: true, playing: true, rate: 48000, latencyFrames: 1404)
    var new = old
    new.latencyFrames = 892
    tell(old)
    equal(f.model.steady?.router, old)

    tell(nil)
    equal(f.model.state?.router, nil)
    equal(f.model.steady?.router, old)
    for (state, playing) in [(RouterState.stopped, false), (.starting, false), (.idle, false), (.running, false)] {
        var step = new
        (step.state, step.playing) = (state, playing)
        tell(step)
        equal(f.model.steady?.router, old)
    }
    tell(new)
    equal(f.model.steady?.router, new)
    await wait(0.25)
    equal(f.model.steady?.router, new)

    // Without a new router a sound that ends is shown at once.
    new.playing = false
    tell(new)
    equal(f.model.steady?.router, new)

    // Not for ever, and not if something is wrong.
    tell(nil)
    equal(f.model.steady?.router, new)
    await until { f.model.steady?.router == nil }
    tell(new)
    tell(nil, error: "no output device")
    equal(f.model.steady, f.model.state)
    tell(new)
    var missing = new
    missing.state = .missing
    tell(missing)
    equal(f.model.steady?.router, missing)
    // Another output is another thing.
    tell(new)
    f.control.state.settings.output = "B"
    tell(nil)
    equal(f.model.steady?.router, nil)
}

/// The hint about the setup in Audio MIDI Setup.
@MainActor
func speakerSetup() async {
    let f = await Fixture.connected()
    var spoken: [String] = []
    f.model.announce = { spoken.append($0) }
    func tell(_ setup: SpeakerSetup) {
        f.control.state.speakerSetup = setup
        f.control.sendState()
    }
    // Not while it is not known, and not for 5.1.
    for setup in [SpeakerSetup.unknown, .rear71, .surround51] {
        tell(setup)
        equal(f.model.poorSetup, nil)
    }
    for setup in SpeakerSetup.allCases.dropFirst(3) {
        tell(setup)
        equal(f.model.poorSetup, setup)
    }

    f.control.delay = 0.03
    f.control.setupRefusal = Refusal(result: VSPK_ERROR_DEVICE_REFUSED, why: "macOS refuses the speaker setup")
    await f.model.resetSpeakerSetup()
    check(f.model.messages[.setup]?.hasPrefix("macOS did not accept") == true)
    check(f.model.hasMessage(in: .output) && !f.model.resettingSetup)
    equal(spoken.count, 1)
    // Set right in Audio MIDI Setup: the message goes with the hint, and its sign on the tab too.
    tell(.rear71)
    equal(f.model.messages, [:])

    // It becomes right, or the device is hidden, while the answer is on its way.
    tell(.stereo)
    let reset = Task { await f.model.resetSpeakerSetup() }
    await until { f.model.resettingSetup }
    tell(.unknown)
    await reset.value
    equal(f.model.messages, [:])

    f.control.setupRefusal = nil
    tell(.stereo)
    await f.model.resetSpeakerSetup()
    equal(f.model.poorSetup, nil)
    equal(spoken.last, "The speaker setup is “7.1 Rear Surround” now.")

    equal(SpeakerSetup.surround71.name, "7.1 Surround")
    equal(SpeakerSetup.allCases.filter { $0.name == nil }, [.unknown, .other])
    check(Texts.setup(.stereo).hasPrefix("In Audio MIDI Setup, Virtual Speakers is set to “Stereo”. "))
    check(!Texts.setup(.other).contains("other"))
}

/// A state from before a change may come after the answer. The control must not jump back for it.
@MainActor
func lateStates() async {
    let f = await Fixture.connected()
    f.control.holdsState = true
    f.model.choose(mode: .always)
    await until { f.control.state.settings.mode == .always }
    var old = f.control.state
    old.settings.mode = .onDemand
    old.error = "something"
    f.control.send(.state(old))
    equal(f.model.settings.mode, .always)
    f.control.sendState()
    equal(f.model.settings.mode, .always)
    // From here on others can change it again.
    old.error = nil
    f.control.send(.state(old))
    equal(f.model.settings.mode, .onDemand)

    // And if the state never comes, the daemon is right in the end.
    f.model.choose(mode: .apps)
    await wait(0.1)
    equal(f.model.settings.mode, .apps)
    await until { f.model.settings.mode == .onDemand }
}

@MainActor
func slider() async {
    let f = await Fixture.connected()
    f.control.delay = 0.08
    for i in 1...20 {
        f.model.setRoom(Double(i) / 20)
        equal(f.model.settings.room, Double(i) / 20)
        await wait(0.005)
    }
    await until { f.control.state.settings.room == 1 }
    check(f.control.changes.count <= 4, "\(f.control.changes.count) changes for one movement")
    f.model.setRoom(7)
    await wait(0.1)
    equal(f.control.state.settings.room, 1)

    // Slow answers are shown.
    f.control.delay = 0.2
    f.model.setRoom(0.25)
    await until { f.model.slow == [.speakers] }
    await until { f.model.slow == [] }
    equal(f.control.state.settings.room, 0.25)
}

@MainActor
func angles() async {
    let f = await Fixture.connected()
    equal(f.model.settings.angles, Angles(front: 30, side: 100, rear: 145))
    f.control.delay = 0.08
    for i in 1...20 {
        f.model.setAngle(.front, 30 - Double(i) * 0.4)
        equal(f.model.settings.angles.front, (30 - Double(i) * 0.4).rounded())
        await wait(0.005)
    }
    await until { f.control.state.settings.angles.front == 22 }
    check(f.control.changes.count <= 4, "\(f.control.changes.count) changes for one movement")
    equal(f.control.state.settings.angles, Angles(front: 22, side: 100, rear: 145))

    // Two pairs shortly after each other: neither is lost, and the third is not touched.
    f.model.setAngle(.side, 90)
    f.model.setAngle(.rear, 999)
    equal(f.model.settings.angles, Angles(front: 22, side: 90, rear: 175))
    await until { f.control.state.settings.angles == Angles(front: 22, side: 90, rear: 175) }
    if case .angles(let sent, _)? = f.control.changes.last { equal(sent[.front], nil) }
    await wait(0.05)

    // Typed, exactly
    check(f.model.setAngle(.front, text: "25"))
    await until { f.control.state.settings.angles.front == 25 }
    await until { f.model.state?.settings.angles.front == 25 }
    let before = f.control.changes.count
    for text in ["", "4", "61", "x", "-30", "nan"] { check(!f.model.setAngle(.front, text: text), text) }
    equal(f.model.messages[.speakers], "Enter an angle from 5 to 60 degrees for the front speakers.")
    equal(f.control.changes.count, before)
    equal(f.model.settings.angles.front, 25)

    // Refused: back to what the daemon has.
    f.control.refusal = Refusal(result: VSPK_ERROR_SAVE)
    f.model.setAngle(.side, 70)
    equal(f.model.messages[.speakers], nil)
    equal(f.model.settings.angles.side, 70)
    await until { f.model.messages[.speakers] != nil }
    equal(f.model.settings.angles, Angles(front: 25, side: 90, rear: 175))
    f.control.refusal = nil

    // By a key or the stepper: to the next whole degree, also faster than the daemon answers.
    f.model.setAngle(.front, text: "22.5")
    f.model.stepAngle(.front, 1, of: "")
    equal(f.model.settings.angles.front, 23)
    for _ in 0..<3 { f.model.stepAngle(.front, -1, of: "") }
    equal(f.model.settings.angles.front, 20)
    f.model.setAngle(.front, text: "22.5")
    f.model.stepAngle(.front, -1, of: "")
    equal(f.model.settings.angles.front, 22)
    for _ in 0..<70 { f.model.stepAngle(.front, 1, of: "") }
    equal(f.model.settings.angles.front, 60)
    await until { f.control.state.settings.angles.front == 60 }

    // The reset is one change of the three and of nothing else, also while a slider still moves.
    f.model.setRoom(0.25)
    await until { f.control.state.settings.room == 0.25 }
    f.model.setAngle(.front, 10)
    f.model.resetAngles()
    equal(f.model.settings.angles, Angles())
    await until { f.control.state.settings.angles == Angles() }
    equal(f.control.changes.last, .angles([.front: 30, .side: 100, .rear: 145], of: ""))
    await wait(0.2)
    equal(f.control.state.settings.angles, Angles())
    equal(f.control.state.settings.room, 0.25)
    let count = f.control.changes.count
    f.model.resetAngles()
    equal(f.control.changes.count, count)

    // From elsewhere
    f.control.state.settings.angles.rear = 150
    f.control.sendState()
    equal(f.model.settings.angles.rear, 150)
}

@MainActor
func outputs() async {
    let f = await Fixture.connected()
    equal(f.model.outputRows.map(\.name), ["First", "Second"])
    f.control.send(.outputs([Output(uid: "B", name: "Second", rate: 44100)]))
    equal(f.model.outputRows.map(\.uid), ["B", "A"])
    equal(f.model.outputRows.map(\.connected), [true, false])
    equal(f.model.outputRows[1].name, "First")  // the name from when it was chosen
    f.control.state.settings.outputName = nil
    f.control.sendState()
    equal(f.model.outputRows[1].name, "A")
    // It leaves the list when another one is chosen.
    f.model.choose(output: "B")
    await until { f.model.outputRows.map(\.uid) == ["B"] }
}

@MainActor
func hrtfs() async {
    let f = await Fixture.connected()
    equal(f.model.hrtfRows.map(\.title), ["KU100 (included)", "Mine"])
    equal(f.model.hrtfRows.map(\.removable), [false, true])
    f.control.state.settings.hrtf = "KU100"
    f.control.sendState()
    equal(f.model.selectedHRTF, "")

    await f.model.importHRTF(from: URL(fileURLWithPath: "/x/Mine.sofa"))
    equal(f.control.imported, ["Mine 2"])
    await until { f.control.state.settings.hrtf == "Mine 2" }
    equal(f.model.selectedHRTF, "Mine 2")
    await f.model.removeHRTF("Mine 2")
    equal(f.control.deleted, ["Mine 2"])
    equal(f.control.state.settings.hrtf, "")
    await f.model.removeHRTF("Mine")
    equal(f.model.hrtfRows.count, 1)
    await f.model.removeHRTF("Mine")
    equal(f.model.messages[.speakers], "“Mine” was not removed. This HRTF is not there any more.")

    // The answer of a daemon that has no import yet, and no list
    f.control.state.hrtfs = []
    f.control.sendState()
    equal(f.model.hrtfRows.map(\.title), ["Included"])
    f.control.importRefusal = Refusal(result: VSPK_ERROR_ARGUMENT, why: "there are too many HRTFs")
    await f.model.importHRTF(from: URL(fileURLWithPath: "/x/a.sofa"))
    equal(f.model.messages[.speakers], "“a.sofa” was not imported. There are too many HRTFs. Remove one first.")
    check(!f.model.importing)
    // One that is chosen but gone
    f.control.state.settings.hrtf = "lost"
    f.control.sendState()
    equal(f.model.hrtfRows.last?.title, "lost (missing)")

    // Something else plays than was chosen.
    f.control.state.renderingUsed = .downmix
    f.control.state.router = RouterStatus(state: .idle, attached: true, playing: false, rate: 48000,
                                          latencyFrames: 1)
    f.control.sendState()
    equal(f.model.otherRenderingUsed, .downmix)
    f.control.state.router = nil
    f.control.sendState()
    equal(f.model.otherRenderingUsed, nil)

    equal(HRTFName.make(from: "a/b:c.sofa", taken: []), "a-b-c")
    equal(HRTFName.make(from: "...", taken: []), "HRTF")
    equal(HRTFName.make(from: ".x\u{7}y.sofa", taken: []), "x-y")
    equal(HRTFName.make(from: "a.sofa", taken: ["a", "a 2"]), "a 3")
    equal(HRTFName.make(from: "ku100.sofa", taken: ["KU100"]), "ku100 2")
    let long = String(repeating: "耳", count: 60) + ".sofa"
    let name = HRTFName.make(from: long, taken: [])
    equal(name.utf8.count, 126)
    check(HRTFName.make(from: long, taken: [name]).utf8.count <= 128)
}

/// From the pointer to an angle and back, and where the arrow keys lead.
func speakerCircle() {
    let circle = SpeakerCircle(size: 300)
    func near(_ a: Double, _ b: Double, _ line: Int = #line) { check(abs(a - b) < 1e-9, "\(a) is not \(b)", line: line) }
    // Ahead is up, 90 is left.
    near(circle.azimuth(CGPoint(x: 150, y: 0)), 0)
    near(circle.azimuth(CGPoint(x: 0, y: 150)), 90)
    near(circle.azimuth(CGPoint(x: 300, y: 150)), -90)
    near(abs(circle.azimuth(CGPoint(x: 150, y: 300))), 180)
    near(circle.point(90).x, 30)
    for azimuth in stride(from: -175.0, through: 175, by: 5) {
        near(circle.azimuth(circle.point(azimuth)), azimuth)
        near(circle.azimuth(circle.point(azimuth, distance: 0.3)), azimuth)
    }

    for pair in SpeakerPair.allCases {
        for side in SpeakerSide.allCases {
            let low = pair.range.lowerBound, high = pair.range.upperBound, middle = ((low + high) / 2).rounded()
            func at(_ degrees: Double, _ distance: CGFloat = 1) -> CGPoint {
                circle.point(degrees * side.sign, distance: distance)
            }
            // Taken hold of 6° beside its place: it does not jump, and keeps the distance.
            let drag = SpeakerDrag(pair, side, at: middle, start: at(middle + 6, 1.1), in: circle)
            equal(drag.degrees(at(middle + 6), in: circle), middle)
            equal(drag.degrees(at(middle + 16), in: circle), middle + 10)
            // A whole turn from the middle, each way to the opposite side: never beyond the ends, never at the other one.
            let held = SpeakerDrag(pair, side, at: middle, start: at(middle), in: circle)
            for turn in stride(from: 0.0, through: 179, by: 1) {
                equal(held.degrees(at(middle + turn), in: circle), min(middle + turn, high))
                equal(held.degrees(at(middle - turn, 0.4), in: circle), max(middle - turn, low))
            }
        }
    }
    // Past 0° and 180°, on the side of the partner
    let front = SpeakerDrag(.front, .left, at: 10, start: circle.point(10), in: circle)
    equal(front.degrees(circle.point(-20), in: circle), 5)
    let rear = SpeakerDrag(.rear, .right, at: 170, start: circle.point(-170), in: circle)
    equal(rear.degrees(circle.point(160), in: circle), 175)
    // One with decimals gets whole degrees when it moves.
    let typed = SpeakerDrag(.side, .left, at: 90.4, start: circle.point(90), in: circle)
    equal(typed.degrees(circle.point(93), in: circle), 93)

    // The arrow keys: 1° must bring the speaker nearer to where the arrow points, at every angle.
    let ways: [ArrowKey: (Double, Double)] = [.up: (0, -1), .down: (0, 1), .left: (-1, 0), .right: (1, 0)]
    for (key, way) in ways {
        for pair in SpeakerPair.allCases {
            for side in SpeakerSide.allCases {
                let direction = key.direction(pair, side)
                if pair == .side, key == .left || key == .right {
                    equal(direction, 0)
                    continue
                }
                equal(abs(direction), 1)
                for degrees in stride(from: pair.range.lowerBound, to: pair.range.upperBound, by: 1) {
                    let a = circle.point((direction > 0 ? degrees : degrees + 1) * side.sign)
                    let b = circle.point((direction > 0 ? degrees + 1 : degrees) * side.sign)
                    let moved = (b.x - a.x) * way.0 + (b.y - a.y) * way.1
                    check(moved > 0, "\(key) for \(pair) \(side) at \(degrees)")
                }
            }
        }
    }
}

/// Each HRTF has its own angles and room.
@MainActor
func hrtfValues() async {
    let wide = Angles(front: 50, side: 110, rear: 160), narrow = Angles(front: 10, side: 70, rear: 130)
    func fixture() async -> Fixture {
        let f = await Fixture.connected()
        f.control.state.settings.angles = wide
        f.control.state.settings.room = 0.9
        f.control.state.hrtfs = [HRTF(name: "KU100", shipped: true, room: 0.9, angles: wide),
                                 HRTF(name: "Mine", shipped: false, room: 0.1, angles: narrow)]
        f.control.sendState()
        return f
    }
    func saved(_ f: Fixture, _ index: Int) -> Angles { f.control.state.hrtfs[index].angles }
    /// All that is shown from now on, without repetitions.
    func watch(_ f: Fixture, _ seen: @escaping (Settings) -> Void) -> AnyCancellable {
        f.model.objectWillChange.sink { DispatchQueue.main.async { MainActor.assumeIsolated { seen(f.model.settings) } } }
    }

    // The new values are there at once and stay, however late the answer and the state are.
    var f = await fixture()
    f.control.delay = 0.1
    f.control.holdsState = true
    var shown: [Angles] = []
    let watching = watch(f) { if shown.last != $0.angles { shown.append($0.angles) } }
    f.model.choose(hrtf: "Mine")
    equal(f.model.settings.angles, narrow)
    equal(f.model.settings.room, 0.1)
    f.control.sendState()  // from before
    await wait(0.12)
    f.control.sendState()
    await wait(0.3)
    equal(f.model.settings.angles, narrow)
    equal(shown, [narrow])
    f.model.choose(hrtf: "")
    equal(f.model.settings.angles, wide)
    equal(f.model.settings.room, 0.9)
    await until { f.control.state.settings.hrtf == "" }
    f.control.sendState()
    await wait(0.3)
    equal(shown, [narrow, wide])
    watching.cancel()

    // Moved just before another one is chosen: for the old one, at every speed of the daemon, also if the
    // same is moved for the new one before the first has been sent.
    for delay in [0, 0.03, 0.2] {
        f = await fixture()
        f.control.delay = delay
        f.model.setAngle(.front, 40)
        f.model.setRoom(0.8)
        f.model.choose(hrtf: "Mine")
        equal(f.model.settings.angles, narrow)
        f.model.setAngle(.front, 20)
        f.model.setAngle(.rear, 140)
        equal(f.model.settings.angles, Angles(front: 20, side: 70, rear: 140))
        equal(f.model.settings.room, 0.1)
        await until { saved(f, 0).front == 40 && saved(f, 1).rear == 140 && f.control.state.hrtfs[0].room == 0.8 }
        await wait(0.3)
        equal(saved(f, 0), Angles(front: 40, side: 110, rear: 160))
        equal(saved(f, 1), Angles(front: 20, side: 70, rear: 140))
        equal(f.control.state.hrtfs[1].room, 0.1)
        equal(f.model.settings, f.control.state.settings)
        // There and back while they are under way: still shown for the one they are for.
        f.model.setAngle(.side, 80)
        f.model.choose(hrtf: "")
        equal(f.model.settings.angles.side, 110)
        f.model.choose(hrtf: "Mine")
        equal(f.model.settings.angles.side, 80)
        await until { saved(f, 1).side == 80 && f.control.state.settings.hrtf == "Mine" }
        await wait(0.3)
        equal(saved(f, 0).side, 110)
        equal(f.model.settings, f.control.state.settings)
        equal(f.model.messages, [:])
    }
    // Chosen by somebody else.
    f = await fixture()
    f.model.setAngle(.front, 40)
    f.control.state.apply(.hrtf("Mine"))
    f.control.sendState()
    equal(f.model.settings.angles, narrow)
    await until { saved(f, 0).front == 40 }
    equal(saved(f, 1), narrow)

    // Refused: back to the old one with its values, and what is under way for it.
    f.control.delay = 0.02
    f.control.refusal = Refusal(result: VSPK_ERROR_ARGUMENT, why: "the HRTF KU100 cannot be used: wrong size")
    f.model.choose(hrtf: "")
    await wait(0.005)
    f.control.refusal = nil
    f.model.setRoom(0.2, of: "Mine")
    equal(f.model.settings.room, 0.9)
    await until { f.model.messages[.speakers] != nil }
    equal(f.model.settings.room, 0.2)
    equal(f.model.settings.angles, narrow)
    await until { f.control.state.hrtfs[1].room == 0.2 }

    // If it cannot be removed, everything stays: the choice, its values, and what is under way for it.
    f = await fixture()
    f.control.delay = 0.1
    f.control.deleteRefusal = Refusal(result: VSPK_ERROR_SAVE)
    f.model.choose(hrtf: "Mine")
    await until { f.model.state?.settings.hrtf == "Mine" }
    f.model.setAngle(.front, 15)
    await f.model.removeHRTF("Mine")
    check(f.model.messages[.speakers]?.hasPrefix("“Mine” was not removed.") == true)
    equal(f.model.settings.angles.front, 15)
    await until { saved(f, 1).front == 15 }
    equal(f.control.state.settings.hrtf, "Mine")

    // The last movement for one that has gone by itself needs no message.
    f = await fixture()
    f.control.state.settings.hrtf = "lost"
    f.control.sendState()
    f.model.setAngle(.front, 15)
    f.model.choose(hrtf: "Mine")
    await until { f.control.changes.contains { $0.kind == .angles(of: "lost") } }
    await wait(0.05)
    equal(f.model.messages, [:])
    equal(f.model.settings.angles, narrow)

    // One that is removed takes with it what is under way for it, without a message.
    f = await fixture()
    f.model.choose(hrtf: "Mine")
    f.model.setAngle(.front, 15)
    await f.model.removeHRTF("Mine")
    await wait(0.15)
    equal(f.control.deleted, ["Mine"])
    equal(f.model.settings.angles, wide)
    equal(f.model.messages, [:])
    check(!f.control.changes.contains { $0.kind == .angles(of: "Mine") })
    // One that comes back has the defaults.
    await f.model.importHRTF(from: URL(fileURLWithPath: "/x/Mine.sofa"))
    equal(f.model.settings.angles, Angles())
    equal(f.model.settings.room, 0.5)
}

@MainActor
func meters() async {
    let levels = LevelsModel()
    equal(LevelsModel.decibels(1), 0)
    equal(LevelsModel.decibels(0), -60)
    equal(LevelsModel.decibels(.nan), -60)
    check(abs(LevelsModel.decibels(2) - 6.02) < 0.01)
    levels.receive([1, 0.1], at: 100)
    equal(levels.shown.map { $0.rounded() }, [0, -20, -60, -60, -60, -60, -60, -60])
    levels.receive([0, 0, 0, 0, 0, 0, 0, 0], at: 100)
    levels.step(at: 100.25)
    equal(levels.shown[0].rounded(), -10)  // falls slowly
    levels.receive([1], at: 100.3)
    levels.step(at: 100.3)
    equal(levels.shown[0], 0)              // rises at once
    levels.step(at: 100.7)
    equal(levels.shown[0], 0)              // a steady sound stays
    levels.step(at: 101)                   // no news any more
    check(levels.shown[0] < 0)
    levels.step(at: 110)
    check(levels.isAtRest)
    levels.receive([1], at: 200)
    levels.reset()
    check(levels.isAtRest)

    let f = await Fixture.connected()
    f.model.setVisible(true)
    check(f.control.levelsWanted)
    f.control.send(.levels([1]))
    equal(f.model.levels.shown[0], 0)
    f.model.setVisible(false)
    check(!f.control.levelsWanted && f.model.levels.isAtRest)
}

/// The real window, never shown: every choice is there, has a label, and the arrow keys go through a group.
@MainActor
func keyboard() async {
    _ = NSApplication.shared
    let f = await Fixture.connected()
    let window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 500, height: 1600), styleMask: [.titled],
                          backing: .buffered, defer: true)
    let view = NSHostingView(rootView: MainView(model: f.model))
    window.contentView = view
    func radios(_ view: NSView) -> [NSButton] {
        if let button = view as? NSButton, button.cell?.accessibilityRole() == .radioButton { return [button] }
        return view.subviews.flatMap(radios)
    }
    func named(_ name: String) -> NSButton? {
        radios(view).first { $0.accessibilityLabel()?.hasPrefix(name) == true }
    }
    func press(_ key: NSEvent.SpecialKey, on button: NSButton?) {
        let text = String(Character(key.unicodeScalar))
        let event = NSEvent.keyEvent(with: .keyDown, location: .zero, modifierFlags: [.function, .numericPad],
                                     timestamp: 0, windowNumber: 0, context: nil, characters: text,
                                     charactersIgnoringModifiers: text, isARepeat: false,
                                     keyCode: key == .downArrow ? 125 : 126)
        button?.keyDown(with: event!)
    }
    await until { view.layoutSubtreeIfNeeded(); return radios(view).count == 5 }
    equal(named("First")?.state, .on)
    press(.downArrow, on: named("First"))
    await until { f.control.state.settings.output == "B" && named("Second")?.state == .on }
    equal(named("First")?.state, .off)
    press(.upArrow, on: named("Second"))
    await until { f.control.state.settings.output == "A" }
    press(.upArrow, on: named("First"))   // nothing before it
    f.model.tab = .operation
    await until { view.layoutSubtreeIfNeeded(); return named("On demand") != nil }
    equal(radios(view).count, 6)
    // The buffer is a question of its own.
    press(.downArrow, on: named("Standard"))
    await until { f.control.state.settings.buffer == .step(.stable) && named("Stable")?.state == .on }
    press(.downArrow, on: named("For certain apps"))
    await wait(0.05)
    equal(f.control.state.settings.mode, .onDemand)

    // What was typed counts, also if the tab is left without return.
    func field(_ view: NSView) -> NSTextField? {
        if let field = view as? NSTextField, field.isEditable { return field }
        return view.subviews.lazy.compactMap(field).first
    }
    window.makeFirstResponder(field(view))
    (field(view)?.currentEditor() as? NSTextView)?.insertText("25", replacementRange: NSRange(location: 0, length: 2))
    await wait(0.05)
    f.model.tab = .speakers
    await until { view.layoutSubtreeIfNeeded(); return radios(view).isEmpty }
    await until { f.control.state.settings.hold == 25 }

    f.model.tab = .operation
    await until { view.layoutSubtreeIfNeeded(); return named("On demand") != nil }
    press(.downArrow, on: named("On demand"))
    await until { f.control.state.settings.mode == .always }
    equal(f.control.state.settings.output, "A")
    f.model.tab = .output
    await until { view.layoutSubtreeIfNeeded(); return named("Second") != nil }

    // A click that is refused does not leave two buttons on.
    f.control.refusal = Refusal(result: VSPK_ERROR_OUTPUT)
    named("Second")?.performClick(nil)
    await until { f.model.messages[.output] != nil && named("Second")?.state == .off }
    equal(named("First")?.state, .on)
}

/// The hand over the speakers, in the real window, never shown.
@MainActor
func pointer() async {
    let f = await Fixture.connected()
    f.model.tab = .speakers
    let window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 500, height: 1600), styleMask: [.titled],
                          backing: .buffered, defer: true)
    let view = WindowContent(rootView: MainView(model: f.model))
    window.contentView = view
    func areas(_ view: NSView) -> [Hand.Area] {
        (view as? Hand.Area).map { [$0] } ?? view.subviews.flatMap(areas)
    }
    func event(_ type: NSEvent.EventType, _ place: NSPoint) -> NSEvent {
        NSEvent.mouseEvent(with: type, location: place, modifierFlags: [], timestamp: ProcessInfo.processInfo.systemUptime,
                           windowNumber: window.windowNumber, context: nil, eventNumber: 0, clickCount: 1, pressure: 1)!
    }
    func middle(_ area: NSView) -> NSPoint {
        area.convert(NSPoint(x: area.bounds.midX, y: area.bounds.midY), to: nil)
    }
    await until { view.layoutSubtreeIfNeeded(); return areas(view).count == 6 }
    // None has been clicked.
    for area in areas(view) {
        NSCursor.arrow.set()
        area.mouseMoved(with: event(.mouseMoved, middle(area)))
        equal(NSCursor.current, .openHand)
        area.updateTrackingAreas()
        equal(area.trackingAreas.count, 1)
    }
    // A neighbor is entered before the last one is left.
    let two = areas(view)
    two[0].mouseMoved(with: event(.mouseMoved, middle(two[0])))
    two[1].mouseMoved(with: event(.mouseMoved, middle(two[1])))
    two[0].mouseExited(with: event(.mouseMoved, middle(two[1])))
    equal(NSCursor.current, .openHand)
    two[1].mouseExited(with: event(.mouseMoved, .zero))
    equal(NSCursor.current, .arrow)

    // Held, and let go beside it. The gesture itself needs a window on the screen.
    two[0].closed = true
    equal(NSCursor.current, .closedHand)
    check(!window.areCursorRectsEnabled)
    two[0].mouseExited(with: event(.mouseMoved, .zero))
    equal(NSCursor.current, .closedHand)
    // What a view without a pointer of its own does.
    let update = NSEvent.enterExitEvent(with: .cursorUpdate, location: .zero, modifierFlags: [], timestamp: 0,
                                        windowNumber: window.windowNumber, context: nil, eventNumber: 0,
                                        trackingNumber: 0, userData: nil)!
    two[0].superview?.cursorUpdate(with: update)
    equal(NSCursor.current, .closedHand)
    two[0].closed = false
    equal(NSCursor.current, .arrow)
    check(window.areCursorRectsEnabled)

    // The view goes while a speaker is held.
    two[0].closed = true
    f.model.tab = .output
    await until { view.layoutSubtreeIfNeeded(); return areas(view).isEmpty }
    await until { NSCursor.current == .arrow }
    check(window.areCursorRectsEnabled)
}

/// The fields for the angles in the real window.
@MainActor
func angleFields() async {
    let f = await Fixture.connected()
    f.model.tab = .speakers
    let window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 500, height: 1600), styleMask: [.titled],
                          backing: .buffered, defer: true)
    let view = NSHostingView(rootView: MainView(model: f.model))
    window.contentView = view
    func all<T: NSView>(_ view: NSView, _ type: T.Type) -> [T] {
        (view as? T).map { [$0] } ?? view.subviews.flatMap { all($0, type) }
    }
    func fields() -> [NSTextField] { all(view, NSTextField.self).filter(\.isEditable) }
    func type(_ text: String, in index: Int) {
        window.makeFirstResponder(fields()[index])
        let editor = fields()[index].currentEditor() as? NSTextView
        editor?.insertText(text, replacementRange: NSRange(location: 0, length: editor?.string.count ?? 0))
    }
    func texts() -> [String] { fields().map(\.stringValue) }
    await until { view.layoutSubtreeIfNeeded(); return fields().count == 3 }
    equal(texts(), ["30", "100", "145"])

    // Going to the next field enters the number.
    type("22", in: 0)
    await wait(0.05)
    type("90", in: 1)
    await until { f.control.state.settings.angles.front == 22 }
    window.makeFirstResponder(nil)
    await until { f.control.state.settings.angles.side == 90 }
    await until { texts() == ["22", "90", "145"] }

    // What is not taken jumps back.
    type("300", in: 2)
    await wait(0.05)
    window.makeFirstResponder(nil)
    await until { f.model.messages[.speakers] != nil && texts() == ["22", "90", "145"] }
    f.control.refusal = Refusal(result: VSPK_ERROR_SAVE)
    type("150", in: 2)
    await wait(0.05)
    window.makeFirstResponder(nil)
    await until { f.model.messages[.speakers]?.contains("saved") == true }
    await until { texts() == ["22", "90", "145"] }
    f.control.refusal = nil

    f.model.resetAngles()
    await until { texts() == ["30", "100", "145"] }

    // A number that is being typed when another HRTF is chosen is for the old one, although both have the
    // same value now.
    type("44", in: 0)
    await wait(0.05)
    f.model.choose(hrtf: "Mine")
    await until { view.layoutSubtreeIfNeeded(); return f.control.state.hrtfs[0].angles.front == 44 }
    window.makeFirstResponder(nil)
    await wait(0.1)
    equal(texts(), ["30", "100", "145"])
    equal(f.control.state.hrtfs[1].angles, Angles())
    f.model.choose(hrtf: "")
    await until { view.layoutSubtreeIfNeeded(); return texts() == ["44", "100", "145"] }
    // With plain stereo they are there, but cannot be used.
    f.model.choose(rendering: .downmix)
    await until { view.layoutSubtreeIfNeeded(); return fields().allSatisfy { !$0.isEnabled } }
    equal(fields().count, 3)
}

/// Command-1 to 3, as the menu gets them.
@MainActor
func shortcuts() {
    let delegate = AppDelegate(control: FakeControl())
    let menu = delegate.makeMenu()
    for (key, tab) in [("2", SettingsModel.Tab.speakers), ("3", .operation), ("1", .output)] {
        let event = NSEvent.keyEvent(with: .keyDown, location: .zero, modifierFlags: .command, timestamp: 0,
                                     windowNumber: 0, context: nil, characters: key,
                                     charactersIgnoringModifiers: key, isARepeat: false, keyCode: 0)
        check(menu.performKeyEquivalent(with: event!), "Command-\(key) does nothing")
        equal(delegate.model.tab, tab)
    }
}

func texts() {
    var state = ServiceState()
    equal(Texts.status(state).title, "No output chosen")
    state.settings.output = "A"
    state.settings.outputName = "First"
    // As between two routers, when the buffer has been changed.
    equal(Texts.status(state), Texts.Status(kind: .waiting, title: "Starting", detail: "“First” is being started."))
    state.error = "another router is running"
    equal(Texts.status(state).detail,
          "Another user or program plays Virtual Speakers now. This is tried again every few seconds.")
    equal(Texts.status(state).title, "Not running")
    var router = RouterStatus(state: .running, attached: true, playing: true, rate: 44100, latencyFrames: 1323)
    func title() -> String { state.router = router; return Texts.status(state).title }
    equal(title(), "Playing")
    router.playing = false
    equal(title(), "Ready")
    for (value, text) in [(RouterState.idle, "Ready"), (.missing, "Output not connected"),
                          (.busy, "In use elsewhere"), (.starting, "Starting"), (.stopped, "Stopped")] {
        router.state = value
        equal(title(), text)
    }
    router.state = .running
    router.attached = false
    equal(title(), "Connecting to the audio driver")
    equal(Texts.rate(44100), "44.1 kHz")
    equal(Texts.rate(192000), "192 kHz")
    equal(Texts.rate(11025), "11.025 kHz")
    equal(Texts.latency(router), "30 ms")
    equal(Texts.latency(.stable, router), "")
    router.stepLatencies = [.lowLatency: 926, .stable: 2461]
    equal(BufferStep.allCases.map { Texts.latency($0, router) }, ["about 21 ms", "", "about 56 ms"])
    equal(Texts.latency(.stable, nil), "")
    router.rate = 0
    equal(Texts.latency(.stable, router), "")
    check(Texts.buffer(frames: 128).contains("128 frames"))

    equal(Texts.error("the output refuses 96000 Hz"), "The output refuses 96000 Hz.")
    equal(Texts.error("the settings could not be read; the defaults are used. The file is now /a/b"),
          "The saved settings could not be read, so everything is back to the defaults. The file is now /a/b.")
    equal(Texts.error("not a readable SOFA file (10000)"), "This is not a SOFA file, or it is damaged.")
    equal(Texts.error("the import crashed"), "The file is probably damaged.")
    equal(Texts.error("the HRTF a cannot be used: file too short; the default one is used instead"),
          "The HRTF a cannot be used: file too short. The included one is used instead.")
    equal(Texts.error("the default HRTF cannot be used: wrong size; the downmix is used instead"),
          "The included HRTF cannot be used: wrong size. Plain stereo is used instead.")
    equal(Texts.error(""), "")
    for code in 1...20 { check(Texts.refusal(Refusal(result: vspk_result(UInt32(code)))).hasSuffix(".")) }
    // The daemon's texts may change, and nobody would notice here.
    let source = URL(fileURLWithPath: CommandLine.arguments[1])
    var code = ""
    for folder in ["router/src", "daemon/src", "control/src", "dsp/src"] {
        let directory = source.appendingPathComponent(folder)
        for file in try! FileManager.default.contentsOfDirectory(at: directory, includingPropertiesForKeys: nil) {
            code += (try? String(contentsOf: file, encoding: .utf8)) ?? ""
        }
    }
    for message in Array(Texts.plain.keys) + Texts.parts.keys {
        check(code.contains("\"\(message)"), "nobody says: \(message)")
    }

    let german = Locale(identifier: "de_DE"), english = Locale(identifier: "en_US")
    equal(NumberText.parse("2,5", in: 0...9, locale: german), 2.5)
    equal(NumberText.parse("0", in: 0...9, locale: english), 0)
    equal(NumberText.text(86400, locale: english), "86400")
    equal(NumberText.text(0.25, locale: german), "0,25")
    let front = SpeakerPair.front.range
    equal(NumberText.parse(" 22,5 ", in: front, locale: german), 22.5)
    equal(NumberText.parse("22.5", in: front, locale: english), 22.5)
    equal(NumberText.parse("60,1", in: front, locale: german), nil)
    equal(NumberText.parse("4.99", in: front, locale: english), nil)
    equal(Texts.angleRange(.rear), "Enter an angle from 120 to 175 degrees for the rear speakers.")
}

@MainActor
func licenses() {
    let source = URL(fileURLWithPath: CommandLine.arguments[1])
    let files = try! FileManager.default.contentsOfDirectory(
        atPath: source.appendingPathComponent("LICENSES").path)
    let all = License.all(in: source)
    equal(all.map(\.id).sorted(), files.sorted())
    check(!all.contains { $0.id == "LICENSE" }, "the project's own license is not one of others")
    for license in all {
        check(License.isKnown(license.id), "\(license.id) needs a name in Licenses.swift")
        check(license.text.count > 500, license.id)
        // Nothing has to be scrolled sideways.
        let view = NSHostingController(rootView: LicenseText(text: license.text))
        let size = view.sizeThatFits(in: CGSize(width: 340, height: CGFloat.greatestFiniteMagnitude))
        check(size.width <= 340 && size.height > 300, "\(license.id) is \(size)")
    }
    equal(License.all(in: source.appendingPathComponent("nowhere")), [])
}

func fromC() {
    // Everything that may be null
    var settings = vspk_settings()
    settings.size = MemoryLayout<vspk_settings>.size
    var state = vspk_control_state()
    withUnsafePointer(to: &settings) {
        state.settings = $0
        state.speaker_setup = VSPK_SPEAKERS_OCTAGONAL
        equal(ServiceState(state).speakerSetup, .octagonal)
        let empty = ServiceState(state)
        check(empty.settings.output == nil && empty.settings.apps.isEmpty && empty.router == nil)
        check(empty.error == nil && empty.hrtfs.isEmpty)
        var one = vspk_hrtf(name: nil, shipped: true, room: 0.25, front_angle: 10, side_angle: 70, rear_angle: 130)
        withUnsafePointer(to: &one) {
            state.hrtfs = $0
            state.hrtf_count = 1
            equal(ServiceState(state).hrtfs, [HRTF(name: "", shipped: true, room: 0.25,
                                                   angles: Angles(front: 10, side: 70, rear: 130))])
        }
    }
    // There and back
    var out = Settings()
    for setting in [Setting.output("A"), .mode(.apps), .apps(["x", "ü"]), .hold(3), .buffer(.lowLatency), .buffer(.stable), .rendering(.downmix),
                    .hrtf("h"), .room(0.75, of: ""), .angles([.side: 70], of: ""),
                    .angles([.front: 10, .side: 80, .rear: 130], of: "h"), .apps([]), .output(nil)] {
        withC(setting) { c, which in
            if let owner = setting.kind.owner {
                equal(which.rawValue & VSPK_SETTING_OF_HRTF.rawValue, VSPK_SETTING_OF_HRTF.rawValue)
                equal(which.rawValue & VSPK_SETTING_HRTF.rawValue, 0)
                equal(String(cString: c.pointee.hrtf), owner)
                var count = 1
                if case .angles(let angles, _) = setting { count = angles.count }
                equal(which.rawValue.nonzeroBitCount, count + 1)
            } else {
                equal(which.rawValue.nonzeroBitCount, 1)
            }
            var changed = ServiceState()
            if let owner = setting.kind.owner { changed.settings.hrtf = owner }
            changed.apply(setting)
            let expected = changed.settings
            out = Settings(c.pointee)
            switch setting.kind {
            case .output: equal(out.output, expected.output)
            case .mode: equal(out.mode, expected.mode)
            case .apps: equal(out.apps, expected.apps)
            case .hold: equal(out.hold, expected.hold)
            case .buffer:
                equal(out.buffer, expected.buffer)
                equal(c.pointee.buffer_frames, 0)
            case .rendering: equal(out.rendering, expected.rendering)
            case .hrtf: equal(out.hrtf, expected.hrtf)
            case .room: equal(out.room, expected.room)
            case .angles:
                guard case .angles(let angles, _) = setting else { break }
                for pair in angles.keys { equal(out.angles[pair], expected.angles[pair]) }
            }
        }
    }
    var status = vspk_status()
    status.state = VSPK_STATE_BUSY
    status.sample_rate = 96000
    equal(RouterStatus(status), RouterStatus(state: .busy, attached: false, playing: false, rate: 96000,
                                             latencyFrames: 0))
    status.step_latency_frames = (1018, 0, 2554)
    equal(RouterStatus(status).stepLatencies, [.lowLatency: 1018, .stable: 2554])
    settings.buffer = VSPK_BUFFER_FRAMES
    settings.buffer_frames = 128
    equal(Settings(settings).buffer, .frames(128))
    equal(Connection(VSPK_ERROR_VERSION), .otherVersion)
    equal(Connection(VSPK_ERROR_NO_DAEMON), .noService)
}

Task { @MainActor in
    fromC()
    texts()
    speakerCircle()
    licenses()
    await connecting()
    await changes()
    await refusals()
    await buffer()
    await interruptions()
    await speakerSetup()
    await lateStates()
    await slider()
    await angles()
    await outputs()
    await hrtfs()
    await hrtfValues()
    await meters()
    await keyboard()
    await pointer()
    await angleFields()
    shortcuts()
    print(failures == 0 ? "ok" : "\(failures) failed")
    exit(failures == 0 ? 0 : 1)
}
RunLoop.main.run()
