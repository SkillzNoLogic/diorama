import Foundation

/// What is known about one run of a program in a bottle. Written before Wine starts
/// (`last-run.json` in the bottle folder), because the run ends with the app's process:
/// the outcome is worked out at the next app start from the events file next to it.
struct RunRecord: Codable, Identifiable, Hashable {
    enum Outcome: String, Codable {
        case exited               // exit() ran: the Windows program ended
        case exitedWithError      // exit() ran, and the log ends with a Wine error
        case crashed              // Windows ended the process abnormally (seen: status in `detail`)
        case endedByUser          // "End session" on the desktop
        case appClosed            // iOS told the app it was being terminated (swiped away)
        case killedInBackground   // gone while in the background, no notice
        case stopped              // gone while in front, no notice: crash, or killed by iOS
        case launchFailed         // Wine never started; the app kept running
    }

    var id = UUID()
    var bottleID: UUID
    var bottleName: String
    var programName: String
    /// Windows path, e.g. `C:\Programs\npp\notepad++.exe`.
    var programPath: String
    var arguments: [String] = []
    var startedAt = Date()
    /// File name in the bottle's `logs` folder (absolute paths change with every install).
    var logFile: String?
    var screen = "fit"
    /// A debugger was attached at launch (JIT); otherwise signed code + interpreter.
    var jit = false
    var pid: Int32 = 0

    // Filled in when the run is over.
    var outcome: Outcome?
    var endedAt: Date?
    var detail: String?
    /// The user has been shown the outcome (stops the app from opening this bottle at start).
    var seen = false

    var isResolved: Bool { outcome != nil }
    var duration: TimeInterval? { endedAt.map { max(0, $0.timeIntervalSince(startedAt)) } }

    static func load(from url: URL) -> RunRecord? {
        guard let data = try? Data(contentsOf: url) else { return nil }
        let dec = JSONDecoder()
        dec.dateDecodingStrategy = .millisecondsSince1970
        return try? dec.decode(RunRecord.self, from: data)
    }

    func save(to url: URL) throws {
        let enc = JSONEncoder()
        enc.outputFormatting = [.prettyPrinted, .sortedKeys]
        enc.dateEncodingStrategy = .millisecondsSince1970
        try enc.encode(self).write(to: url, options: .atomic)
    }

    /// One line for the bottle screen.
    var outcomeTitle: String {
        switch outcome {
        case nil: "Running"
        case .exited: "Ended normally"
        case .exitedWithError: "Ended with an error"
        case .crashed: "Crashed"
        case .endedByUser: "Ended by you"
        case .appClosed: "Diorama was closed"
        case .killedInBackground: "Closed by iOS in the background"
        case .stopped: "Stopped unexpectedly"
        case .launchFailed: "Couldn't start"
        }
    }

    var outcomeExplanation: String {
        switch outcome {
        case nil: "The program is running in this session."
        case .exited: "The Windows program exited."
        case .exitedWithError: "The Windows program exited after Wine reported an error."
        case .crashed: "Windows stopped the program because of an error the program didn't handle."
        case .endedByUser: "You ended the session from the desktop."
        case .appClosed: "Diorama was closed while the program was running."
        case .killedInBackground: "iOS ended Diorama while it was in the background. Windows programs only run while Diorama is in front."
        case .stopped: "Diorama stopped while the program was in front: a crash, or iOS ended it (usually for memory)."
        case .launchFailed: "Wine didn't start."
        }
    }

    var succeeded: Bool { outcome == .exited || outcome == .endedByUser }
}

/// Line in the events file: `<name> <unix seconds>[ <text>]`. Appended with single write()
/// calls so a line is whole or absent, also when it comes from an atexit handler.
struct RunEvent: Equatable {
    enum Name: String {
        case start, launched, alive, background, foreground, terminate, exit
        case memoryWarning = "memory-warning"
        case userEnd = "user-end"
        case launchFailed = "launch-failed"
    }
    var name: Name
    var time: Date
    var text = ""

    var line: String {
        let t = String(format: "%.3f", time.timeIntervalSince1970)
        let clean = text.replacingOccurrences(of: "\n", with: " ")
        return clean.isEmpty ? "\(name.rawValue) \(t)\n" : "\(name.rawValue) \(t) \(clean)\n"
    }

    /// Unknown names and cut-off lines are dropped.
    static func parse(_ text: String) -> [RunEvent] {
        text.split(separator: "\n").compactMap { line in
            let parts = line.split(separator: " ", maxSplits: 2, omittingEmptySubsequences: false)
            guard parts.count >= 2, let name = Name(rawValue: String(parts[0])), let t = Double(parts[1]) else { return nil }
            return RunEvent(name: name, time: Date(timeIntervalSince1970: t), text: parts.count > 2 ? String(parts[2]) : "")
        }
    }
}

/// What happens when the Windows program closes. Wine ends by calling exit(); the app can
/// stay up to say "<program> closed" (runs started in the UI) or end with it at once (runs
/// started by launch arguments: the Mac scripts wait for the process to go).
enum EndScreenPolicy {
    /// Launch argument that makes a scripted run behave like one started in the UI.
    static let stayArgument = "-run-stay"

    static func staysUp(requested: Bool, launchArguments: [String]) -> Bool {
        requested || launchArguments.contains(stayArgument)
    }

