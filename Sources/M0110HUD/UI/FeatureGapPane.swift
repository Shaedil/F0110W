import SwiftUI

/// A feature this build does not have yet, shown as a note instead of fake controls.
struct FeatureGapPane: View {
    let note: String

    var body: some View {
        Panel {
            HStack(spacing: 7) {
                Image(systemName: "exclamationmark.triangle.fill")
                    .font(.system(size: 11))
                    .foregroundStyle(Theme.warn)
                Text(note)
                    .font(Theme.sectionTitle)
                    .foregroundStyle(Theme.text)
            }
            .frame(maxWidth: .infinity, alignment: .leading)
        }
        .frame(maxWidth: 620, alignment: .leading)
    }
}

extension FeatureGapPane {
    static let gestures = FeatureGapPane(note: "Not implemented yet")
}
