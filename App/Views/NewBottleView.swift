import SwiftUI

struct NewBottleView: View {
    @Environment(BottleStore.self) private var store
    @Environment(\.dismiss) private var dismiss
    @State private var name = ""
    @State private var version: WindowsVersion = .win10

    private var trimmed: String { name.trimmingCharacters(in: .whitespaces) }
    private var nameTaken: Bool { store.bottles.contains { $0.name.caseInsensitiveCompare(trimmed) == .orderedSame } }

    var body: some View {
        NavigationStack {
            Form {
                Section {
                    TextField("Name", text: $name)
                    Picker("Windows version", selection: $version) {
                        ForEach(WindowsVersion.allCases) { Text($0.label).tag($0) }
                    }
                } footer: {
                    if nameTaken {
                        Text("There is already a bottle with this name.").foregroundStyle(.red)
                    } else {
                        Text("A bottle gets its own Windows C: drive and settings (about 50 MB).")
                    }
                }
            }
            .navigationTitle("New Bottle")
            .toolbar {
                ToolbarItem(placement: .cancellationAction) { Button("Cancel") { dismiss() } }
                ToolbarItem(placement: .confirmationAction) {
                    Button("Create") {
                        store.create(name: trimmed, version: version)
                        dismiss()
                    }
                    .disabled(trimmed.isEmpty || nameTaken)
                }
            }
        }
    }
}
