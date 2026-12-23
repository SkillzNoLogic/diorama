import Foundation
import Observation
import UIKit

/// Swift face of the C host bridge: is a debugger attached (= JIT), and the in-app checks.
@Observable
@MainActor
final class JITMonitor {
    static let shared = JITMonitor()

    /// A debugger is attached right now (P_TRACED). This is what JIT needs: on this
    /// device every executable page has to be prepared by an attached debugger.
    private(set) var debuggerAttached = false
    /// The debugger has left, but the memory it prepared still gives x64 programs JIT (wi_wine_jit_pool_ready).
    private(set) var poolReady = false
    var available: Bool { debuggerAttached || poolReady }
    /// A debugger attached at some point (CS_DEBUGGED). Stays set after it leaves.
    private(set) var wasDebugged = false
    private(set) var codesignFlags: UInt32 = 0
    var jitTest: String? { jitTestOutcome?.message }
    private(set) var jitTestOutcome: JITTestOutcome?
    private(set) var jitTestRunning = false
    private(set) var stikDebugNote: String?

    @ObservationIgnored private var pollTimer: Timer?
    @ObservationIgnored private var backgroundTask = UIBackgroundTaskIdentifier.invalid
    @ObservationIgnored private var stikDebugAsked: Date?

    private init() {
        refresh()
        // Covers what the poll timer can't: the app was suspended, or the debugger left.
        NotificationCenter.default.addObserver(forName: UIApplication.didBecomeActiveNotification,
                                               object: nil, queue: .main) { [weak self] _ in
            MainActor.assumeIsolated { self?.refresh() }
        }
    }

    /// Reads the state, and keeps reading it once a second until a debugger is attached:
    /// StikDebug attaches a second or two after the launch, or while the app is in the
    /// background, and nothing tells the app when that happens.
    func refresh() {
        let flags = wi_codesign_flags()
        let attached = wi_jit_debugger_attached()
        // Assign only on change: every assignment redraws the views that read the value.
        if flags != codesignFlags { codesignFlags = flags }
        if wi_process_is_debugged() != wasDebugged { wasDebugged.toggle() }
        if attached != debuggerAttached { debuggerAttached = attached }
        let pool = !attached && wi_wine_jit_pool_ready()
        if pool != poolReady { poolReady = pool }
        if attached {
            pollTimer?.invalidate()
            pollTimer = nil
            if let asked = stikDebugAsked {
                stikDebugNote = String(format: "Attached %.0f s after asking StikDebug.", Date().timeIntervalSince(asked))
                stikDebugAsked = nil
            }
            endBackgroundTask()
        } else if pollTimer == nil {
            pollTimer = Timer.scheduledTimer(withTimeInterval: 1, repeats: true) { [weak self] _ in
                MainActor.assumeIsolated { self?.refresh() }
            }
        }
    }

    /// Asks for JIT the way chosen on the JIT screen.
    func requestJIT() {
        refresh()
        switch JITMethod.current {
        case .stikDebug: requestJITFromStikDebug()
        case .builtIn: BuiltInJIT.shared.enable()
        }
    }

    // MARK: StikDebug

    /// `stikdebug://enable-jit?...`: asks StikDebug (on the device) to attach to this
    /// process and run its stock universal.js script, which serves wi_jit's brk #0xf00d
    /// requests (docs/m2/jit-protocol.md section 1.2).
    nonisolated static var stikDebugURL: URL? {
        var c = URLComponents()
        c.scheme = "stikdebug"
        c.host = "enable-jit"
        c.queryItems = [
            URLQueryItem(name: "bundle-id", value: Bundle.main.bundleIdentifier),
            URLQueryItem(name: "pid", value: String(getpid())),
            // StikDebug only runs scripts on TXM devices; every iPhone on iOS 27 has TXM.
            URLQueryItem(name: "script-name", value: "universal.js"),
        ]
        return c.url
    }

