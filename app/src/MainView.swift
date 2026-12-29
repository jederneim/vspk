// SPDX-License-Identifier: BSL-1.0
import AppKit
import SwiftUI

struct MainView: View {
    @ObservedObject var model: SettingsModel

    static let minimum = CGSize(width: 440, height: 360)
    static let ideal = CGSize(width: 580, height: 660)

    var body: some View {
        Group {
            switch model.phase {
            case .connecting:
                VStack(spacing: 12) {
                    ProgressView()
                    Text("Connecting…").foregroundColor(.secondary)
                }
            case .failed(let why):
                FailureView(why: why)
            case .connected:
                settings
            }
        }
        .frame(minWidth: Self.minimum.width, maxWidth: .infinity, minHeight: Self.minimum.height,
               maxHeight: .infinity)
    }

    private var settings: some View {
        VStack(spacing: 0) {
            VStack(spacing: 14) {
                if let state = model.steady { StateView(state: state) }
                tabs
            }
            .padding(EdgeInsets(top: 16, leading: 20, bottom: 12, trailing: 20))
            .frame(maxWidth: 680)
            Divider()
            ScrollView {
                VStack(alignment: .leading, spacing: 20) {
                    switch model.tab {
                    case .output:
                        if let setup = model.poorSetup { SetupSection(model: model, setup: setup) }
                        OutputSection(model: model)
                        PlayAsSection(model: model)
                        SettingsSection(title: "Levels") { MetersView(levels: model.levels) }
                    case .speakers: SpeakersSection(model: model)
                    case .operation:
                        ModeSection(model: model)
                        BufferSection(model: model)
                    }
                }
                .padding(20)
                .frame(maxWidth: 680)
                .frame(maxWidth: .infinity)
            }
            // Each tab starts at its top.
            .id(model.tab)
        }
    }

    private var tabs: some View {
        Picker("Settings", selection: $model.tab) {
            ForEach(SettingsModel.Tab.allCases, id: \.self) { tab in
                // A message can come when another tab is shown already.
                Text(Texts.name(tab) + (model.hasMessage(in: tab) && tab != model.tab ? " ⚠︎" : "")).tag(tab)
            }
        }
        .pickerStyle(.segmented)
        .labelsHidden()
        .frame(maxWidth: 360)
    }
}

/// A heading, a box, and the message if something in it was refused.
struct SettingsSection<Content: View>: View {
    let title: String
    var busy = false
    var message: String?
    var dismiss: () -> Void = {}
    @ViewBuilder let content: Content

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack(spacing: 8) {
                Text(title).font(.headline).accessibilityAddTraits(.isHeader)
                if busy { ProgressView().controlSize(.small).accessibilityLabel("In progress") }
            }
            .frame(height: 16)
            if let message = message {
                HStack(alignment: .firstTextBaseline, spacing: 8) {
                    Image(systemName: "exclamationmark.triangle.fill").foregroundColor(.orange)
                        .accessibilityLabel("Problem")
                    Text(message).fixedSize(horizontal: false, vertical: true)
                        .textSelection(.enabled)
                    Spacer(minLength: 0)
                    Button(action: dismiss) { Image(systemName: "xmark") }
                        .buttonStyle(.borderless)
                        .accessibilityLabel("Dismiss")
                }
                .padding(10)
                .background(RoundedRectangle(cornerRadius: 8).fill(Color.orange.opacity(0.15)))
            }
            VStack(alignment: .leading, spacing: 12) { content }
                .frame(maxWidth: .infinity, alignment: .leading)
                .padding(14)
                .background(RoundedRectangle(cornerRadius: 10).fill(Color(nsColor: .controlBackgroundColor)))
                .overlay(RoundedRectangle(cornerRadius: 10).strokeBorder(Color(nsColor: .separatorColor)))
        }
    }
}

// ---- State

/// Above the tabs, so that it can always be seen.
private struct StateView: View {
    let state: ServiceState

