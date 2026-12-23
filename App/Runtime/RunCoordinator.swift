import Foundation
import UIKit

/// How a bottle program is started. One place for the Run button and for the -run-bottle
/// launch arguments (RunHook), so both go through the same checks and the same launcher.
struct RunOptions {
    /// nil: the arguments saved with the program.
    var arguments: [String]?
    /// nil: the bottle's screen setting.
    var screen: ScreenMode?
    /// nil: `RunStarter.defaultWinedebug`.
    var winedebug: String?
    var jitMode: wi_wine_jit_mode = WI_WINE_JIT_ATTACHED
    var jitReserveMB = 8
    var serverDebug: Int32 = 0
    /// 0: automatic (`WineSession.displayPlan`).
    var scale: Double = 0
    var dpi = 0
    /// A second name (hard link) for the run's log, e.g. Documents/wine.log for the Mac scripts.
    var mirrorLogTo: URL?
    /// Show the end screen when the program closes (WineLaunchRequest.stayAfterEnd). The
    /// -run-bottle launch arguments turn it off.
    var stayAfterEnd = true
    /// nil: the program's own Box64 settings (WinProgram.box64Settings).
    var box64Settings: String?
}

@MainActor
enum RunStarter {
    /// Setting "Let the debugger go" (JIT screen), off by default.
    nonisolated static let jitPoolKey = "jitPool"

    /// Wine's default classes (err, fixme) plus one line per loaded DLL: small, and the
    /// first thing needed when a program doesn't start.
    nonisolated static let defaultWinedebug = "+loaddll"

    /// Why the program can't be started right now, or nil.
    static func obstacle(for program: WinProgram) -> String? {
        let session = WineSession.shared, jit = JITMonitor.shared
        jit.refresh()
        guard Runtime.isInstalled else {
            return "This build has no Wine runtime bundled (scripts/stage-all.sh)."
        }
        if session.isRunning {
            let next = wi_wine_slot_count() > 1 ? "close it first, then start this one." : "end it first (the menu on the desktop), then open Diorama again."
            return "\(session.request?.title ?? "A Windows program") is running. Diorama runs one Windows program at a time: \(next)"
        }
        guard session.canStart else {
            return "A Windows program already ran in this session. Close Diorama (swipe it away in the app switcher) and open it again to run another one."
        }
        if let pe = program.pe,
           case .blocked(let why) = Runtime.runnability(of: pe, relativePath: program.relativePath, jitAttached: jit.debuggerAttached) {
            return why
        }
        // Without a debugger Wine starts in its no-JIT mode (signed code + x86 interpreter),
        // which needs the signed code in the bundle.
        guard jit.debuggerAttached || Runtime.hasSignedCode else {
            return "JIT isn't enabled. Open StikDebug (or your JIT enabler), enable JIT for Diorama, then try again."
        }
        return nil
    }

