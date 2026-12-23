import SwiftUI

@main
struct WiniOSApp: App {
    @UIApplicationDelegateAdaptor(AppDelegate.self) private var appDelegate   // orientation lock (Runtime/Orientation.swift)
    @State private var store = BottleStore.shared
    @State private var jit = JITMonitor.shared

    init() {
        // How did the last Windows program end? (Its end was the end of the previous process.)
        RunTracker.resolvePreviousRuns()
        let arguments = ProcessInfo.processInfo.arguments
        if arguments.contains("-selftest") || RunHook.isRequested(arguments) {
            DiagnosticReport.start()
        }
    }

    var body: some Scene {
        WindowGroup {
            RootView()
                .environment(store)
                .environment(jit)
                .environment(WineSession.shared)
        }
    }
}

/// Device diagnostics, driven from a Mac by scripts/device-jit-test.sh, or from the app's
/// JIT screen ("Run diagnostics": startInApp / jitTest below, same code and same log files).
/// Launch arguments:
///   -selftest            enable; results go to Documents/selftest.txt. Alone: the safe JIT
///                        test (wi_diag_jit_test: wi_jit pool, generated code returns 42)
///   -no-wait             don't wait for a debugger (default: wait up to 30 s)
///   -wait=<s>            wait that long instead
///   -stikdebug           ask StikDebug for JIT from inside the app (opens the
///                        stikdebug://enable-jit link once the app is active, keeps the app
///                        running in the background meanwhile) and wait up to 120 s
///   -builtin-jit         the same with the built-in JIT helper (App/JIT/BuiltInJIT.swift); needs
///                        a pairing, made once on the JIT screen
///   -jit-mprotect        the M0 self-test (mprotect to r-x). Crashes on TXM devices even
///                        with working JIT; kept only to show that
///   -jit-assisted        debugger-assisted JIT basics + throughput
///   -spike=<name>        one JIT write-path spike (see spikes.h), or a wi_jit API test:
///                        jitapi, jitapi-lazy, prime-bench (wi_jit_test.c)
///   -env                 environment spikes (no debugger needed)
///   -wine-hello          boot Wine (in-process server + __wine_main) and run C:\hello.exe
///                        (bundled tests/pe-hello aarch64 build). Wine output: Documents/wine.log.
///                        Options: -winedebug=<channels>  -wine-server-debug=<n>
///                        -wine-jit=none|detach|attached  -wine-jit-mb=<n>  -wine-fresh (new prefix)
///                        -wine-exe=<file in wine/tests/>  -wine-timeout=<s> (how long to wait for the program, default 90)
///                        -wine-env=K=V (repeatable): set an environment variable for Wine and the
///                        Windows program (e.g. -wine-env=BOX64_DYNAREC=0 -wine-env=BOX64_LOG=2)
///                        -wine-gui: show the Windows desktop (DesktopScreen) and run the program
///                        on it through the UIKit display driver; -wine-scale=<f> Windows pixels
///                        per point (default 1). Unattended input/evidence: -wine-tap=, -wine-rtap=,
///                        -wine-key=, -wine-shot= (DesktopDiagnostics in Views/DesktopView.swift)
///   -run-bottle=<name>   run a program in a bottle exactly as the bottle UI does, optionally after
///                        importing it from Documents: -run-exe=, -run-args=, -run-screen=,
///                        -import-from-documents= ... (all in RunHook.swift). Implies -selftest
///   -selftest-stop       raise SIGSTOP when finished, handing control back to lldb
///                        (skipped if the debugger already detached, e.g. after wi_jit_detach)
enum DiagnosticReport {
    private(set) static var args = ProcessInfo.processInfo.arguments
    static let documents = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask)[0]
    static let out = documents.appendingPathComponent("selftest.txt")
    static let wineLog = documents.appendingPathComponent("wine.log")

    private static let stateLock = NSLock()
    private static var running = false
    /// A run is in progress (it ends with "done" in selftest.txt, or with the app).
    static var isBusy: Bool { stateLock.withLock { running } }
    private static func claim() -> Bool {
        stateLock.withLock {
            if running { return false }
            running = true
            return true
        }
    }

    static func start() {
        guard claim() else { return }
        try? FileManager.default.removeItem(at: out)
        wi_spike_set_log(out.path)
        Thread.detachNewThread {
            run()
            stateLock.withLock { running = false }
        }
    }

    /// Starts a run from inside the app with the given launch arguments, e.g.
    /// ["-wine-hello", "-wine-exe=hello-x86_64.exe"]. Same flow and same files as a run
    /// started from the Mac. Returns false if a run is already in progress.
    static func startInApp(_ arguments: [String]) -> Bool {
        guard !isBusy else { return false }
        args = [args.first ?? "WiniOS", "-selftest", "-no-wait"] + arguments
        start()
        return true
    }

    /// The JIT screen's test. Blocks while the debugger primes the pool (call it off the
    /// main thread). The message is also in selftest.txt.
    static func jitTest() -> JITTestOutcome {
        guard claim() else { return JITTestOutcome(result: .skipped, message: "Skipped: another diagnostic run is in progress.") }
        defer { stateLock.withLock { running = false } }
        try? FileManager.default.removeItem(at: out)
        wi_spike_set_log(out.path)
        logHeader(what: "jit test (in app)")
        let outcome = safeJITTest()
        log("done")
        return outcome
    }

    @discardableResult
    private static func safeJITTest() -> JITTestOutcome {
        var buffer = [CChar](repeating: 0, count: 600)
        let result = wi_diag_jit_test(4 << 20, &buffer, buffer.count)
        let message = String(cString: buffer)
        log("RESULT jit-test: \(result == WI_DIAG_PASSED ? "pass" : result == WI_DIAG_SKIPPED ? "skipped" : "FAIL"): \(message)")
        return JITTestOutcome(result: result == WI_DIAG_PASSED ? .passed : result == WI_DIAG_SKIPPED ? .skipped : .failed, message: message)
    }

    private static func logHeader(what: String) {
        let device = UIDevice.current
        log("run: \(ISO8601DateFormatter().string(from: Date())) pid \(getpid()) \(what)")
        log("device: \(device.model) \(device.systemName) \(device.systemVersion)")
        log(String(format: "csflags: 0x%08X debugged: %@ attached now: %@", wi_codesign_flags(),
                   wi_process_is_debugged() ? "true" : "false", wi_jit_debugger_attached() ? "true" : "false"))
    }

    /// Opens the StikDebug link as soon as the app is active (it can't open anything before).
    private static func askStikDebug() {
        let start = Date()
        var asked = false
        while !asked && Date().timeIntervalSince(start) < 15 {
            asked = DispatchQueue.main.sync {
                MainActor.assumeIsolated {
                    guard UIApplication.shared.applicationState == .active else { return false }
                    JITMonitor.shared.requestJITFromStikDebug()
                    return true
                }
            }
            if !asked { usleep(200_000) }
        }
        log("stikdebug: \(asked ? "opened" : "app never became active; did not open") \(JITMonitor.stikDebugURL?.absoluteString ?? "")")
    }

    /// The same for the built-in helper.
    private static func askBuiltInJIT() {
        for _ in 0..<75 {
            let asked = DispatchQueue.main.sync {
                MainActor.assumeIsolated {
                    guard UIApplication.shared.applicationState == .active else { return false }
                    BuiltInJIT.shared.enable()
                    return true
                }
            }
            if asked { log("built-in jit: asked"); return }
            usleep(200_000)
        }
        log("built-in jit: app never became active; did not ask")
    }

    /// Appends through the C logger so Swift and C lines share one file and clock.
    static func log(_ s: String) {
        s.withCString { wi_spike_log_line($0) }
    }

    private static func run() {
        logHeader(what: "args " + args.dropFirst().joined(separator: " "))

        if args.contains("-stikdebug") && !wi_jit_debugger_attached() { askStikDebug() }
        if args.contains("-builtin-jit") && !wi_jit_debugger_attached() { askBuiltInJIT() }
        if !args.contains("-no-wait") {
            let limit = Double(arg("wait") ?? "") ?? (args.contains("-stikdebug") || args.contains("-builtin-jit") ? 120 : 30)
            let start = Date()
            while !wi_jit_debugger_attached() && Date().timeIntervalSince(start) < limit { usleep(200_000) }
            log(String(format: "waited %.1f s for a debugger", Date().timeIntervalSince(start)))
        }
        log(String(format: "csflags now: 0x%08X debugged: %@ attached now: %@", wi_codesign_flags(),
                   wi_process_is_debugged() ? "true" : "false", wi_jit_debugger_attached() ? "true" : "false"))

        if let spike = args.first(where: { $0.hasPrefix("-spike=") })?.dropFirst(7) {
            String(spike).withCString { wi_spike_run_jit($0) }
        } else if args.contains("-wine-hello") {
            wineHello()
        } else if RunHook.isRequested(args) {
            RunHook.run(args)   // -run-bottle= / -import-from-documents=: RunHook.swift
        } else if args.contains("-machport") {
            wi_spike_run_machport()
        } else if args.contains("-inproc") {
            out.path.withCString { wi_spike_run_inproc($0) }
        } else if args.contains("-winelib") {
            wi_spike_run_winelib()
        } else if args.contains("-signed") {
            wi_spike_run_signed()
        } else if args.contains("-tls") {
            wi_spike_run_tls()
        } else if args.contains("-x18") {
            wi_spike_run_x18()
        } else if args.contains("-env") {
            wi_spike_run_env()
        } else if args.contains("-jit-assisted") {
            assistedTests()
        } else if args.contains("-jit-mprotect") {
            log("selftest (mprotect method): started")
            let r = wi_jit_selftest()
            log("selftest: result=\(r.rawValue) (0=OK 1=not-debugged 2=mmap 3=mprotect 4=wrong-result)")
        } else {
            _ = safeJITTest()
        }
        log("done")
        if args.contains("-selftest-stop") && wi_jit_debugger_attached() { raise(SIGSTOP) }
    }

    private static func arg(_ name: String) -> String? {
        args.first(where: { $0.hasPrefix("-\(name)=") }).map { String($0.dropFirst(name.count + 2)) }
    }

    /// M2 step 6: ARM64 hello.exe through the whole stack. On success the program's exit
    /// ends the app (ntdll calls exit()), so "done" below only appears on failure/timeout.
    private static func wineHello() {
        let prefix = documents.appendingPathComponent("wine-hello-prefix").path
        // Never let a previous run's log be mistaken for this run's.
        try? FileManager.default.removeItem(at: Self.wineLog)
        let wineLog = Self.wineLog.path
        if args.contains("-wine-fresh") { try? FileManager.default.removeItem(atPath: prefix) }
        log("wine: runtime bundled: \(wi_wine_runtime_present())")
        // -wine-exe=<name in wine/tests/> picks another bundled test program, e.g.
        // hello-aarch64-64k.exe (64 KB section alignment; docs/m2/first-device-run.md).
        let hello = Bundle.main.bundlePath + "/wine/tests/" + (arg("wine-app") != nil ? "hello-aarch64.exe" : arg("wine-exe") ?? "hello-aarch64.exe")
        guard wi_wine_prepare_prefix(prefix, hello, "hello.exe") == 0 else {
            log("RESULT wine: prefix setup failed: \(String(cString: wi_wine_error()))"); return
        }
        // -wine-app=<folder in Documents> makes that folder C:\app (a symlink, nothing is copied)
        // and runs C:\app\<-wine-exe>: a real program folder pushed with `devicectl device copy to`.
        var program = "C:\\hello.exe"
        if let app = arg("wine-app") {
            let src = documents.appendingPathComponent(app).path
            let link = prefix + "/drive_c/app"
            try? FileManager.default.removeItem(atPath: link)
            do { try FileManager.default.createSymbolicLink(atPath: link, withDestinationPath: src) }
            catch { log("RESULT wine: can't link \(link) -> \(src): \(error)"); return }
            program = "C:\\app\\" + (arg("wine-exe") ?? "hello.exe")
            log("wine: C:\\app -> \(src) (exists: \(FileManager.default.fileExists(atPath: src))), program \(program)")
        }
        var o = wi_wine_default_options()
        // Stay attached by default: with this ntdll every native DLL is primed on load
        // (docs/m2/ntdll-host-hooks.md "Detaching").
        let jit = arg("wine-jit") ?? (wi_jit_debugger_attached() ? "attached" : "none")
        o.jit_mode = jit == "attached" ? WI_WINE_JIT_ATTACHED : jit == "detach" ? WI_WINE_JIT_DETACH : WI_WINE_JIT_NONE
        if let mb = arg("wine-jit-mb").flatMap(Int.init) { o.jit_reserve = mb << 20 }
        o.server_debug = Int32(arg("wine-server-debug").flatMap(Int.init) ?? 0)
        let debug = arg("winedebug") ?? "err+all,warn+all,+loaddll,+module,+process"
        // Unix env is inherited by the Windows process environment (and read by box64ec).
        for kv in args where kv.hasPrefix("-wine-env=") {
            let pair = kv.dropFirst("-wine-env=".count)
            guard let eq = pair.firstIndex(of: "=") else { continue }
            setenv(String(pair[..<eq]), String(pair[pair.index(after: eq)...]), 1)
            log("wine: env \(pair)")
        }
        if args.contains("-wine-gui") {
            // The desktop view has to exist first: its size is the Windows desktop size.
            var request = WineLaunchRequest(prefix: prefix, program: program)
            request.winedebug = debug
            request.logPath = wineLog
            request.jitMode = o.jit_mode
            request.jitReserveMB = Int(o.jit_reserve >> 20)
            request.serverDebug = o.server_debug
            request.scale = Double(arg("wine-scale") ?? "") ?? 1
            request.dpi = Int(arg("wine-dpi") ?? "") ?? 0
            request.preparePrefix = false
            DispatchQueue.main.async { MainActor.assumeIsolated { WineSession.shared.begin(request) } }
            log("wine: gui launch requested (jit \(jit), WINEDEBUG=\(debug)); log \(wineLog)")
        } else {
            let rc = wineLog.withCString { lp in
                debug.withCString { dbg in
                    o.log_path = lp
                    o.winedebug = dbg
                    return wi_wine_launch_ex(&o, prefix, program, 0, nil)
                }
            }
            guard rc == 0 else { log("RESULT wine: launch failed: \(String(cString: wi_wine_error()))"); return }
            log("wine: launched (jit \(jit), WINEDEBUG=\(debug)); log \(wineLog)")
        }
        let timeout = Double(arg("wine-timeout") ?? "") ?? 90
        let start = Date()
        while Date().timeIntervalSince(start) < timeout {
            sleep(5)
            if args.contains("-wine-gui"), case .failed(let message) = DispatchQueue.main.sync(execute: { MainActor.assumeIsolated { WineSession.shared.state } }) {
                log("RESULT wine: gui launch failed: \(message)"); return
            }
            log(String(format: "wine: still running after %.0f s", Date().timeIntervalSince(start)))
        }
        log("RESULT wine: no exit within \(Int(timeout)) s (hung?), see wine.log")
    }

    private static func assistedTests() {
        guard wi_process_is_debugged() else { log("assisted: skipped, no debugger"); return }
        var code: [UInt32] = [0x52800540, 0xd65f03c0]   // mov w0,#42 ; ret
        let len = UInt64(code.count * 4)
        let size: UInt64 = 16384

        log("A: dbg alloc r-x")
        let rx = wi_dbg_alloc(size, 5)
        log("A: got \(rx.map { String(describing: $0) } ?? "nil")")
        if let rx {
            log("A: dbg copy -> \(wi_dbg_copy(rx, &code, len))")
            log("A: result \(wi_call_code(rx, len)) (42 = pass)")
            var code2: [UInt32] = [0x528000e0, 0xd65f03c0]   // mov w0,#7 ; ret
            log("A2: dbg rewrite -> \(wi_dbg_copy(rx, &code2, len))")
            log("A2: result \(wi_call_code(rx, len)) (7 = pass)")
        }

        let big = 4 << 20
        if let region = wi_dbg_alloc(UInt64(big), 5) {
            var buf = [UInt8](repeating: 0, count: big)
            var t = Date()
            let ok = wi_dbg_copy(region, &buf, UInt64(big))
            let bulk = Date().timeIntervalSince(t)
            log(String(format: "T: 4 MB in one copy: %.3f s (%.1f MB/s) ok=%d", bulk, 4 / bulk, ok))
            t = Date()
            for i in 0..<200 { _ = wi_dbg_copy(region + i * 256, &buf, 256) }
            let small = Date().timeIntervalSince(t)
            log(String(format: "T: 200 x 256 B copies: %.3f s (%.2f ms per copy)", small, small / 200 * 1000))
        }
    }
}