    var body: some View {
        let status = Texts.status(state)
        VStack(alignment: .leading, spacing: 8) {
            HStack(alignment: .firstTextBaseline, spacing: 10) {
                Image(systemName: symbol(status.kind)).foregroundColor(color(status.kind)).font(.title2)
                    .accessibilityHidden(true)
                VStack(alignment: .leading, spacing: 2) {
                    Text(status.title).font(.title3.weight(.semibold))
                    Explanation(status.detail)
                }
                Spacer(minLength: 12)
                if let router = state.router, router.rate > 0, router.state != .missing {
                    VStack(alignment: .trailing, spacing: 2) {
                        Text(Texts.rate(router.rate)).font(.title3.monospacedDigit())
                            .accessibilityLabel("Sample rate \(Texts.rate(router.rate))")
                        Text("\(Texts.latency(router)) latency").font(.callout.monospacedDigit())
                            .foregroundColor(.secondary)
                    }
                    .fixedSize()
                }
            }
            // Without a router the error is why, and part of the text above.
            if let error = state.error, state.router != nil || state.settings.output == nil {
                HStack(alignment: .firstTextBaseline, spacing: 8) {
                    Image(systemName: "exclamationmark.triangle.fill").foregroundColor(.orange)
                        .accessibilityLabel("Problem")
                    Text(Texts.error(error)).fixedSize(horizontal: false, vertical: true)
                        .textSelection(.enabled)
                }
            }
        }
    }

    private func symbol(_ kind: Texts.Status.Kind) -> String {
        switch kind {
        case .playing: return "speaker.wave.2.fill"
        case .ready: return "checkmark.circle.fill"
        case .waiting: return "pause.circle.fill"
        case .problem: return "exclamationmark.triangle.fill"
        }
    }

    private func color(_ kind: Texts.Status.Kind) -> Color {
        switch kind {
        case .playing: return .accentColor
        case .ready: return .green
        case .waiting: return .secondary
        case .problem: return .orange
        }
    }
}

/// What apps play, channel by channel.
struct MetersView: View {
    @ObservedObject var levels: LevelsModel
    private static let height: CGFloat = 84
    private static let marks = [0, -20, -40, -60]

    var body: some View {
        HStack(alignment: .top, spacing: 8) {
            ForEach(0..<LevelsModel.channelCount, id: \.self) { channel in
                let name = Texts.channels[channel]
                VStack(spacing: 4) {
                    bar(levels.shown[channel])
                    Text(name.short).font(.caption).foregroundColor(.secondary)
                }
                .frame(maxWidth: .infinity)
                .help(name.long)
                .accessibilityRepresentation {
                    // Drawn shapes alone would not be there for VoiceOver.
                    ProgressView(value: Double(LevelsModel.part(levels.shown[channel])))
                        .accessibilityLabel("Level, \(name.long)")
                        .accessibilityValue(Texts.level(levels.shown[channel]))
                        .accessibilityAddTraits(.updatesFrequently)
                }
            }
            ZStack(alignment: .topTrailing) {
                ForEach(Self.marks, id: \.self) { mark in
                    Text(mark == 0 ? "0 dB" : "\(mark)").font(.caption2.monospacedDigit())
                        .foregroundColor(.secondary)
                        .offset(y: Self.height * (1 - LevelsModel.part(Double(mark))) - 6)
                }
            }
            .frame(height: Self.height, alignment: .top)
            .accessibilityHidden(true)
        }
        .padding(.top, 4)
    }

    private func bar(_ decibels: Double) -> some View {
        ZStack(alignment: .bottom) {
            RoundedRectangle(cornerRadius: 3).fill(Color.primary.opacity(0.08))
            RoundedRectangle(cornerRadius: 3)
                .fill(decibels > 0 ? Color.red : Color.accentColor)
                .frame(height: Self.height * LevelsModel.part(decibels))
        }
        .frame(maxWidth: 36)
        .frame(height: Self.height)
    }
}

// ---- The speaker setup of macOS, if it takes channels away

private struct SetupSection: View {
    @ObservedObject var model: SettingsModel
    let setup: SpeakerSetup

    var body: some View {
        SettingsSection(title: "Speaker setup", busy: model.resettingSetup, message: model.messages[.setup],
                        dismiss: { model.dismissMessage(in: .setup) }) {
            Label {
                Text(Texts.setup(setup)).fixedSize(horizontal: false, vertical: true)
            } icon: {
                Image(systemName: "exclamationmark.triangle.fill").foregroundColor(.orange)
            }
            Button("Use \(Texts.fullSetup)") { Task { await model.resetSpeakerSetup() } }
                .disabled(model.resettingSetup)
                .frame(maxWidth: .infinity, alignment: .trailing)
        }
    }
}

// ---- Output

private struct OutputSection: View {
    @ObservedObject var model: SettingsModel
    @StateObject private var group = RadioGroup()

