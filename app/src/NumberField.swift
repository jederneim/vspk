// SPDX-License-Identifier: BSL-1.0
import SwiftUI

/// A number that counts when it is entered, with return or by leaving the field.
struct NumberField: View {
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
