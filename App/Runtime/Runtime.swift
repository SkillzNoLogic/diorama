import Foundation
import Observation
import UIKit

/// Swift face of the C host bridge.
@Observable
@MainActor
final class JITMonitor {
    private(set) var debuggerAttached = false
    private(set) var codesignFlags: UInt32 = 0
    private(set) var selfTest: String?

    init() {
        refresh()
        // A JIT enabler can attach while we're in the background; re-check on return.
        NotificationCenter.default.addObserver(forName: UIApplication.didBecomeActiveNotification,
                                               object: nil, queue: .main) { [weak self] _ in
            MainActor.assumeIsolated { self?.refresh() }
        }
    }

    func refresh() {
        debuggerAttached = wi_process_is_debugged()
        codesignFlags = wi_codesign_flags()
    }

    /// Asks StikDebug (on-device) to attach to this process and run its stock
    /// universal.js script, which serves wi_jit's brk #0xf00d requests.
    /// Opening the URL only means iOS accepted it: readiness is
    /// wi_jit_debugger_attached() + a successful wi_jit_init().
    /// (Add `stikdebug` to LSApplicationQueriesSchemes to use canOpenURL.)
    static var stikDebugURL: URL? {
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

    func requestJITFromStikDebug() {
        if let url = Self.stikDebugURL { UIApplication.shared.open(url) }
    }

    func runSelfTest() {
        refresh()
        selfTest = switch wi_jit_selftest() {
        case WI_JIT_OK: "Passed — generated ARM64 code ran and returned 42."
        case WI_JIT_NOT_DEBUGGED: "Skipped — no debugger attached, so running generated code would get the app killed."
        case WI_JIT_MMAP_FAILED: "Failed — couldn't allocate memory."
        case WI_JIT_MPROTECT_FAILED: "Failed — iOS refused to make the memory executable."
        case WI_JIT_WRONG_RESULT: "Failed — code ran but returned the wrong value."
        default: "Unknown result."
        }
    }
}

enum Runtime {
    static var isInstalled: Bool { wi_runtime_available(Bundle.main.bundlePath) }

    struct LaunchError: LocalizedError {
        let message: String
        var errorDescription: String? { message }
    }

    static func launch(exe: URL, prefix: URL) throws {
        var buf = [CChar](repeating: 0, count: 512)
        let rc = wi_runtime_launch(prefix.path, exe.path, &buf, Int32(buf.count))
        if rc != 0 {
            let message = buf.withUnsafeBufferPointer { String(cString: $0.baseAddress!) }
            throw LaunchError(message: message)
        }
    }
}
