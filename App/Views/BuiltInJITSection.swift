import SwiftUI
import UniformTypeIdentifiers

/// The built-in JIT's part of the JIT screen: pairing once, then what the helper is doing.
struct BuiltInJITSection: View {
    @Environment(\.openURL) private var openURL
    private var builtIn: BuiltInJIT { .shared }
    private var pairing: OnDevicePairing { .shared }
    @State private var paired = PairingRecord.exists
    @State private var importing = false
    @State private var importError: String?
    @State private var confirmForget = false

    var body: some View {
        Section {
            if let reason = BuiltInJIT.unavailable {
                Label(reason, systemImage: "exclamationmark.triangle").font(.footnote)
            } else {
                status
                pairingRows
            }
        } header: { Text("Built-in JIT") } footer: {
            Text("Diorama's own helper attaches the debugger, without StikDebug. It needs LocalDevVPN (free, App Store) and one pairing with this device. The pairing is a key to this device: it stays in the Keychain. Changing the passcode ends it.")
        }
        .onChange(of: pairing.phase) { paired = PairingRecord.exists }
        .fileImporter(isPresented: $importing, allowedContentTypes: [.propertyList, .data]) { result in
            importError = nil
            do {
                let url = try result.get()
                let scoped = url.startAccessingSecurityScopedResource()
                defer { if scoped { url.stopAccessingSecurityScopedResource() } }
                try PairingRecord.store(Data(contentsOf: url))
            } catch { importError = error.localizedDescription }
            paired = PairingRecord.exists
        }
        .confirmationDialog("Forget the pairing?", isPresented: $confirmForget, titleVisibility: .visible) {
            Button("Forget", role: .destructive) { PairingRecord.forget(); paired = PairingRecord.exists }
        } message: { Text("Built-in JIT then needs a new pairing.") }
    }

    @ViewBuilder private var status: some View {
        switch builtIn.phase {
        case .idle: EmptyView()
        case .working(let step):
            // While the debugger is attached the helper's answer is still outstanding.
            if !JITMonitor.shared.debuggerAttached {
                HStack(spacing: 10) { ProgressView(); Text(step).font(.footnote) }
            }
        case .ended(let text): Text(text).font(.footnote).foregroundStyle(.secondary)
        case .failed(let text): Label(text, systemImage: "exclamationmark.triangle").font(.footnote)
        }
        if builtIn.needsLocalDevVPN {
            Button("LocalDevVPN in the App Store") { openURL(LocalDevVPN.appStore) }
        }
    }

    @ViewBuilder private var pairingRows: some View {
        LabeledContent("Paired with this device", value: paired ? "Yes" : "No")
        switch pairing.phase {
        case .waiting:
            VStack(alignment: .leading, spacing: 8) {
                HStack(spacing: 10) { ProgressView(); Text("Waiting for Settings…") }
                Text("Now open Settings, Privacy & Security, Developer Mode, and tap **Pair with \(OnDevicePairing.hostName)** at the bottom. The code arrives as a notification. Keep Wi-Fi on.")
                    .font(.footnote)
                if pairing.shortTime {
                    Text("iOS gives this copy only about 30 seconds in the background: go straight there.").font(.footnote).foregroundStyle(.orange)
                }
                if let note = pairing.note { Text(note).font(.footnote).foregroundStyle(.orange) }
            }
            Button("Cancel", role: .cancel) { pairing.cancel() }
        case .code(let code):
            LabeledContent("Code for Settings") { Text(code).font(.title.monospacedDigit().bold()) }
            Button("Cancel", role: .cancel) { pairing.cancel() }
        case .idle, .paired, .failed:
            if case .failed(let why) = pairing.phase { Label(why, systemImage: "exclamationmark.triangle").font(.footnote) }
            Button(paired ? "Pair again" : "Pair with this device") { pairing.start() }
            Button("Import a pairing file…") { importing = true }
            if let importError { Text(importError).font(.footnote).foregroundStyle(.orange) }
            if paired { Button("Forget the pairing", role: .destructive) { confirmForget = true } }
        }
    }
}
