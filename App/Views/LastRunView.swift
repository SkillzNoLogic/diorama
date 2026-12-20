import SwiftUI
import UIKit

/// "What happened to the last run": a Windows program's end is the end of the app's
/// process, so this is where the user finds out, the next time the app opens.
struct LastRunSection: View {
    @Environment(BottleStore.self) private var store
    let bottle: Bottle
    let record: RunRecord
    @State private var tail = ""

    private var logURL: URL? { store.logURL(for: record) }

    var body: some View {
        Section("Last run") {
            HStack(alignment: .top, spacing: 12) {
                Image(systemName: icon).font(.title2).foregroundStyle(color)
                VStack(alignment: .leading, spacing: 3) {
                    Text(record.programName).font(.headline)
                    Text(record.outcomeTitle).foregroundStyle(color)
                    Text(facts).font(.caption).foregroundStyle(.secondary)
                }
            }
            .task(id: record.id) {
                store.markLastRunSeen(bottle)
                guard let logURL else { tail = ""; return }
                tail = await Task.detached {
                    RunResolver.lastLines(RunResolver.tail(of: logURL, maxBytes: 6 * 1024), count: 14)
                }.value
            }
            Text(record.outcomeExplanation).font(.footnote).foregroundStyle(.secondary)
            if let detail = record.detail {
                Text(verbatim: detail).font(.caption.monospaced()).lineLimit(6).textSelection(.enabled)
            }
            if !tail.isEmpty {
                VStack(alignment: .leading, spacing: 4) {
                    Text("End of the log").font(.caption).foregroundStyle(.secondary)
                    Text(verbatim: tail).font(.system(size: 9.5, design: .monospaced)).lineLimit(14)
                        .frame(maxWidth: .infinity, alignment: .leading)
                }
            }
            if let logURL {
                NavigationLink { LogView(url: logURL, title: record.programName) } label: {
                    Label("Full Log", systemImage: "doc.text.magnifyingglass")
                }
                ShareLink(item: logURL) { Label("Share Log", systemImage: "square.and.arrow.up") }
            }
        }
    }

    private var icon: String {
        switch record.outcome {
        case nil: "play.circle"
        case .exited, .endedByUser: "checkmark.circle"
        case .appClosed, .killedInBackground: "moon.zzz"
        case .exitedWithError, .crashed, .stopped, .launchFailed: "exclamationmark.triangle"
        }
    }

    private var color: Color {
        switch record.outcome {
        case nil: .accentColor
        case .exited, .endedByUser: .green
        case .appClosed, .killedInBackground: .secondary
        case .exitedWithError, .crashed, .stopped, .launchFailed: .orange
        }
    }

    private var facts: String {
        var parts = [record.startedAt.formatted(date: .abbreviated, time: .shortened)]
        if let duration = record.duration, record.outcome != .launchFailed {
            parts.append("ran \(RunResolver.formatDuration(duration))")
        }
        // C:\windows\system32\notepad.exe -> windows/system32/notepad.exe (the form isWineOwn takes)
        let relative = record.programPath.dropFirst(3).replacingOccurrences(of: "\\", with: "/")
        if record.programPath.count > 3,
           IncludedProgram.isWineOwn(relativePath: relative, bundleHas: Runtime.bundleHasWindowsProgram) {
            parts.append("native code")
        } else {
            parts.append(record.jit ? "JIT" : "no JIT (interpreter)")
        }
        if record.screen != "fit" { parts.append(record.screen) }
        return parts.joined(separator: " · ")
    }
}

/// A Wine log. Logs can be many megabytes: the end is what matters, so that is what loads
/// first; "Load All" gets the rest.
struct LogView: View {
    let url: URL
    let title: String
    @State private var text = ""
    @State private var truncated = false
    @State private var loading = true
    static let initialBytes = 300 * 1024

    var body: some View {
        LogTextView(text: text)
            .ignoresSafeArea(edges: .bottom)
            .overlay { if loading { ProgressView() } }
            .navigationTitle(title)
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItemGroup(placement: .topBarTrailing) {
                    if truncated { Button("Load All") { load(all: true) } }
                    ShareLink(item: url) { Label("Share", systemImage: "square.and.arrow.up") }
                }
            }
            .task { load(all: false) }
    }

    private func load(all: Bool) {
        loading = true
        let url = url
        let limit = all ? Int.max : Self.initialBytes
        Task {
            let (body, cut) = await Task.detached { () -> (String, Bool) in
                let size = ((try? FileManager.default.attributesOfItem(atPath: url.path))?[.size] as? NSNumber)?.intValue ?? 0
                var body = RunResolver.tail(of: url, maxBytes: limit)
                let cut = size > limit
                if cut {
                    let hidden = ByteCountFormatter.string(fromByteCount: Int64(size - limit), countStyle: .file)
                    body = "[… the first \(hidden) are not shown: Load All …]\n" + body
                }
                return (body.isEmpty ? "(the log is empty)" : body, cut)
            }.value
            text = body
            truncated = cut
            loading = false
        }
    }
}

/// UITextView: SwiftUI's Text lays out a multi-megabyte string far too slowly.
private struct LogTextView: UIViewRepresentable {
    let text: String

    func makeUIView(context: Context) -> UITextView {
        let view = UITextView()
        view.isEditable = false
        view.font = .monospacedSystemFont(ofSize: 10, weight: .regular)
        view.alwaysBounceVertical = true
        view.textContainerInset = UIEdgeInsets(top: 8, left: 6, bottom: 8, right: 6)
        view.layoutManager.allowsNonContiguousLayout = true
        return view
    }

    func updateUIView(_ view: UITextView, context: Context) {
        guard view.text != text else { return }
        view.text = text
        // Logs are read from the end.
        DispatchQueue.main.async {
            let end = view.text.utf16.count
            if end > 0 { view.scrollRangeToVisible(NSRange(location: end - 1, length: 1)) }
        }
    }
}

/// Every log the bottle still has (BottleStore keeps the newest dozen).
struct LogListView: View {
    @Environment(BottleStore.self) private var store
    let bottle: Bottle

    var body: some View {
        let logs = store.logFiles(for: bottle)
        List {
            if logs.isEmpty {
                Text("No logs yet. Every run of a program writes one.").foregroundStyle(.secondary)
            }
            ForEach(logs, id: \.self) { url in
                NavigationLink { LogView(url: url, title: url.deletingPathExtension().lastPathComponent) } label: {
                    VStack(alignment: .leading) {
                        Text(url.deletingPathExtension().lastPathComponent).font(.body.monospaced())
                        Text(size(of: url)).font(.caption).foregroundStyle(.secondary)
                    }
                }
            }
        }
        .navigationTitle("Logs")
        .navigationBarTitleDisplayMode(.inline)
    }

    private func size(of url: URL) -> String {
        let bytes = ((try? FileManager.default.attributesOfItem(atPath: url.path))?[.size] as? NSNumber)?.int64Value ?? 0
        return ByteCountFormatter.string(fromByteCount: bytes, countStyle: .file)
    }
}
