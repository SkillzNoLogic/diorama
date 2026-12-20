import SwiftUI

struct NewBottleView: View {
    @Environment(BottleStore.self) private var store
    @Environment(\.dismiss) private var dismiss
    @State private var name = ""
    @State private var version: WindowsVersion = .win10

    var body: some View {
        NavigationStack {
            Form {
                TextField("Name", text: $name)
                Picker("Windows version", selection: $version) {
                    ForEach(WindowsVersion.allCases) { Text($0.label).tag($0) }
                }
            }
            .navigationTitle("New Bottle")
            .toolbar {
                ToolbarItem(placement: .cancellationAction) { Button("Cancel") { dismiss() } }
                ToolbarItem(placement: .confirmationAction) {
                    Button("Create") {
                        store.create(name: name.trimmingCharacters(in: .whitespaces), version: version)
                        dismiss()
                    }
                    .disabled(name.trimmingCharacters(in: .whitespaces).isEmpty)
                }
            }
        }
    }
}
