// SPDX-License-Identifier: BSL-1.0
//
// The app with a stand-in for the daemon, to look at. Not part of the product. It needs nothing installed and
// plays nothing.
//
//   open "build/app/Virtual Speakers Demo.app" [--args OPTION...]
//     --scenario NAME, --dark, --light, --size WxH, --licenses, --tab output|speakers|operation, --choose UID (an
//     output), --bottom (scrolled),
//     --accessibility (prints what VoiceOver gets, and ends)
//
// The menu Demo changes to another scenario while it runs.
import AppKit
import VspkControl

@MainActor
final class Demo: NSObject {
    let control = FakeControl()
    private var phase = 0.0
    private var playing = false

    static let scenarios = ["playing", "idle", "apps", "no-output", "unplugged", "busy", "error", "refused",
                            "many-outputs", "buffer-frames", "stereo-setup",
                            "custom-setup", "no-service", "other-version"]

    private static let outputs = [
        Output(uid: "BuiltIn", name: "MacBook Pro Speakers", rate: 48000),
        Output(uid: "DAC", name: "USB Headphone Amplifier", rate: 44100),
        Output(uid: "HDMI", name: "DELL U2723QE", rate: 48000),
    ]
    private static let playingRouter = RouterStatus(state: .running, attached: true, playing: true, rate: 44100,
                                                    latencyFrames: 1436,
                                                    stepLatencies: [.lowLatency: 924, .standard: 1436, .stable: 2460])

    func prepare(_ scenario: String) {
        var state = ServiceState()
        state.version = "0.1.0"
        state.settings.output = "DAC"
        state.settings.outputName = "USB Headphone Amplifier"
        state.router = Self.playingRouter
        state.renderingUsed = .binaural
        state.speakerSetup = .rear71
        state.hrtfs = [HRTF(name: "KU100", shipped: true), HRTF(name: "My ears 2026", shipped: false, room: 0.3,
                            angles: Angles(front: 22, side: 100, rear: 150))]
        control.outputs = Self.outputs
        control.connection = .connected
        control.refusal = nil
        control.importRefusal = nil
        control.setupRefusal = nil
        control.delay = 0.1
        playing = true
        switch scenario {
        case "idle":
            state.router?.state = .idle
            state.router?.playing = false
            playing = false
        case "apps":
            state.settings.mode = .apps
            state.settings.apps = ["com.apple.Music", "com.apple.TV", "com.example.not-installed"]
        case "no-output":
            state.settings.output = nil
            state.settings.outputName = nil
            state.router = nil
            playing = false
        case "unplugged":
            state.router?.state = .missing
            state.router?.stepLatencies = [:]
            state.router?.playing = false
            control.outputs.remove(at: 1)
            playing = false
        case "busy":
            state.router?.state = .busy
            state.router?.attached = false
            playing = false
        case "error":
            state.router = nil
            state.error = "no answer from the broker (is Virtual Speakers installed?)"
            playing = false
        case "refused":
            state.renderingUsed = .downmix
            control.delay = 1.5
            control.refusal = Refusal(result: VSPK_ERROR_OUTPUT, why: "the output device cannot be started")
            control.importRefusal = Refusal(result: VSPK_ERROR_ARGUMENT, why: "not a SOFA file")
        case "many-outputs":
            let long = "Conference Room Loudspeakers and Subwoofer on the Second Floor, Left of the Stairs"
            control.outputs += (1...9).map { Output(uid: "D\($0)", name: "Interface Outputs \($0)", rate: 192000) }
            control.outputs.append(Output(uid: "Long", name: long + ", 384 kHz", rate: 384000))
            state.settings.output = "Long"
            state.settings.outputName = long
            state.hrtfs.append(HRTF(name: String(repeating: "A rather long name of an HRTF ", count: 4),
                                    shipped: false))
            state.settings.hrtf = state.hrtfs.last!.name
        case "buffer-frames":
            state.settings.buffer = .frames(128)
            state.router?.latencyFrames = 668
        case "stereo-setup":
            state.speakerSetup = .stereo
        case "custom-setup":
            state.speakerSetup = .other
            control.setupRefusal = Refusal(result: VSPK_ERROR_DEVICE_REFUSED, why: "macOS refuses the speaker setup")
        case "no-service":
            control.connection = .noService
        case "other-version":
            control.connection = .otherVersion
        default:
            break
        }
        control.state = state
    }

    @objc func choose(_ item: NSMenuItem) {
        prepare(item.title)
        control.connect()
    }

