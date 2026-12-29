// SPDX-License-Identifier: BSL-1.0
import AppKit
import SwiftUI
import UniformTypeIdentifiers

/// The tab "Speakers": the HRTF, and all that belongs to it.
struct SpeakersSection: View {
    @ObservedObject var model: SettingsModel
    @State private var removing: String?

    var body: some View {
        let binaural = model.settings.rendering == .binaural
        // The button below can be refused too, and what it changes is in another tab.
        let messages: SettingsModel.Section = !binaural && model.messages[.rendering] != nil ? .rendering : .speakers
        SettingsSection(title: "HRTF and its speakers", busy: model.slow.contains(.speakers) || model.importing,
                        message: model.messages[messages],
                        dismiss: { model.dismissMessage(in: messages) }) {
            if !binaural {
                HStack(alignment: .firstTextBaseline) {
                    Label("Plain stereo is played, which uses none of this.", systemImage: "info.circle")
                        .fixedSize(horizontal: false, vertical: true)
                    Spacer(minLength: 12)
                    Button("Use Binaural") { model.choose(rendering: .binaural) }
                }
                Divider()
            }
            Group {
                hrtf
                Divider()
                // With the HRTF this changes as a whole, so that a movement or a typed number does not go on with
                // the values of another one.
                HRTFValuesView(model: model, hrtf: model.selectedHRTF, angles: model.settings.angles,
                               room: model.settings.room).id(model.selectedHRTF)
            }
            .disabled(!binaural)
            .opacity(binaural ? 1 : 0.45)
        }
        .alert("Remove “\(removing ?? "")”?", isPresented: Binding(
            get: { removing != nil }, set: { if !$0 { removing = nil } }), presenting: removing) { name in
                Button("Remove", role: .destructive) { Task { await model.removeHRTF(name) } }
                Button("Cancel", role: .cancel) {}
            } message: { _ in
                Text("Its angles and its room go too, and the included HRTF is used instead. "
                    + "The SOFA file it was imported from is not changed.")
            }
    }

    private var hrtf: some View {
        let rows = model.hrtfRows
        let current = rows.first { $0.id == model.selectedHRTF }
        return VStack(alignment: .leading, spacing: 6) {
            HStack {
                Text("HRTF").accessibilityHidden(true)
                Picker("HRTF", selection: Binding(get: { model.selectedHRTF }, set: { model.choose(hrtf: $0) })) {
                    ForEach(rows) { Text($0.title).lineLimit(1).truncationMode(.middle).tag($0.id) }
                }
                .labelsHidden()
                .frame(maxWidth: 300, alignment: .leading)
                .help(current?.title ?? "")
                Spacer(minLength: 4)
                Menu {
                    Button("Import…", action: chooseFile).disabled(model.importing)
                    Button("Remove…") { removing = current?.id }
                        .disabled(current?.removable != true || model.importing)
                } label: {
                    // The label of the menu was seen to be lost at times (macOS 27). Then that of the picture counts.
                    Image(systemName: "ellipsis.circle").accessibilityLabel("Import or remove an HRTF")
                }
                .menuStyle(.borderlessButton)
                .menuIndicator(.hidden)
                .fixedSize()
                .help("Import or remove an HRTF")
                .accessibilityLabel("Import or remove an HRTF")
            }
            Explanation("How a head and its ears change sound from each direction. Each HRTF keeps its own "
                + "angles and room.")
        }
    }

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

/// The angles and the room of one HRTF, which it names in every change.
private struct HRTFValuesView: View {
    @ObservedObject var model: SettingsModel
    let hrtf: String
    let angles: Angles
    let room: Double
    @State private var active: SpeakerPair?
    @State private var resets = 0

    var body: some View {
        HStack(alignment: .center, spacing: 16) {
            SpeakersView(model: model, hrtf: hrtf, angles: angles, active: $active)
                .frame(minWidth: 200, maxWidth: 300)
                .frame(maxWidth: .infinity)
            numbers
        }
        Divider()
        amount
    }

    private var numbers: some View {
        VStack(alignment: .leading, spacing: 10) {
            ForEach(SpeakerPair.allCases, id: \.self, content: number)
            Button("Reset") {
                resets += 1
                model.resetAngles(of: hrtf)
            }
            .disabled(angles == Angles())
            .help("Set the three angles back to their defaults")
            .accessibilityLabel("Reset speaker angles")
        }
        .fixedSize()
    }

    private func number(_ pair: SpeakerPair) -> some View {
        let degrees = angles[pair], range = pair.range
        return VStack(alignment: .leading, spacing: 2) {
            Text(Texts.name(pair)).foregroundColor(pair == active ? .accentColor : .primary)
                .accessibilityHidden(true)
            HStack(spacing: 3) {
                NumberField(title: "Degrees", label: Texts.angle(pair) + " in degrees", value: degrees, width: 50,
                            resets: resets, enter: { model.setAngle(pair, text: $0, of: hrtf) },
                            isLeft: { model.tab != .speakers || model.selectedHRTF != hrtf })
                Text("°").accessibilityHidden(true)
                Stepper(Texts.angle(pair),
                        onIncrement: degrees < range.upperBound ? { model.stepAngle(pair, 1, of: hrtf) } : nil,
                        onDecrement: degrees > range.lowerBound ? { model.stepAngle(pair, -1, of: hrtf) } : nil)
                    .labelsHidden()
                    // The speaker itself can be adjusted there.
                    .accessibilityHidden(true)
            }
            Text("\(Int(range.lowerBound)) to \(Int(range.upperBound))°").font(.caption).foregroundColor(.secondary)
        }
    }

    private var amount: some View {
        let percent = Int((room * 100).rounded())
        return HStack(spacing: 12) {
            Text("Room").accessibilityHidden(true)
            // Not as the slider's own labels: to VoiceOver those are buttons.
            end("None")
            Slider(value: Binding(get: { room }, set: { model.setRoom($0, of: hrtf) }), in: 0...1) { Text("Room") }
                .labelsHidden()
                .accessibilityValue("\(percent) percent")
                .help("How much of a room is heard. It moves the sound out of the head.")
            end("Full")
            Text("\(percent) %").monospacedDigit().frame(width: 48, alignment: .trailing).accessibilityHidden(true)
        }
    }

    private func end(_ text: String) -> some View {
        Text(text).font(.callout).foregroundColor(.secondary).accessibilityHidden(true)
    }
}