    /// The end screen's title: "closed" when the program ended by itself, "stopped" when
    /// Windows ended it (a crash).
    static func title(programName: String?, crashed: Bool = false) -> String {
        let name = programName?.trimmingCharacters(in: .whitespaces) ?? ""
        return (name.isEmpty ? "The Windows program" : name) + (crashed ? " stopped" : " closed")
    }
}

/// An abnormal end of the Windows process: its NTSTATUS in words (the launcher reports it,
/// wi_wine_ended_abnormally).
enum ProgramCrash {
    /// `0xc0000005`.
    static func code(_ status: UInt32) -> String { String(format: "0x%08x", status) }

    /// One sentence for a person.
    static func reason(status: UInt32) -> String {
        switch status {
        case 0xC000_0005: "It tried to use memory it does not own (access violation)."
        case 0xC000_00FD: "It ran out of stack space (stack overflow)."
        case 0xC000_0094: "It divided by zero."
        case 0xC000_001D: "It ran an instruction this processor doesn't have (illegal instruction)."
        case 0xC000_0409: "The program ended itself after detecting a fault."
        case 0x4000_0015, 3: "The program called abort."
        default: "Windows error \(code(status))."
        }
    }

    /// What the last-run record keeps: the reason, the code, and Wine's own error line if
    /// the log has one.
    static func detail(status: UInt32, logErrorLine: String?) -> String {
        let known = !reason(status: status).hasPrefix("Windows error")
        let first = known ? "\(reason(status: status)) (\(code(status)))" : reason(status: status)
        return [first, logErrorLine].compactMap { $0 }.filter { !$0.isEmpty }.joined(separator: "\n")
    }

    /// Text of the `exit` event of an abnormal end, and back.
    static func eventText(status: UInt32) -> String { "abnormal \(code(status))" }

    static func status(fromEventText text: String) -> UInt32? {
        let parts = text.split(separator: " ")
        guard parts.count == 2, parts[0] == "abnormal", parts[1].hasPrefix("0x") else { return nil }
        return UInt32(parts[1].dropFirst(2), radix: 16)
    }
}

enum RunResolver {
    /// Lines that mean Wine or the program gave up. The last match in the log tail is shown.
    static let errorSignatures = ["Unhandled exception", "Unhandled page fault", "unimplemented function",
                                  "err:module:import_dll", "err:module:loader_init", "wine: failed", "wine: could not",
                                  "wine: cannot", "wine: Bad EXE", "Bad EXE format"]

    static func errorLine(inLogTail tail: String) -> String? {
        tail.split(separator: "\n").last { line in errorSignatures.contains { line.contains($0) } }
            .map { String($0.prefix(300)) }
    }

    /// Works out how a run ended from what it managed to write down. `events` are in file
    /// order. Pure: the caller reads the files.
    static func resolve(_ record: RunRecord, events: [RunEvent], logTail: String) -> RunRecord {
        var r = record
        guard r.outcome == nil else { return r }
        let last = events.map(\.time).max() ?? r.startedAt
        r.endedAt = max(last, r.startedAt)

        func has(_ name: RunEvent.Name) -> Bool { events.contains { $0.name == name } }
        if let failure = events.last(where: { $0.name == .launchFailed }) {
            r.outcome = .launchFailed
            r.detail = failure.text.isEmpty ? nil : failure.text
        } else if has(.userEnd) {
            r.outcome = .endedByUser
        } else if let status = events.lazy.filter({ $0.name == .exit }).compactMap({ ProgramCrash.status(fromEventText: $0.text) }).last {
            r.outcome = .crashed
            r.detail = ProgramCrash.detail(status: status, logErrorLine: errorLine(inLogTail: logTail))
        } else if has(.exit) {
            if let line = errorLine(inLogTail: logTail) {
                r.outcome = .exitedWithError
                r.detail = line
            } else {
                r.outcome = .exited
            }
        } else if has(.terminate) {
            r.outcome = .appClosed
        } else if events.last(where: { $0.name == .background || $0.name == .foreground })?.name == .background {
            r.outcome = .killedInBackground
        } else {
            r.outcome = .stopped
            if let line = errorLine(inLogTail: logTail) {
                r.detail = line
            } else if let warning = events.last(where: { $0.name == .memoryWarning }),
                      last.timeIntervalSince(warning.time) < 30 {
                r.detail = "iOS reported low memory shortly before."
            }
        }
        return r
    }

    /// The last `maxBytes` of a file as text, starting at a line boundary.
    static func tail(of url: URL, maxBytes: Int = 16 * 1024) -> String {
        guard let handle = try? FileHandle(forReadingFrom: url) else { return "" }
        defer { try? handle.close() }
        let size = (try? handle.seekToEnd()) ?? 0
        let start = size > UInt64(maxBytes) ? size - UInt64(maxBytes) : 0
        try? handle.seek(toOffset: start)
        guard let data = try? handle.readToEnd() else { return "" }
        var text = String(decoding: data, as: UTF8.self)
        if start > 0, let newline = text.firstIndex(of: "\n") { text = String(text[text.index(after: newline)...]) }
        return text
    }

    static func lastLines(_ text: String, count: Int) -> String {
        text.split(separator: "\n", omittingEmptySubsequences: false).suffix(count + 1)
            .joined(separator: "\n").trimmingCharacters(in: .newlines)
    }

    static func formatDuration(_ seconds: TimeInterval) -> String {
        let s = Int(seconds.rounded())
        if s < 60 { return "\(s) s" }
        if s < 3600 { return "\(s / 60) min \(s % 60) s" }
        return "\(s / 3600) h \(s % 3600 / 60) min"
    }
}