    /// Something like a film: all channels, some more than others.
    func startLevels() {
        Timer.scheduledTimer(withTimeInterval: 0.04, repeats: true) { _ in
            MainActor.assumeIsolated {
                guard self.playing, self.control.levelsWanted, self.control.state.settings.output != nil
                else { return }
                self.phase += 0.04
                let gains: [Float] = [0.5, 0.45, 1.15, 0.8, 0.12, 0.1, 0.03, 0]
                self.control.send(.levels(gains.enumerated().map { channel, gain in
                    gain * Float(0.35 + 0.65 * abs(sin(self.phase * (1.1 + 0.37 * Double(channel)))))
                }))
            }
        }
    }

    func addMenu() {
        let menu = NSMenu(title: "Demo")
        for name in Self.scenarios {
            let item = NSMenuItem(title: name, action: #selector(choose(_:)), keyEquivalent: "")
            item.target = self
            menu.addItem(item)
        }
        let item = NSMenuItem()
        item.submenu = menu
        NSApp.mainMenu?.addItem(item)
    }
}

let arguments = CommandLine.arguments
func value(_ name: String) -> String? {
    arguments.firstIndex(of: name).flatMap { $0 + 1 < arguments.count ? arguments[$0 + 1] : nil }
}

let demo = Demo()
demo.prepare(value("--scenario") ?? "playing")
let delegate = AppDelegate(control: demo.control)
let app = NSApplication.shared
app.delegate = delegate
app.setActivationPolicy(.regular)
if arguments.contains("--dark") { app.appearance = NSAppearance(named: .darkAqua) }
if arguments.contains("--light") { app.appearance = NSAppearance(named: .aqua) }
@MainActor
func launched() {
    demo.addMenu()
    demo.startLevels()
    if let size = value("--size")?.split(separator: "x").compactMap({ Double($0) }), size.count == 2 {
        delegate.mainWindow.setContentSize(NSSize(width: size[0], height: size[1]))
        delegate.mainWindow.center()
    }
    if arguments.contains("--licenses") { delegate.showLicenses(nil) }
    if let name = value("--tab"), let tab = SettingsModel.Tab.allCases.first(where: { "\($0)" == name }) {
        delegate.model.tab = tab
    }
    if let uid = value("--choose") {
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.5) { delegate.model.choose(output: uid) }
    }
    if arguments.contains("--accessibility") {
        // Within a process the answers come on the thread that asks.
        DispatchQueue.main.asyncAfter(deadline: .now() + 1.5) {
            var windows: CFTypeRef?
            let app = AXUIElementCreateApplication(getpid())
            AXUIElementCopyAttributeValue(app, kAXWindowsAttribute as CFString, &windows)
            for window in windows as? [AXUIElement] ?? [] { printAccessibility(window) }
            exit(0)
        }
    }
    if arguments.contains("--bottom") {
        DispatchQueue.main.asyncAfter(deadline: .now() + 1) {
            guard let view = scrollView(in: delegate.mainWindow.contentView), let content = view.documentView
            else { return }
            let end = content.isFlipped ? content.bounds.height - view.contentSize.height : 0
            view.contentView.scroll(to: NSPoint(x: 0, y: end))
            view.reflectScrolledClipView(view.contentView)
        }
    }
}

/// What a screen reader is given: role, label, value, help.
func printAccessibility(_ element: AXUIElement, _ depth: Int = 0) {
    func get(_ name: String) -> CFTypeRef? {
        var value: CFTypeRef?
        return AXUIElementCopyAttributeValue(element, name as CFString, &value) == .success ? value : nil
    }
    let texts = [kAXRoleAttribute, kAXTitleAttribute, kAXDescriptionAttribute, kAXValueAttribute,
                 kAXValueDescriptionAttribute, kAXHelpAttribute].map { name in
        get(name).map { "\($0)" } ?? ""
    }
    print(String(repeating: "  ", count: depth) + texts.filter { !$0.isEmpty }.joined(separator: " | "))
    for child in get(kAXChildrenAttribute) as? [AXUIElement] ?? [] { printAccessibility(child, depth + 1) }
}

@MainActor
func scrollView(in view: NSView?) -> NSScrollView? {
    if let found = view as? NSScrollView { return found }
    return view?.subviews.lazy.compactMap { scrollView(in: $0) }.first
}
// Before the app's delegate is told, so once more around.
NotificationCenter.default.addObserver(forName: NSApplication.didFinishLaunchingNotification, object: nil,
                                       queue: nil) { _ in
    DispatchQueue.main.async { launched() }
}
app.run()
