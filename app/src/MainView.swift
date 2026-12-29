// SPDX-License-Identifier: BSL-1.0
import AppKit
import SwiftUI
import UniformTypeIdentifiers

struct MainView: View {
    @ObservedObject var model: SettingsModel

    static let minimum = CGSize(width: 440, height: 360)
    static let ideal = CGSize(width: 580, height: 620)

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
                if let state = model.state { StateView(state: state) }
                tabs
            }
            .padding(EdgeInsets(top: 16, leading: 20, bottom: 12, trailing: 20))
            .frame(maxWidth: 680)
            Divider()
            ScrollView {
                VStack(alignment: .leading, spacing: 20) {
                    switch model.tab {
                    case .output:
                        OutputSection(model: model)
                        SettingsSection(title: "Levels") { MetersView(levels: model.levels) }
                    case .rendering: RenderingSection(model: model)
                    case .mode: ModeSection(model: model)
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
            ForEach(SettingsModel.Section.allCases, id: \.self) { tab in
                // A message can come when another tab is shown already.
                Text(Texts.name(tab) + (model.messages[tab] != nil && tab != model.tab ? " ⚠︎" : "")).tag(tab)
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
                    ProgressView(value: Double(Self.part(levels.shown[channel])))
                        .accessibilityLabel("Level, \(name.long)")
                        .accessibilityValue(Texts.level(levels.shown[channel]))
                        .accessibilityAddTraits(.updatesFrequently)
                }
            }
            ZStack(alignment: .topTrailing) {
                ForEach(Self.marks, id: \.self) { mark in
                    Text(mark == 0 ? "0 dB" : "\(mark)").font(.caption2.monospacedDigit())
                        .foregroundColor(.secondary)
                        .offset(y: Self.height * (1 - Self.part(Double(mark))) - 6)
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
                .frame(height: Self.height * Self.part(decibels))
        }
        .frame(maxWidth: 36)
        .frame(height: Self.height)
    }

    private static func part(_ decibels: Double) -> CGFloat {
        CGFloat(min(max(1 - decibels / LevelsModel.floor, 0), 1))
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

// ---- Rendering

private struct RenderingSection: View {
    @ObservedObject var model: SettingsModel
    @StateObject private var group = RadioGroup()
    @State private var removing: String?

    var body: some View {
        let settings = model.settings
        SettingsSection(title: "How the channels are played", busy: model.slow.contains(.rendering) || model.importing,
                        message: model.messages[.rendering],
                        dismiss: { model.dismissMessage(in: .rendering) }) {
            ForEach(Array(Rendering.allCases.enumerated()), id: \.element) { index, rendering in
                RadioRow(group: group, index: index, title: Texts.name(rendering),
                         explanation: Texts.explanation(rendering),
                         selected: settings.rendering == rendering) { model.choose(rendering: rendering) }
            }
            if let used = model.otherRenderingUsed {
                Label("At the moment, \(Texts.name(used).lowercased()) is played instead.",
                      systemImage: "info.circle")
                    .fixedSize(horizontal: false, vertical: true)
            }
            if settings.rendering == .binaural {
                Divider()
                hrtf
                Divider()
                // With the HRTF these change as a whole, so that a movement or a typed number does not go on
                // with the values of another one.
                let shown = model.selectedHRTF
                room(settings.room, of: shown).id(shown)
                Divider()
                AnglesView(model: model, hrtf: shown, angles: settings.angles).id(shown)
            }
        }
        .alert("Remove “\(removing ?? "")”?", isPresented: Binding(
            get: { removing != nil }, set: { if !$0 { removing = nil } }), presenting: removing) { name in
                Button("Remove", role: .destructive) { Task { await model.removeHRTF(name) } }
                Button("Cancel", role: .cancel) {}
            } message: { _ in
                Text("The SOFA file it was imported from is not changed.")
            }
    }

    private var hrtf: some View {
        let rows = model.hrtfRows
        let current = rows.first { $0.id == model.selectedHRTF }
        return VStack(alignment: .leading, spacing: 8) {
            HStack {
                Text("HRTF")
                Spacer(minLength: 12)
                Picker("HRTF", selection: Binding(get: { model.selectedHRTF },
                                                  set: { model.choose(hrtf: $0) })) {
                    ForEach(rows) { Text($0.title).lineLimit(1).truncationMode(.middle).tag($0.id) }
                }
                .labelsHidden()
                .frame(maxWidth: 300, alignment: .trailing)
                .help(current?.title ?? "")
            }
            HStack(alignment: .firstTextBaseline) {
                Explanation("How a head and its ears change sound from each direction. If front and rear are "
                    + "hard to tell apart, another one may suit you better.")
                Spacer(minLength: 12)
                Button("Import…", action: chooseFile).disabled(model.importing)
                    .help("Import an HRTF from a SOFA file")
                    .accessibilityLabel("Import HRTF")
                Button("Remove…") { removing = current?.id }
                    .disabled(current?.removable != true || model.importing)
                    .accessibilityLabel("Remove HRTF")
            }
        }
    }

    private func room(_ amount: Double, of hrtf: String) -> some View {
        HStack(spacing: 12) {
            Text("Room")
                .accessibilityHidden(true)
            // Not as the slider's own labels: to VoiceOver those are buttons.
            end("None")
            Slider(value: Binding(get: { amount }, set: { model.setRoom($0, of: hrtf) }), in: 0...1) { Text("Room") }
            .labelsHidden()
            .accessibilityValue("\(percent(amount)) percent")
            .help("How much of a room is heard. It moves the sound out of the head.")
            end("Full")
            Text("\(percent(amount)) %").monospacedDigit().frame(width: 48, alignment: .trailing)
                .accessibilityHidden(true)
        }
    }

    private func end(_ text: String) -> some View {
        Text(text).font(.callout).foregroundColor(.secondary).accessibilityHidden(true)
    }

    private func percent(_ amount: Double) -> Int { Int((amount * 100).rounded()) }

    private func chooseFile() {
        let panel = NSOpenPanel()
        panel.message = "Choose a SOFA file with free-field HRIRs (SimpleFreeFieldHRIR)."
        panel.prompt = "Import"
        panel.allowedContentTypes = [UTType(filenameExtension: "sofa") ?? .data]
        present(panel) { urls in
            if let file = urls.first { Task { await model.importHRTF(from: file) } }
        }
    }
}

private struct AnglesView: View {
    @ObservedObject var model: SettingsModel
    let hrtf: String
    let angles: Angles
    @State private var resets = 0

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack {
                Text("Speaker angles").accessibilityAddTraits(.isHeader)
                Spacer(minLength: 12)
                Button("Reset") {
                    resets += 1
                    model.resetAngles(of: hrtf)
                }
                .disabled(angles == Angles())
                .help("Set the three angles back to their defaults")
                .accessibilityLabel("Reset speaker angles")
            }
            ForEach(SpeakerPair.allCases, id: \.self, content: row)
            Explanation("Degrees from straight ahead, to the left and to the right alike. What sounds best differs "
                + "from person to person.")
        }
    }

    private func row(_ pair: SpeakerPair) -> some View {
        let degrees = angles[pair]
        let label = "Angle of the \(Texts.name(pair).lowercased()) speakers"
        return HStack(spacing: 12) {
            Text(Texts.name(pair)).frame(width: 40, alignment: .leading).accessibilityHidden(true)
            Slider(value: Binding(get: { degrees }, set: { model.setAngle(pair, $0, of: hrtf) }), in: pair.range) {
                Text(label)
            }
            .labelsHidden()
            .accessibilityValue("\(NumberText.text(degrees)) degrees")
            // By itself it moves by a tenth of the range.
            .accessibilityAdjustableAction { model.setAngle(pair, degrees + ($0 == .increment ? 1 : -1), of: hrtf) }
            .help("\(Int(pair.range.lowerBound)) to \(Int(pair.range.upperBound)) degrees")
            HStack(spacing: 3) {
                NumberField(title: "Degrees", label: label + " in degrees", value: degrees, width: 56,
                            resets: resets, enter: { model.setAngle(pair, text: $0, of: hrtf) },
                            isLeft: { model.tab != .rendering || model.settings.rendering != .binaural
                                || model.selectedHRTF != hrtf })
                Text("°").accessibilityHidden(true)
            }
        }
    }
}

/// As a sheet of the window it belongs to.
@MainActor
private func present(_ panel: NSOpenPanel, _ chosen: @escaping ([URL]) -> Void) {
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
                        isLeft: { model.tab != .mode })
            Stepper("Seconds", value: Binding(get: { seconds }, set: { model.setHold(NumberText.text($0)) }),
                    in: 0...86400, step: 1)
                .labelsHidden()
            Text("seconds after the last sound").lineLimit(2)
            Spacer(minLength: 0)
        }
    }
}

