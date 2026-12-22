import SwiftUI
import UniformTypeIdentifiers

/// Named touch-control profiles: choose, create, duplicate, rename (in the builder), delete,
/// import and export as JSON (Files / share sheet), pick the default and the profile of the
/// program that is running.
struct InputProfilesView: View {
    @Environment(InputSystem.self) private var input
    @State private var editing: InputProfile?
    @State private var importing = false
    @State private var message: String?
    @State private var deleting: InputProfile?

    var body: some View {
        List {
            if let key = input.programKey {
                Section {
                    Picker("Profile for \(input.programTitle ?? "this program")", selection: Binding(
                        get: { input.assignments[key] },
                        set: { id in
                            input.assign(id, toProgram: key)
                            if let id { input.activeProfileID = id }
                        })) {
                        Text("Default").tag(UUID?.none)
                        ForEach(input.profiles) { Text($0.name).tag(UUID?.some($0.id)) }
                    }
                } footer: { Text("Chosen automatically every time this program starts.") }
            }
            Section("Profiles") {
                ForEach(input.profiles) { p in row(p) }
            }
            Section {
                Button { newProfile() } label: { Label("New profile", systemImage: "plus") }
                Button { importing = true } label: { Label("Import from Files…", systemImage: "square.and.arrow.down") }
            } footer: {
                Text("Profiles are JSON files (format in the Diorama notes, docs/m4/input.md): export one to share it or to edit it on a computer.")
            }
        }
        .navigationTitle("Touch controls")
        .fullScreenCover(item: $editing) { p in InputBuilderView(profile: p) }
        .fileImporter(isPresented: $importing, allowedContentTypes: [.json]) { result in
            switch result {
            case .success(let url):
                let scoped = url.startAccessingSecurityScopedResource()
                defer { if scoped { url.stopAccessingSecurityScopedResource() } }
                do {
                    let data = try Data(contentsOf: url)
                    let (p, notes) = try input.importProfile(data)
                    message = "Imported \"\(p.name)\"." + (notes.isEmpty ? "" : "\nRepaired: " + notes.joined(separator: "; "))
                } catch let e as ProfileError {
                    message = e.description
                } catch {
                    message = "Couldn't read the file: \(error.localizedDescription)"
                }
            case .failure(let e):
                message = e.localizedDescription
            }
        }
        .alert("Import", isPresented: Binding(get: { message != nil }, set: { if !$0 { message = nil } })) {
            Button("OK") { message = nil }
        } message: { Text(message ?? "") }
        .confirmationDialog("Delete \(deleting?.name ?? "")?", isPresented: Binding(get: { deleting != nil }, set: { if !$0 { deleting = nil } }),
                            titleVisibility: .visible) {
            Button("Delete", role: .destructive) { if let d = deleting { input.delete(d) }; deleting = nil }
        }
    }

    private func row(_ p: InputProfile) -> some View {
        HStack(spacing: 12) {
            Button {
                // in a run: the profile on screen now; otherwise the default for programs without one
                if WineSession.shared.isRunning { input.activeProfileID = p.id } else { input.defaultProfileID = p.id }
            } label: {
                Image(systemName: selected(p) ? "checkmark.circle.fill" : "circle")
                    .font(.title3)
                    .foregroundStyle(selected(p) ? Color.accentColor : Color.secondary)
            }
            .buttonStyle(.plain)
            .accessibilityLabel(selected(p) ? "Selected" : "Select")
            VStack(alignment: .leading, spacing: 2) {
                Text(p.name).font(.body.weight(.medium))
                Text(summary(p)).font(.caption).foregroundStyle(.secondary)
            }
            Spacer()
            Button { editing = p } label: { Image(systemName: "slider.horizontal.3").font(.title3) }
                .buttonStyle(.borderless)
                .accessibilityLabel("Edit \(p.name)")
        }
        .contentShape(Rectangle())
        .contextMenu {
            Button { editing = p } label: { Label("Edit", systemImage: "pencil") }
            Button { duplicate(p) } label: { Label("Duplicate", systemImage: "plus.square.on.square") }
            Button { input.defaultProfileID = p.id } label: { Label("Use by default", systemImage: "star") }
            ShareLink(item: ExportedProfile(profile: p), preview: SharePreview(p.name)) {
                Label("Export…", systemImage: "square.and.arrow.up")
            }
            if p.builtin == nil {
                Button(role: .destructive) { deleting = p } label: { Label("Delete", systemImage: "trash") }
            }
        }
        .swipeActions {
            if p.builtin == nil { Button(role: .destructive) { deleting = p } label: { Label("Delete", systemImage: "trash") } }
            Button { duplicate(p) } label: { Label("Duplicate", systemImage: "plus.square.on.square") }.tint(.blue)
        }
    }

    private func selected(_ p: InputProfile) -> Bool {
        if WineSession.shared.isRunning { return input.activeProfileID == p.id }
        return (input.defaultProfileID ?? BuiltinProfiles.ids["mouse-only"]) == p.id
    }

    private func summary(_ p: InputProfile) -> String {
        var parts = ["\(p.controls.count) control\(p.controls.count == 1 ? "" : "s")"]
        if p.builtin != nil { parts.append("built in") }
        if input.defaultProfileID == p.id { parts.append("default") }
        if p.usesGamepad { parts.append("controller \(p.padSlot + 1)") }
        return parts.joined(separator: " · ")
    }

    private func newProfile() {
        var p = InputProfile(name: "New profile")
        p.controls = [.joystick(JoystickConfig(), x: 0.17, y: 0.72), .button([.key(PCKey("Space"))], x: 0.88, y: 0.78, size: 70)]
        input.save(p)
        editing = p
    }

    private func duplicate(_ p: InputProfile) {
        var c = p
        c.id = UUID()
        c.builtin = nil
        c.name = p.name + " copy"
        input.save(c)
    }
}

/// A profile as a .json file for the share sheet.
struct ExportedProfile: Transferable {
    let profile: InputProfile

    static var transferRepresentation: some TransferRepresentation {
        FileRepresentation(exportedContentType: .json) { item in
            let safe = item.profile.name.replacingOccurrences(of: "/", with: "-").replacingOccurrences(of: ":", with: "-")
            let url = FileManager.default.temporaryDirectory.appendingPathComponent("\(safe).winios-profile.json")
            try ProfileCodec.encode(item.profile).write(to: url, options: .atomic)
            return SentTransferredFile(url)
        }
    }
}