    /// Opens the StikDebug link from inside the app. Two things make this work better than
    /// starting StikDebug from outside: the pid in the link is this process, and a
    /// background task keeps the app running (not frozen) for the half minute or so that
    /// StikDebug is in front, so there is a live process to attach to. The poll timer then
    /// sees the debugger; coming back to WiniOS is not needed for the attach itself.
    func requestJITFromStikDebug() {
        refresh()
        guard !debuggerAttached else { stikDebugNote = "A debugger is already attached."; return }
        guard let url = Self.stikDebugURL else { return }
        let app = UIApplication.shared
        endBackgroundTask()
        backgroundTask = app.beginBackgroundTask(withName: "Wait for StikDebug") { [weak self] in
            MainActor.assumeIsolated { self?.endBackgroundTask() }
        }
        stikDebugAsked = Date()
        stikDebugNote = "Asked StikDebug. Confirm there, then come back."
        app.open(url, options: [:]) { [weak self] opened in
            MainActor.assumeIsolated {
                guard let self, !opened else { return }
                self.stikDebugNote = "Couldn't open StikDebug (stikdebug:// link). Is it installed?"
                self.stikDebugAsked = nil
                self.endBackgroundTask()
            }
        }
    }

    private func endBackgroundTask() {
        guard backgroundTask != .invalid else { return }
        UIApplication.shared.endBackgroundTask(backgroundTask)
        backgroundTask = .invalid
    }

    /// Everything the setup check looks at, measured now. Reading the observed properties
    /// makes the views that show it follow them.
    func setupFacts() -> SetupFacts {
        _ = (debuggerAttached, wasDebugged)
        return InstallCheck.facts(jitTest: jitTestOutcome, helper: JITMethod.current == .builtIn ? BuiltInJIT.facts : nil)
    }

    // MARK: JIT test

    /// The safe JIT test (wi_diag.h): never executes anything unless wi_jit has a debugger
    /// attached and a primed pool. Result in `jitTest` and in Documents/selftest.txt.
    func runJITTest() {
        guard !jitTestRunning else { return }
        refresh()
        jitTestRunning = true
        jitTestOutcome = nil
        Thread.detachNewThread {
            let outcome = DiagnosticReport.jitTest()
            DispatchQueue.main.async {
                MainActor.assumeIsolated {
                    self.jitTestOutcome = outcome
                    self.jitTestRunning = false
                    self.refresh()
                }
            }
        }
    }
}

enum Runtime {
    static var isInstalled: Bool { wi_wine_runtime_present() }
    /// The bundle has Wine's own code as signed pages: programs can start without a debugger.
    static var hasSignedCode: Bool { wi_wine_signed_code_present() }
    /// The bundle has Wine Mono (.NET programs, docs/m4/dotnet.md; wi_wine.c links it into
    /// every bottle as C:\windows\mono\mono-2.0).
    static let hasDotNet: Bool = {
        let dir = Bundle.main.bundlePath + "/wine/share/wine/mono"
        let names = (try? FileManager.default.contentsOfDirectory(atPath: dir)) ?? []
        return names.contains { $0.hasPrefix("wine-mono-")
            && FileManager.default.fileExists(atPath: dir + "/" + $0 + "/bin/libmono-2.0-x86_64.dll") }
    }()

    /// The bundle has Wine's module `file` (lowercase, e.g. "winemine.exe") as ARM64 code.
    static func bundleHasWindowsProgram(_ file: String) -> Bool {
        !file.isEmpty && !file.contains("/")
            && FileManager.default.fileExists(atPath: Bundle.main.bundlePath + "/" + IncludedProgram.bundleFolder + "/" + file)
    }

    /// Whether a program can start right now. The one place that knows about Wine's own
    /// programs, which run without JIT although they are ARM64.
    static func runnability(of pe: PEInfo, relativePath: String, jitAttached: Bool) -> Runnability {
        pe.runnability(jitAttached: jitAttached, signedCode: hasSignedCode,
                       wineOwn: IncludedProgram.isWineOwn(relativePath: relativePath, bundleHas: bundleHasWindowsProgram),
                       dotNet: hasDotNet)
    }

    /// The included programs this bundle has, ready to run (the bottle page's "Included
    /// programs"). The PE header comes from the bundle's file, so a bottle whose Windows
    /// files aren't set up yet lists them too. Read once: the bundle doesn't change.
    static let includedPrograms: [WinProgram] = IncludedProgram.available(bundleHas: bundleHasWindowsProgram).map { entry in
        let url = URL(fileURLWithPath: Bundle.main.bundlePath).appendingPathComponent(IncludedProgram.bundleFolder)
            .appendingPathComponent(entry.file)
        return WinProgram(name: entry.name, relativePath: entry.relativePath, pe: try? PEInfo.read(from: url))
    }

    static func includedProgram(atRelativePath relative: String) -> WinProgram? {
        guard let entry = IncludedProgram.entry(forRelativePath: relative) else { return nil }
        return includedPrograms.first { $0.relativePath == entry.relativePath }
    }
}
