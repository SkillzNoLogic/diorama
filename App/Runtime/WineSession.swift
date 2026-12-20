import Foundation
import Observation
import UIKit

/// What to run. Built by the bottle UI (Run button) or by the diagnostic launch arguments.
struct WineLaunchRequest {
    var prefix: String
    /// Windows path of the program, e.g. `C:\Program Files\App\app.exe`.
    var program: String
    var arguments: [String] = []
    var winedebug: String?
    var logPath: String?
    var jitMode: wi_wine_jit_mode = WI_WINE_JIT_ATTACHED
    var jitReserveMB = 32
    var serverDebug: Int32 = 0
    /// Windows pixels per screen point. 1 = a 402 x 780 desktop on an iPhone in portrait.
    var scale: Double = 1
    /// Copy the bundled prefix template / builtin DLLs into `prefix` before launching.
    var preparePrefix = true
}

/// One Windows program on screen. Wine can start once per app process, and the desktop size
/// is fixed when it starts, so the order is: present the desktop view, wait for its first
/// layout (that gives the size), then boot Wine. See docs/m3/display-driver.md.
@Observable
@MainActor
final class WineSession {
    static let shared = WineSession()

    enum State: Equatable {
        case idle
        case waitingForView          // desktop view presented, not laid out yet
        case starting                // prefix copy, JIT priming, Wine boot
        case running
        case failed(String)
    }

    private(set) var state: State = .idle
    private(set) var request: WineLaunchRequest?
    /// Drives the full-screen cover in RootView.
    var isPresented = false
    private(set) var desktopSize: CGSize = .zero   // Windows pixels
    private(set) var launchTime: Date?

    var canStart: Bool { state == .idle }

    func begin(_ request: WineLaunchRequest) {
        guard canStart else { return }
        self.request = request
        state = .waitingForView
        isPresented = true
    }

    /// Called by the desktop view after its first layout with a non-empty size (points).
    func desktopViewReady(size: CGSize) {
        guard state == .waitingForView, let request else { return }
        let w = max(Int((size.width * request.scale).rounded()), 320)
        let h = max(Int((size.height * request.scale).rounded()), 200)
        desktopSize = CGSize(width: w, height: h)
        state = .starting
        launchTime = Date()
        wi_display_configure(Int32(w), Int32(h), 96)
        Thread.detachNewThread {
            let error = Self.launch(request)
            DispatchQueue.main.async {
                MainActor.assumeIsolated {
                    self.state = error.map { .failed($0) } ?? .running
                }
            }
        }
    }

    func dismissAfterFailure() {
        guard case .failed = state else { return }
        isPresented = false
        // Wine may be half started: no second attempt in this process unless nothing ran.
        if !wi_display_active() { state = .idle; request = nil }
    }

    /// Runs on a background thread: JIT priming alone takes seconds. Returns an error message.
    private nonisolated static func launch(_ r: WineLaunchRequest) -> String? {
        if r.preparePrefix, wi_wine_prepare_prefix(r.prefix, nil, nil) != 0 {
            return "Couldn't prepare the bottle: " + String(cString: wi_wine_error())
        }
        var o = wi_wine_default_options()
        o.jit_mode = r.jitMode
        o.jit_reserve = r.jitReserveMB << 20
        o.server_debug = r.serverDebug
        let cArgs = r.arguments.map { strdup($0) }
        defer { cArgs.forEach { free($0) } }
        var argv = cArgs.map { UnsafePointer<CChar>($0) }
        let rc: Int32 = withOptionalCString(r.logPath) { lp in
            withOptionalCString(r.winedebug) { dbg in
                o.log_path = lp
                o.winedebug = dbg
                return wi_wine_launch_ex(&o, r.prefix, r.program, Int32(argv.count), &argv)
            }
        }
        return rc == 0 ? nil : String(cString: wi_wine_error())
    }
}

private func withOptionalCString<R>(_ s: String?, _ body: (UnsafePointer<CChar>?) -> R) -> R {
    guard let s else { return body(nil) }
    return s.withCString { body($0) }
}
