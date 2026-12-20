import SwiftUI

@main
struct WiniOSApp: App {
    @State private var store = BottleStore()
    @State private var jit = JITMonitor()

    init() {
        if ProcessInfo.processInfo.arguments.contains("-selftest") {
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

/// Device diagnostics, driven from a Mac by scripts/device-jit-test.sh.
/// Launch arguments:
///   -selftest            enable; results go to Documents/selftest.txt
///   -no-wait             don't wait for a debugger (default: wait up to 30 s)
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
///   -selftest-stop       raise SIGSTOP when finished, handing control back to lldb
///                        (skipped if the debugger already detached, e.g. after wi_jit_detach)
enum DiagnosticReport {
    static let args = ProcessInfo.processInfo.arguments
    static let out = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask)[0]
        .appendingPathComponent("selftest.txt")

    static func start() {
        try? FileManager.default.removeItem(at: out)
        wi_spike_set_log(out.path)
        Thread.detachNewThread { run() }
    }

    /// Appends through the C logger so Swift and C lines share one file and clock.
    static func log(_ s: String) {
        s.withCString { wi_spike_log_line($0) }
    }

    private static func run() {
        let device = UIDevice.current
        log("run: \(ISO8601DateFormatter().string(from: Date())) pid \(getpid()) args \(args.dropFirst().joined(separator: " "))")
        log("device: \(device.model) \(device.systemName) \(device.systemVersion)")
        log(String(format: "csflags at start: 0x%08X", wi_codesign_flags()))

        if !args.contains("-no-wait") {
            let start = Date()
            while !wi_process_is_debugged() && Date().timeIntervalSince(start) < 30 { usleep(200_000) }
        }
        log(String(format: "csflags now: 0x%08X debugged: %@", wi_codesign_flags(),
                   wi_process_is_debugged() ? "true" : "false"))

        if let spike = args.first(where: { $0.hasPrefix("-spike=") })?.dropFirst(7) {
            String(spike).withCString { wi_spike_run_jit($0) }
        } else if args.contains("-wine-hello") {
            wineHello()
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
        } else {
            log("selftest: started")
            let r = wi_jit_selftest()
            log("selftest: result=\(r.rawValue) (0=OK 1=not-debugged 2=mmap 3=mprotect 4=wrong-result)")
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
        let docs = out.deletingLastPathComponent()
        let prefix = docs.appendingPathComponent("wine-hello-prefix").path
        // Never let a previous run's log be mistaken for this run's.
        try? FileManager.default.removeItem(at: docs.appendingPathComponent("wine.log"))
        let wineLog = docs.appendingPathComponent("wine.log").path
        if args.contains("-wine-fresh") { try? FileManager.default.removeItem(atPath: prefix) }
        log("wine: runtime bundled: \(wi_wine_runtime_present())")
        // -wine-exe=<name in wine/tests/> picks another bundled test program, e.g.
        // hello-aarch64-64k.exe (64 KB section alignment; docs/m2/first-device-run.md).
        let hello = Bundle.main.bundlePath + "/wine/tests/" + (arg("wine-exe") ?? "hello-aarch64.exe")
        guard wi_wine_prepare_prefix(prefix, hello, "hello.exe") == 0 else {
            log("RESULT wine: prefix setup failed: \(String(cString: wi_wine_error()))"); return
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
            var request = WineLaunchRequest(prefix: prefix, program: "C:\\hello.exe")
            request.winedebug = debug
            request.logPath = wineLog
            request.jitMode = o.jit_mode
            request.jitReserveMB = Int(o.jit_reserve >> 20)
            request.serverDebug = o.server_debug
            request.scale = Double(arg("wine-scale") ?? "") ?? 1
            request.preparePrefix = false
            DispatchQueue.main.async { MainActor.assumeIsolated { WineSession.shared.begin(request) } }
            log("wine: gui launch requested (jit \(jit), WINEDEBUG=\(debug)); log \(wineLog)")
        } else {
            let rc = wineLog.withCString { lp in
                debug.withCString { dbg in
                    o.log_path = lp
                    o.winedebug = dbg
                    return wi_wine_launch_ex(&o, prefix, "C:\\hello.exe", 0, nil)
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