    var body: some View {
        SettingsSection(title: "Output device", busy: model.slow.contains(.output),
                        message: model.messages[.output],
                        dismiss: { model.dismissMessage(in: .output) }) {
            let rows = model.outputRows
            let selected = model.settings.output
            ForEach(Array(rows.enumerated()), id: \.element.id) { index, row in
                RadioRow(group: group, index: index, title: row.name,
                         note: !row.connected ? "Not connected" : row.rate > 0 ? Texts.rate(row.rate) : "",
                         selected: row.uid == selected) { model.choose(output: row.uid) }
                    // Two devices of the same kind have the same name.
                    .help(rows.filter { $0.name == row.name }.count > 1 ? row.uid : "")
            }
            if rows.isEmpty { Explanation("No device that could be the output is connected.") }
            RadioRow(group: group, index: rows.count, title: "None",
                     explanation: "Nothing is played, and Virtual Speakers is hidden from other apps.",
                     selected: selected == nil) { model.choose(output: nil) }
        }
    }
}

// ---- Binaural or plain stereo

private struct PlayAsSection: View {
    @ObservedObject var model: SettingsModel
    @StateObject private var group = RadioGroup()

    var body: some View {
        SettingsSection(title: "Play as", busy: model.slow.contains(.rendering),
                        message: model.messages[.rendering],
                        dismiss: { model.dismissMessage(in: .rendering) }) {
            ForEach(Array(Rendering.allCases.enumerated()), id: \.element) { index, rendering in
                RadioRow(group: group, index: index, title: Texts.name(rendering),
                         explanation: Texts.explanation(rendering),
                         selected: model.settings.rendering == rendering) { model.choose(rendering: rendering) }
            }
            if let used = model.otherRenderingUsed {
                Label("At the moment, \(Texts.name(used).lowercased()) is played instead.",
                      systemImage: "info.circle")
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
    }
}

/// As a sheet of the window it belongs to.
@MainActor
func present(_ panel: NSOpenPanel, _ chosen: @escaping ([URL]) -> Void) {
    let done: (NSApplication.ModalResponse) -> Void = { if $0 == .OK { chosen(panel.urls) } }
    if let window = NSApp.keyWindow ?? NSApp.mainWindow {
        panel.beginSheetModal(for: window, completionHandler: done)
    } else {
        done(panel.runModal())
    }
}

// ---- Operating mode

private struct ModeSection: View {
    @ObservedObject var model: SettingsModel
    @StateObject private var group = RadioGroup()
    private static let order = [Mode.onDemand, .always, .apps]

    var body: some View {
        let settings = model.settings
        SettingsSection(title: "When the output is on", busy: model.slow.contains(.mode),
                        message: model.messages[.mode],
                        dismiss: { model.dismissMessage(in: .mode) }) {
            ForEach(Array(Self.order.enumerated()), id: \.element) { index, mode in
                RadioRow(group: group, index: index, title: Texts.name(mode),
                         explanation: Texts.explanation(mode),
                         selected: settings.mode == mode) { model.choose(mode: mode) }
            }
            if settings.mode == .apps {
                Divider()
                AppsList(model: model, ids: settings.apps)
            }
            if settings.mode != .always {
                Divider()
                HoldField(model: model, seconds: settings.hold)
            }
        }
    }
}

private struct AppsList: View {
    @ObservedObject var model: SettingsModel
    let ids: [String]
    @State private var running: [AppInfo] = []

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack {
                Text("Apps").accessibilityAddTraits(.isHeader)
                Spacer()
                addMenu
            }
            if ids.isEmpty {
                Explanation("The list is empty, so this works as on demand. Add the apps that you want to hear "
                    + "from the first moment.")
            }
            ForEach(ids, id: \.self) { id in row(AppCatalog.app(id)) }
        }
    }

    private var addMenu: some View {
        Menu("Add App") {
            Button("Choose…", action: chooseApps)
            let others = running.filter { !ids.contains($0.id) }
            if !others.isEmpty {
                Divider()
                Text("Open now")
                ForEach(others) { app in
                    Button { model.add(apps: [app.id]) } label: {
                        Image(nsImage: small(app.icon))
                        Text(app.name)
                    }
                }
            }
        }
        .fixedSize()
        .onAppear { running = AppCatalog.running() }
        .onReceive(NSWorkspace.shared.notificationCenter.publisher(
            for: NSWorkspace.didLaunchApplicationNotification)) { _ in running = AppCatalog.running() }
        .onReceive(NSWorkspace.shared.notificationCenter.publisher(
            for: NSWorkspace.didTerminateApplicationNotification)) { _ in running = AppCatalog.running() }
    }