/// A number that counts when it is entered, with return or by leaving the field.
private struct NumberField: View {
    let title: String
    let label: String
    let value: Double
    let width: CGFloat
    /// A change of this throws away what has been typed.
    var resets = 0
    /// False if the text is not taken.
    let enter: (String) -> Bool
    /// Whether the user has gone elsewhere when the field disappears. What was typed counts then.
    let isLeft: () -> Bool
    // Only while it differs from the value, so that a refused change needs nothing to jump back.
    @State private var typed: String?
    @FocusState private var editing: Bool

    var body: some View {
        TextField(title, text: Binding(get: { typed ?? NumberText.text(value) }, set: { typed = $0 }))
            .multilineTextAlignment(.trailing)
            .frame(width: width)
            .focused($editing)
            .onSubmit(commit)
            .accessibilityLabel(label)
            .onChange(of: value) { _ in typed = nil }
            .onChange(of: resets) { _ in typed = nil }
            .onChange(of: editing) { if !$0 { commit() } }
            .onDisappear { if isLeft() { commit() } }
    }

    private func commit() {
        guard let text = typed else { return }
        typed = nil
        // Left empty, it goes back without a message. "5.0" becomes "5".
        if !text.isEmpty, text != NumberText.text(value) { _ = enter(text) }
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
