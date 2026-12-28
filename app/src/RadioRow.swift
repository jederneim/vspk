// SPDX-License-Identifier: BSL-1.0
import AppKit
import SwiftUI

/// Connects the radio buttons of one question, so that the arrow keys go from one to the next as in a
/// native group. SwiftUI's own group takes one line of plain text for each choice.
@MainActor
final class RadioGroup: ObservableObject {
    fileprivate struct Member { weak var button: NSButton? }
    fileprivate var members: [Int: Member] = [:]

    fileprivate func move(from index: Int, by step: Int) {
        guard let next = members[index + step]?.button, next.isEnabled else { return }
        next.window?.makeFirstResponder(next)
        next.performClick(nil)
    }
}

/// A choice: the radio button, its name, something short on the right, and an explanation.
struct RadioRow: View {
    let group: RadioGroup
    let index: Int
    let title: String
    var note = ""
    var explanation = ""
    let selected: Bool
    let choose: () -> Void

    var body: some View {
        HStack(alignment: .firstTextBaseline, spacing: 6) {
            RadioButton(group: group, index: index, label: note.isEmpty ? title : "\(title), \(note)",
                        help: explanation, selected: selected, choose: choose)
                .frame(width: 18, height: 16)
                .alignmentGuide(.firstTextBaseline) { $0[VerticalAlignment.center] + 4.5 }
            VStack(alignment: .leading, spacing: 2) {
                HStack(alignment: .firstTextBaseline) {
                    Text(title).fixedSize(horizontal: false, vertical: true)
                    Spacer(minLength: 12)
                    if !note.isEmpty { Text(note).foregroundColor(.secondary).fixedSize() }
                }
                if !explanation.isEmpty { Explanation(explanation) }
            }
            .contentShape(Rectangle())
            .onTapGesture(perform: choose)
            // The button says it all.
            .accessibilityHidden(true)
        }
    }
}

private struct RadioButton: NSViewRepresentable {
    let group: RadioGroup
    let index: Int
    let label: String
    let help: String
    let selected: Bool
    let choose: () -> Void

    final class Button: NSButton {
        var choose: () -> Void = {}
        var move: (Int) -> Void = { _ in }

        @objc func chosen() { choose() }

        override func keyDown(with event: NSEvent) {
            switch event.specialKey {
            case .upArrow, .leftArrow: move(-1)
            case .downArrow, .rightArrow: move(1)
            default: super.keyDown(with: event)
            }
        }
    }

    func makeNSView(context: Context) -> Button {
        let button = Button()
        button.setButtonType(.radio)
        button.title = ""
        button.imagePosition = .imageOnly
        button.target = button
        button.action = #selector(Button.chosen)
        return button
    }

    func updateNSView(_ button: Button, context: Context) {
        let group = group, index = index, choose = choose, selected = selected
        button.choose = { [weak button] in
            // A click has already turned it on. If the choice is refused at once, it must not stay on.
            choose()
            if !selected { button?.state = .off }
        }
        button.move = { group.move(from: index, by: $0) }
        button.state = selected ? .on : .off
        button.isEnabled = context.environment.isEnabled
        button.setAccessibilityLabel(label)
        button.setAccessibilityHelp(help)
        group.members[index] = RadioGroup.Member(button: button)
    }
}

/// Small print.
struct Explanation: View {
    let text: String
    init(_ text: String) { self.text = text }

    var body: some View {
        Text(text).font(.callout).foregroundColor(.secondary)
            .fixedSize(horizontal: false, vertical: true)
    }
}
