// SPDX-License-Identifier: BSL-1.0
import SwiftUI

struct LicensesView: View {
    let licenses: [License]
    @State private var selected: String?

    static let minimum = CGSize(width: 560, height: 320)
    static let ideal = CGSize(width: 820, height: 560)

    init(licenses: [License]) {
        self.licenses = licenses
        _selected = State(initialValue: licenses.first?.id)
    }

    var body: some View {
        HSplitView {
            List(licenses, selection: $selected) { license in
                VStack(alignment: .leading, spacing: 2) {
                    Text(license.title)
                    if !license.part.isEmpty { Explanation(license.part) }
                }
                .padding(.vertical, 4)
                .accessibilityElement(children: .combine)
            }
            .frame(minWidth: 180, idealWidth: 230, maxWidth: 320)
            .accessibilityLabel("Parts")
            Group {
                if let license = licenses.first(where: { $0.id == selected }) {
                    ScrollView([.vertical, .horizontal]) {
                        Text(license.text).font(.system(size: 11, design: .monospaced))
                            .textSelection(.enabled).fixedSize().padding(16)
                            .frame(maxWidth: .infinity, alignment: .leading)
                    }
                    .background(Color(nsColor: .textBackgroundColor))
                    .id(license.id)  // a new text begins at its top
                } else {
                    Text(licenses.isEmpty ? "The license texts are missing from this copy of the app."
                        : "Choose a part on the left.")
                        .foregroundColor(.secondary)
                }
            }
            .frame(minWidth: 340, maxWidth: .infinity, maxHeight: .infinity)
        }
        .frame(minWidth: Self.minimum.width, minHeight: Self.minimum.height)
    }
}