    /// Starts `program` of `bottle`: desktop cover, prefix check, Wine. Returns an error
    /// message if it can't even begin; later failures show on the desktop screen and in the
    /// bottle's last-run record.
    @discardableResult
    static func start(_ program: WinProgram, in bottle: Bottle, options: RunOptions = RunOptions()) -> String? {
        let store = BottleStore.shared, session = WineSession.shared, jit = JITMonitor.shared
        if let obstacle = obstacle(for: program) { return obstacle }
        let layout = store.layout(for: bottle)
        let exe = layout.unixPath(forRelative: program.relativePath)
        // The prefix may not exist yet (first run): only check the file when it can be there.
        // Wine's own programs come from the bundle; the bottle may only have a stand-in file.
        let wineOwn = IncludedProgram.isWineOwn(relativePath: program.relativePath, bundleHas: Runtime.bundleHasWindowsProgram)
        if !wineOwn, layout.prefixIsReady, !FileManager.default.fileExists(atPath: exe.path) {
            return "\(program.windowsPath) is no longer in this bottle."
        }
        let arguments = options.arguments ?? ArgumentSplitter.split(program.arguments ?? "")
        let screen = options.screen ?? bottle.screen
        let log = store.newLogURL(for: bottle)
        // The file exists from now on, so a mirror name can point at it and "share log"
        // works even if Wine never opens it.
        FileManager.default.createFile(atPath: log.path, contents: Data())
        if let mirror = options.mirrorLogTo {
            try? FileManager.default.removeItem(at: mirror)
            if link(log.path, mirror.path) != 0 { NSLog("WiniOS: can't link %@: %s", mirror.path, strerror(errno)) }
        }

        var record = RunRecord(bottleID: bottle.id, bottleName: bottle.name, programName: program.name,
                               programPath: program.windowsPath)
        record.arguments = arguments
        record.logFile = log.lastPathComponent
        record.screen = screen.text
        record.jit = jit.debuggerAttached || wi_wine_jit_pool_ready()
        record.pid = getpid()

        var request = WineLaunchRequest(prefix: layout.prefix.path, program: program.windowsPath)
        request.arguments = arguments
        request.winedebug = options.winedebug ?? defaultWinedebug
        request.logPath = log.path
        request.jitMode = options.jitMode
        // Off unless switched on (JIT screen): the memory for it counts as used from the start.
        wi_wine_set_jit_pool(UserDefaults.standard.bool(forKey: Self.jitPoolKey), 0)
        request.jitReserveMB = options.jitReserveMB
        request.serverDebug = options.serverDebug
        // An included program with a display of its own (Minesweeper) gets it unless the
        // caller asked for one.
        let display = IncludedProgram.display(forRelativePath: program.relativePath, scale: options.scale, dpi: options.dpi)
        request.scale = display.scale
        request.dpi = display.dpi
        request.preparePrefix = true
        // An accessory starts on C:\ rather than in system32 (its Open dialog begins there).
        request.workingDirectory = wineOwn ? layout.driveC.path : exe.deletingLastPathComponent().path
        request.screen = screen
        request.record = record
        request.title = program.name
        // The bottle as it is now (the version can have been changed since `bottle` was read).
        request.windowsVersion = (store.bottle(withID: bottle.id) ?? bottle).windowsVersion
        request.stayAfterEnd = options.stayAfterEnd
        request.box64Settings = options.box64Settings ?? program.box64Settings
        request.otherPrograms = bottle.programs.filter { $0.id != program.id }.map { ($0.relativePath, $0.box64Settings) }
        session.begin(request)
        return nil
    }
}

/// Makes the bottle's "Windows version" real: Wine reads it from `"Version"` under
/// HKEY_CURRENT_USER\Software\Wine, which is a line in the prefix's user.reg.
enum WindowsVersionSetting {
    /// Called on the launch thread once the prefix is ready and before Wine starts. Returns
    /// the line for the diagnostic log.
    static func apply(_ version: WindowsVersion, prefix: String) -> String {
        let name = version.wineName ?? version.rawValue
        let url = URL(fileURLWithPath: prefix).appendingPathComponent("user.reg")
        // Latin-1 maps every byte to one character and back, so whatever the file holds
        // survives; what is compared and written here is ASCII.
        guard let data = try? Data(contentsOf: url), let text = String(data: data, encoding: .isoLatin1) else {
            return "run: Windows version \(name) not written: no user.reg in the prefix"
        }
        let change = WineRegistryText.setWineVersion(in: text, to: version.wineName, now: Int(Date().timeIntervalSince1970))
        let new: String, done: String
        switch change {
        case .unchanged: return "run: Windows version \(name) already set"
        case .written(let t): (new, done) = (t, "written to user.reg")
        case .removed(let t): (new, done) = (t, "default (value removed)")
        }
        do {
            guard let out = new.data(using: .isoLatin1) else { throw CocoaError(.fileWriteInapplicableStringEncoding) }
            try out.write(to: url, options: .atomic)        // a temporary file, then a rename
            return "run: Windows version \(name) \(done)"
        } catch {
            return "run: Windows version \(name) not written: \(error.localizedDescription)"
        }
    }
}