    private func row(_ app: AppInfo) -> some View {
        HStack(spacing: 8) {
            Image(nsImage: app.icon).resizable().frame(width: 24, height: 24).accessibilityHidden(true)
            VStack(alignment: .leading, spacing: 0) {
                Text(app.name).lineLimit(1).truncationMode(.middle)
                if app.path == nil { Explanation("Not found on this Mac") }
            }
            .accessibilityElement(children: .combine)
            .help(app.id)
            Spacer(minLength: 12)
            Button { model.remove(app: app.id) } label: { Image(systemName: "minus.circle") }
                .buttonStyle(.borderless)
                .help("Remove \(app.name) from the list")
                .accessibilityLabel("Remove \(app.name)")
        }
    }

    private func small(_ icon: NSImage) -> NSImage {
        let copy = icon.copy() as! NSImage
        copy.size = NSSize(width: 16, height: 16)
        return copy
    }

    private func chooseApps() {
        let panel = NSOpenPanel()
        panel.message = "Choose the apps whose sounds should be complete."
        panel.prompt = "Add"
        panel.directoryURL = URL(fileURLWithPath: "/Applications")
        panel.allowedContentTypes = [.applicationBundle]
        panel.allowsMultipleSelection = true
        present(panel) { urls in
            let without = urls.filter { AppCatalog.identifier(of: $0) == nil }
            model.add(apps: urls.compactMap(AppCatalog.identifier))
            if let app = without.first {
                model.show("“\(AppCatalog.name(of: app))” has no identifier by which it could be recognized.",
                           in: .mode)
            }
        }
    }
}

private struct HoldField: View {
    @ObservedObject var model: SettingsModel
    let seconds: Double

    var body: some View {
        HStack(spacing: 6) {
            Text("Keep the output on for").fixedSize()
            NumberField(title: "Seconds", label: "Seconds that the output stays on after a sound",
                        value: seconds, width: 64, enter: { model.setHold($0) },
                        isLeft: { model.tab != .operation })
            Stepper("Seconds", value: Binding(get: { seconds }, set: { model.setHold(NumberText.text($0)) }),
                    in: 0...86400, step: 1)
                .labelsHidden()
            Text("seconds after the last sound").lineLimit(2)
            Spacer(minLength: 0)
        }
    }
}

// ---- Buffer

private struct BufferSection: View {
    @ObservedObject var model: SettingsModel
    @StateObject private var group = RadioGroup()

    var body: some View {
        let buffer = model.settings.buffer
        let router = model.steady?.router
        SettingsSection(title: "Buffer", busy: model.slow.contains(.buffer),
                        message: model.messages[.buffer],
                        dismiss: { model.dismissMessage(in: .buffer) }) {
            if case .frames(let count) = buffer {
                Label(Texts.buffer(frames: count), systemImage: "info.circle")
                    .fixedSize(horizontal: false, vertical: true)
            }
            ForEach(Array(BufferStep.allCases.enumerated()), id: \.element) { index, step in
                RadioRow(group: group, index: index, title: Texts.name(step), note: Texts.latency(step, router),
                         explanation: Texts.explanation(step),
                         selected: buffer == .step(step)) { model.choose(buffer: step) }
            }
            let known = router.map { !$0.stepLatencies.isEmpty } ?? false
            Explanation((known ? "The time is the whole latency with the present output. " : "")
                + "A change interrupts the sound for a moment.")
        }
    }
}

// ---- Without the daemon

private struct FailureView: View {
    let why: Connection

    private var hasLoginItems: Bool { ProcessInfo.processInfo.isOperatingSystemAtLeast(
        OperatingSystemVersion(majorVersion: 13, minorVersion: 0, patchVersion: 0)) }

    var body: some View {
        ScrollView {
            VStack(spacing: 14) {
                Image(systemName: "exclamationmark.triangle").font(.system(size: 40))
                    .foregroundColor(.orange).accessibilityHidden(true)
                Text(Texts.failureTitle(why)).font(.title2.weight(.semibold))
                    .multilineTextAlignment(.center).accessibilityAddTraits(.isHeader)
                VStack(alignment: .leading, spacing: 8) {
                    ForEach(Texts.failureAdvice(why, backgroundItems: hasLoginItems), id: \.self) {
                        Text($0).fixedSize(horizontal: false, vertical: true)
                    }
                }
                if why == .noService, hasLoginItems {
                    Button("Open Login Items Settings") {
                        NSWorkspace.shared.open(
                            URL(string: "x-apple.systempreferences:com.apple.LoginItems-Settings.extension")!)
                    }
                }
            }
            .frame(maxWidth: 420)
            .padding(30)
            .frame(maxWidth: .infinity)
        }
    }
}
