import SwiftUI

/// Pick one action: any PC key (grouped as on a keyboard), a mouse button or a controller
/// button. Searchable; one tap picks and closes.
struct KeyPickerView: View {
    var title = "Choose a key"
    var allowPad = true
    let onPick: (InputAction) -> Void
    @Environment(\.dismiss) private var dismiss
    @State private var search = ""

    private func matches(_ s: String) -> Bool { search.isEmpty || s.localizedCaseInsensitiveContains(search) }

    var body: some View {
        NavigationStack {
            List {
                let mouse = MouseButton.allCases.filter { matches($0.label) || matches($0.rawValue) }
                if !mouse.isEmpty {
                    Section("Mouse") {
                        ForEach(mouse, id: \.self) { b in row(.mouse(b), b.label, symbol: "computermouse") }
                    }
                }
                ForEach(PCKeyGroup.allCases, id: \.self) { group in
                    let keys = PCKeyTable.all.filter { $0.group == group && $0.sendable && (matches($0.label) || matches($0.id)) }
                    if !keys.isEmpty {
                        Section(group.title) {
                            if group == .letters || group == .digits || group == .function {
                                grid(keys)
                            } else {
                                ForEach(keys, id: \.id) { k in row(.key(PCKey(k.id)), k.label, detail: k.id) }
                            }
                        }
                    }
                }
                if allowPad {
                    let pads = PadButton.allCases.filter { matches($0.label) || matches($0.rawValue) }
                    if !pads.isEmpty {
                        Section("Controller (XInput)") {
                            ForEach(pads, id: \.self) { p in row(.pad(p), p.label, symbol: "gamecontroller") }
                        }
                    }
                }
            }
            .searchable(text: $search, placement: .navigationBarDrawer(displayMode: .always), prompt: "Key, button, F5, Ctrl…")
            .navigationTitle(title)
            .navigationBarTitleDisplayMode(.inline)
            .toolbar { ToolbarItem(placement: .cancellationAction) { Button("Cancel") { dismiss() } } }
        }
    }

    private func row(_ a: InputAction, _ label: String, detail: String? = nil, symbol: String? = nil) -> some View {
        Button {
            onPick(a)
            dismiss()
        } label: {
            HStack {
                if let symbol { Image(systemName: symbol).foregroundStyle(.secondary).frame(width: 24) }
                Text(label)
                Spacer()
                if let detail, detail != label { Text(detail).font(.caption).foregroundStyle(.secondary) }
            }
            .contentShape(Rectangle())
        }
        .foregroundStyle(.primary)
    }

    private func grid(_ keys: [PCKeyInfo]) -> some View {
        LazyVGrid(columns: Array(repeating: GridItem(.flexible(), spacing: 6), count: 6), spacing: 6) {
            ForEach(keys, id: \.id) { k in
                Button {
                    onPick(.key(PCKey(k.id)))
                    dismiss()
                } label: {
                    Text(k.label).font(.body.weight(.medium)).frame(maxWidth: .infinity, minHeight: 44)
                        .background(Color(.tertiarySystemFill), in: RoundedRectangle(cornerRadius: 8))
                }
                .buttonStyle(.plain)
                .accessibilityLabel(k.id)
            }
        }
        .padding(.vertical, 4)
    }
}

/// A row of action chips with add / remove (the keys of a button, a direction).
struct ActionListEditor: View {
    @Binding var actions: [InputAction]
    var allowPad = true
    var max = 8
    @State private var picking = false

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            FlowLayout(spacing: 6) {
                ForEach(Array(actions.enumerated()), id: \.offset) { i, a in
                    HStack(spacing: 4) {
                        Text(a.label).font(.callout.weight(.medium))
                        Button {
                            actions.remove(at: i)
                        } label: { Image(systemName: "xmark.circle.fill").foregroundStyle(.secondary) }
                        .buttonStyle(.plain)
                        .accessibilityLabel("Remove \(a.label)")
                    }
                    .padding(.horizontal, 10).padding(.vertical, 6)
                    .background(Color.accentColor.opacity(0.18), in: Capsule())
                }
                if actions.count < max {
                    Button {
                        picking = true
                    } label: {
                        Label(actions.isEmpty ? "Add key" : "Add", systemImage: "plus")
                            .font(.callout.weight(.medium))
                            .padding(.horizontal, 10).padding(.vertical, 6)
                            .background(Color(.tertiarySystemFill), in: Capsule())
                    }
                    .buttonStyle(.plain)
                }
            }
            if actions.count > 1 {
                Text("Pressed together, in this order; released in reverse.").font(.caption).foregroundStyle(.secondary)
            }
        }
        .sheet(isPresented: $picking) {
            KeyPickerView(allowPad: allowPad) { a in if !actions.contains(a) { actions.append(a) } }
        }
    }
}

/// Wraps its children onto as many lines as needed.
struct FlowLayout: Layout {
    var spacing: CGFloat = 6

    func sizeThatFits(proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) -> CGSize {
        let width = proposal.width ?? 320
        var x: CGFloat = 0, y: CGFloat = 0, line: CGFloat = 0, maxX: CGFloat = 0
        for s in subviews {
            let size = s.sizeThatFits(.unspecified)
            if x > 0, x + size.width > width { x = 0; y += line + spacing; line = 0 }
            x += size.width + spacing
            maxX = max(maxX, x)
            line = max(line, size.height)
        }
        return CGSize(width: min(maxX, width), height: y + line)
    }

    func placeSubviews(in bounds: CGRect, proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) {
        var x = bounds.minX, y = bounds.minY, line: CGFloat = 0
        for s in subviews {
            let size = s.sizeThatFits(.unspecified)
            if x > bounds.minX, x + size.width > bounds.maxX { x = bounds.minX; y += line + spacing; line = 0 }
            s.place(at: CGPoint(x: x, y: y), proposal: ProposedViewSize(size))
            x += size.width + spacing
            line = max(line, size.height)
        }
    }
}