/// File descriptor of the current run's events file. Global and lock-free because the exit
/// handler below runs on whatever thread calls exit() (a Wine thread, normally).
nonisolated(unsafe) private var runEventsFD: Int32 = -1

private func appendRunEvent(_ name: RunEvent.Name, _ text: String = "") {
    guard runEventsFD >= 0 else { return }
    let line = RunEvent(name: name, time: Date(), text: text).line
    _ = line.withCString { write(runEventsFD, $0, strlen($0)) }
}

/// Whether the app stays up when the program closes. Global and unlocked for the same reason.
nonisolated(unsafe) private var staysUpAfterEnd = false

/// The launcher's "ended" callback (wi_wine.h): runs on the Wine thread that called exit(),
/// inside exit(), when the Windows process ended normally. true keeps the app alive (that
/// thread never returns). Nothing here may wait or touch the UI.
private func wineProgramEnded() -> Bool {
    var status: UInt32 = 0
    let crashed = wi_wine_ended_abnormally(&status)
    // A crash is noted with its status whether the app stays or not (no exit handler runs
    // after one), so the record says what happened instead of "stopped unexpectedly".
    if crashed { appendRunEvent(.exit, ProgramCrash.eventText(status: status)) }
    guard staysUpAfterEnd else { return false }      // as before: the process ends, RunTracker's exit handler notes a normal end
    // The exit handlers after this one never run when the app stays: note the end here, so
    // the run counts as finished even if the app is swiped away from the end screen.
    if !crashed { appendRunEvent(.exit) }
    DispatchQueue.main.async {
        MainActor.assumeIsolated { WineSession.shared.programEnded(crashStatus: crashed ? status : nil) }
    }
    return true
}

/// The launcher's session callback (wi_wine.h; several slots): the program and the processes it
/// started have ended. Background thread, the app is not exiting.
private func wineSessionOver(_ result: UnsafePointer<wi_wine_session_result>?) {
    guard var r = result?.pointee else { return }
    let detail = withUnsafeBytes(of: &r.detail) { String(decoding: $0.prefix(while: { $0 != 0 }), as: UTF8.self) }
    let status: UInt32? = r.abnormal ? r.ntstatus : nil
    appendRunEvent(.exit, status.map(ProgramCrash.eventText) ?? "")
    let over = WineSession.SessionResult(canLaunch: r.can_launch, crashStatus: status, exitCode: r.exit_code,
                                         processes: r.processes, detail: detail)
    guard staysUpAfterEnd else {        // a scripted run: the Mac waits for the app to go
        DiagnosticReport.log("run: \(detail)")
        exit(0)
    }
    DispatchQueue.main.async { MainActor.assumeIsolated { WineSession.shared.sessionFinished(over) } }
}

/// What the app does when the Windows program closes (EndScreenPolicy says which).
enum EndOfProgram {
    /// Before Wine starts, on the launch thread.
    static func install(stay: Bool) {
        staysUpAfterEnd = stay
        wi_wine_set_ended_callback(wineProgramEnded)
        wi_wine_set_session_callback(wineSessionOver)
    }

    /// Before an exit() of the app's own (End Session): that must end the app.
    static func disarm() {
        staysUpAfterEnd = false
        wi_wine_set_ended_callback(nil)
    }
}

/// Keeps the last-run record of the bottle whose program runs in this process: writes it
/// before Wine starts, notes what happens to the app while it runs, and at the next app
/// start works out how the run ended (RunResolver).
@MainActor
enum RunTracker {
    private(set) static var current: RunRecord?
    private static var heartbeat: Timer?
    private static var observers: [NSObjectProtocol] = []
    private static var exitHandlerInstalled = false

    /// Call once at app start, before any run: closes the books on the previous process.
    static func resolvePreviousRuns() {
        let store = BottleStore.shared
        for (id, record) in store.lastRuns where !record.isResolved && record.id != current?.id {
            let layout = store.layout(forID: id)
            let events = RunEvent.parse((try? String(contentsOf: layout.lastRunEvents, encoding: .utf8)) ?? "")
            let tail = store.logURL(for: record).map { RunResolver.tail(of: $0, maxBytes: 32 * 1024) } ?? ""
            store.setLastRun(RunResolver.resolve(record, events: events, logTail: tail))
        }
    }

    static func begin(_ record: RunRecord) {
        let store = BottleStore.shared
        var record = record
        record.startedAt = Date()
        record.pid = getpid()
        current = record
        store.setLastRun(record)

        let events = store.layout(forID: record.bottleID).lastRunEvents
        if runEventsFD >= 0 { close(runEventsFD) }
        runEventsFD = open(events.path, O_WRONLY | O_CREAT | O_TRUNC | O_APPEND | O_CLOEXEC, 0o644)
        appendRunEvent(.start, record.programPath)
        if !exitHandlerInstalled {
            exitHandlerInstalled = true
            // The Windows program's end is the process's exit(): this is the only notice.
            atexit { appendRunEvent(.exit) }
        }
        startWatching()
    }

    static func launched() { appendRunEvent(.launched) }

    /// Wine didn't start; the app lives on, so the record can be completed right away.
    static func launchFailed(_ message: String) {
        let store = BottleStore.shared
        appendRunEvent(.launchFailed, message)
        stopWatching()
        guard var record = current else { return }
        record.outcome = .launchFailed
        record.endedAt = Date()
        record.detail = message
        record.seen = true          // the desktop screen has just shown it
        store.setLastRun(record)
        current = nil
        if runEventsFD >= 0 { close(runEventsFD); runEventsFD = -1 }
    }

    /// The program closed and the app stays up (the end screen): the record is completed now
    /// instead of at the next app start. Returns it; nil for a run without a record.
    @discardableResult
    static func programEnded() -> RunRecord? {
        stopWatching()
        guard let record = current else { return nil }
        let store = BottleStore.shared
        let layout = store.layout(forID: record.bottleID)
        var events = RunEvent.parse((try? String(contentsOf: layout.lastRunEvents, encoding: .utf8)) ?? "")
        if !events.contains(where: { $0.name == .exit }) { events.append(RunEvent(name: .exit, time: Date(), text: "")) }
        let tail = store.logURL(for: record).map { RunResolver.tail(of: $0, maxBytes: 32 * 1024) } ?? ""
        var resolved = RunResolver.resolve(record, events: events, logTail: tail)
        // The end screen says that it closed or why it stopped; a Wine error behind a normal
        // exit is worth showing again at the next start.
        resolved.seen = resolved.outcome != .exitedWithError
        store.setLastRun(resolved)
        current = nil
        if runEventsFD >= 0 { close(runEventsFD); runEventsFD = -1 }
        return resolved
    }

    /// "End session": written before exit() so the next start knows it was on purpose.
    static func userEnded() {
        appendRunEvent(.userEnd)
        // A line in the Wine log too (the launcher's own exit line follows it).
        let path = String(cString: wi_wine_log_path())
        if !path.isEmpty, let handle = FileHandle(forWritingAtPath: path) {
            _ = try? handle.seekToEnd()
            try? handle.write(contentsOf: Data("[winios] session ended by the user from the desktop menu\n".utf8))
            try? handle.close()
        }
    }

    private static func startWatching() {
        stopWatching()
        let timer = Timer(timeInterval: 5, repeats: true) { _ in appendRunEvent(.alive) }
        RunLoop.main.add(timer, forMode: .common)
        heartbeat = timer
        let center = NotificationCenter.default
        func watch(_ name: Notification.Name, _ event: RunEvent.Name) {
            observers.append(center.addObserver(forName: name, object: nil, queue: .main) { _ in appendRunEvent(event) })
        }
        watch(UIApplication.didEnterBackgroundNotification, .background)
        watch(UIApplication.willEnterForegroundNotification, .foreground)
        watch(UIApplication.willTerminateNotification, .terminate)
        watch(UIApplication.didReceiveMemoryWarningNotification, .memoryWarning)
    }

    private static func stopWatching() {
        heartbeat?.invalidate()
        heartbeat = nil
        observers.forEach(NotificationCenter.default.removeObserver)
        observers = []
    }
}
