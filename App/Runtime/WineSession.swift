import Foundation
import Observation
import UIKit

/// What to run. Built by RunStarter (the bottle UI's Run button and the -run-bottle launch
/// arguments) or by the -wine-hello diagnostic launch arguments.
struct WineLaunchRequest {
    var prefix: String
    /// Windows path of the program, e.g. `C:\Programs\App\app.exe`.
    var program: String
    var arguments: [String] = []
    var winedebug: String?
    var logPath: String?
    var jitMode: wi_wine_jit_mode = WI_WINE_JIT_ATTACHED
    var jitReserveMB = 8
    var serverDebug: Int32 = 0
    /// Windows pixels per screen point for the "fit" screen modes. 1 = a 402 x 778 desktop
    /// on an iPhone in portrait. 0 = automatic: the screen's own pixels, with the Windows
    /// scale factor (`dpi`) raised so text and controls keep a usable size.
    var scale: Double = 1
    /// The DPI Windows reports (96 = 100 %). 0 = automatic: 96, or what `scale` 0 picks.
    var dpi = 0
    /// Copy the bundled prefix template / builtin DLLs into `prefix` before launching.
    var preparePrefix = true
    /// Unix path that becomes the program's current directory (ntdll maps the Unix cwd to a
    /// DOS path through dosdevices). nil: Wine starts the program in C:\windows.
    var workingDirectory: String?
    /// Desktop size (ScreenMode in Models/Bottle.swift).
    var screen: ScreenMode = .fit
    /// Set for runs of a bottle program: the run gets a last-run record (RunTracker).
    var record: RunRecord?
    /// Shown while starting and in the desktop's session menu.
    var title: String?
    /// When the program closes, keep the app up and say so (the end screen) instead of
    /// ending with it. Runs from the UI; -run-stay turns it on for any run.
    var stayAfterEnd = false
    /// The bottle's Windows version, written to the prefix's registry before Wine starts
    /// (WindowsVersionSetting in RunCoordinator.swift). nil: the prefix is left as it is.
    var windowsVersion: WindowsVersion?
    /// The program's own Box64 settings (WinProgram.box64Settings); the built-in profile for
    /// the program's file name applies in any case (PerformanceProfiles).
    var box64Settings: String?
    /// The bottle's programs with their own Box64 settings, for those that this one starts.
    var otherPrograms: [(path: String, settings: String?)] = []
}

/// One Windows program on screen. In a build with one copy of Wine's unix libraries Wine can
/// start once per app process; with several (wi_wine_slot_count, docs/m5/multiprocess.md) the
/// next program can start when one has ended. The desktop size is fixed when Wine starts, so the order is: present the desktop view, wait for its layout
/// in the wanted orientation (that gives the size), then boot Wine.
/// See docs/m3/display-driver.md.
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
        case ended                   // the program closed; the app stays up to say so (end screen)
    }

    private(set) var state: State = .idle
    private(set) var request: WineLaunchRequest?
    /// Drives the full-screen cover in RootView. While a program runs the cover can be
    /// closed and reopened (hideDesktop / showDesktop); the program keeps running.
    var isPresented = false {
        didSet { if isPresented != oldValue { applyOrientation() } }
    }
    private(set) var desktopSize: CGSize = .zero   // Windows pixels
    private(set) var launchTime: Date?
    /// What the starting overlay says ("Setting up the bottle…").
    private(set) var statusText = "Starting Windows…"
    /// The iOS keyboard is up over the desktop (set by the desktop view's DesktopKeyboard).
    var softwareKeyboardShown = false
    /// End Session was chosen and the program is being ended.
    private(set) var isEnding = false
    /// The crosshair over the game (Views/Crosshair.swift), remembered per program.
    private(set) var crosshair = false
    private(set) var crosshairHeight = 0.0

    func setCrosshair(_ on: Bool) {
        crosshair = on
        CrosshairSetting.set(on, for: request)
        DiagnosticReport.log("crosshair: \(on ? "on" : "off") (session menu)")
    }

    func moveCrosshair(down steps: Double) {
        let height = crosshairHeight + steps * CrosshairSetting.heightStep
        crosshairHeight = min(max((height * 100).rounded() / 100, -0.4), 0.4)
        CrosshairSetting.setHeight(crosshairHeight, for: request)
    }
    /// With `.ended`: the error line of the log, if the program didn't just close.
    private(set) var endNote: String?
    /// With `.ended`: the NTSTATUS if Windows ended the program abnormally (a crash).
    private(set) var endCrashStatus: UInt32?

    /// With `.ended`: everything of the program was unloaded, so another one can start.
    private(set) var canContinue = false
    /// Counts the runs, so that a late message of one run is not taken for the next one's.
    @ObservationIgnored private var runNumber = 0
    /// How the last finished session ended (several slots only); RunHook's result lines.
    @ObservationIgnored private(set) var finished: (run: Int, result: SessionResult)?

    /// wi_wine_session_result in Swift.
    struct SessionResult: Sendable {
        var canLaunch: Bool
        var crashStatus: UInt32?
        var exitCode: Int32
        var processes: Int32
        var detail: String
    }

    var canStart: Bool { state == .idle }
    /// A program is starting or running.
    var isRunning: Bool { state == .running || state == .starting || state == .waitingForView }

    @ObservationIgnored private var lastViewSize: CGSize = .zero
    @ObservationIgnored private var orientationDeadline = Date.distantPast
    /// How long to wait for the rotation to the wanted orientation before starting anyway.
    static let orientationWait: TimeInterval = 2.5

    func begin(_ request: WineLaunchRequest) {
        guard canStart else { return }
        var request = request
        request.stayAfterEnd = EndScreenPolicy.staysUp(requested: request.stayAfterEnd,
                                                       launchArguments: ProcessInfo.processInfo.arguments)
        self.request = request
        crosshair = CrosshairSetting.isOn(for: request)
        crosshairHeight = CrosshairSetting.height(for: request)
        runNumber += 1
        canContinue = false
        isEnding = false
        endNote = nil
        endCrashStatus = nil
        // gamepad block into the environment, the program's touch-control profile (App/Input)
        InputSystem.shared.sessionWillStart(bottleID: request.record?.bottleID, programPath: request.record?.programPath ?? request.program,
                                            title: request.title)
        statusText = "Starting Windows…"
        lastViewSize = .zero
        state = .waitingForView
        orientationDeadline = Date().addingTimeInterval(Self.orientationWait)
        isPresented = true   // also asks for the orientation (didSet)
        if request.screen.orientation != nil, request.screen.dependsOnView {
            // If the rotation never comes (iPad in a split view, a refused request) the
            // view isn't laid out again either: start with what there is.
            DispatchQueue.main.asyncAfter(deadline: .now() + Self.orientationWait + 0.1) { [weak self] in
                MainActor.assumeIsolated {
                    guard let self, self.state == .waitingForView, self.lastViewSize != .zero else { return }
                    self.desktopViewReady(size: self.lastViewSize)
                }
            }
        }
    }

    /// Called by the desktop view after every layout with a non-empty size (points). The
    /// first size in the wanted orientation starts Wine; later calls do nothing.
    /// Desktop pixels per point and Windows DPI for a run. Automatic (scale 0) in a "fit" mode:
    /// one Windows pixel per screen pixel, and a Windows scale factor that makes a 96-DPI
    /// pixel 2/3 pt on a phone (a 603 x 1167 desktop's worth of content on an iPhone in
    /// portrait, drawn sharp at 200 %) and 1 pt on an iPad. Measured on an iPhone 18 Pro:
    /// Notepad++ and PuTTY are readable and their menus can be tapped; at 96 DPI and 2 pixels
    /// per point the same text is 6 pt high.
    static func displayPlan(for request: WineLaunchRequest) -> (scale: Double, dpi: Int) {
        var scale = request.scale
        var dpi = request.dpi
        if scale <= 0 {
            if case .fixed = request.screen {
                scale = 1
            } else {
                scale = Double(max(UITraitCollection.current.displayScale, 1))
                if dpi <= 0 {
                    let pointsPerWindowsPixel = UIDevice.current.userInterfaceIdiom == .pad ? 1.0 : 2.0 / 3.0
                    dpi = Int((96 * scale * pointsPerWindowsPixel / 24).rounded()) * 24   // steps of 25 %
                }
            }
        }
        return (scale, min(max(dpi, 96), 480))
    }

    func desktopViewReady(size: CGSize) {
        guard state == .waitingForView, let asked = self.request else { return }
        var request = asked
        lastViewSize = size
        if request.screen.dependsOnView, let wanted = request.screen.orientation, Date() < orientationDeadline {
            let isLandscape = size.width > size.height
            if (wanted == .landscape) != isLandscape { return }   // the rotation is still to come
        }
        let display = Self.displayPlan(for: request)
        request.scale = display.scale
        request.dpi = display.dpi
        let d = request.screen.desktopSize(viewWidth: size.width, viewHeight: size.height, scale: request.scale)
        desktopSize = CGSize(width: d.width, height: d.height)
        state = .starting
        launchTime = Date()
        wi_display_configure(Int32(d.width), Int32(d.height), Int32(request.dpi))
        if let record = request.record { RunTracker.begin(record) }
        let run = runNumber
        Thread.detachNewThread {
            let error = Self.launch(request) { text in
                DispatchQueue.main.async { MainActor.assumeIsolated { self.statusText = text } }
            }
            DispatchQueue.main.async {
                MainActor.assumeIsolated {
                    guard self.state == .starting, self.runNumber == run else { return }   // the program is over already
                    self.state = error.map { .failed($0) } ?? .running
                    if request.record != nil {
                        if let error { RunTracker.launchFailed(error) } else { RunTracker.launched() }
                    }
                }
            }
        }
    }

    func dismissAfterFailure() {
        guard case .failed = state else { return }
        isPresented = false
        // Wine may be half started: no second attempt in this process unless nothing ran.
        if !wi_display_active() && !wi_wine_launch_started() { state = .idle; request = nil }
    }

    /// Leaves the desktop; the Windows program keeps running (it has no other way to live:
    /// one Wine per app process).
    func hideDesktop() {
        guard state == .running else { return }
        isPresented = false
    }

    func showDesktop() {
        guard state == .running else { return }
        isPresented = true
    }

    /// Asks the active Windows window to close, as Alt+F4 on a keyboard does. A program
    /// with unsaved work shows its own dialog; when the last window closes the program
    /// exits, and with it the app.
    func sendCloseWindow() {
        guard state == .running else { return }
        let alt: UInt32 = 0x38, f4: UInt32 = 0x3E
        let input = InputSystem.shared      // through the input hub
        input.driverKey(alt, flags: 0, source: .system)
        input.driverKey(f4, flags: 0, source: .system)
        input.driverKey(f4, flags: UInt32(WINIOS_KEY_UP), source: .system)
        input.driverKey(alt, flags: UInt32(WINIOS_KEY_UP), source: .system)
    }

    /// Ends the Windows program now. With several slots only the program and what it started end,
    /// and the app goes back to the bottles (a debugger stays attached). With one slot Wine can't
    /// be unloaded, so the app ends with it. The run record and the log are completed first.
    func endSession() {
        if wi_wine_slot_count() > 1, state == .running {
            guard !isEnding else { return }
            isEnding = true
            RunTracker.userEnded()
            let run = runNumber
            DispatchQueue.global(qos: .userInitiated).async {
                let left = wi_wine_end_session()
                DiagnosticReport.log("desktop: End Session: \(left == 0 ? "all processes ended" : "\(left) left")")
            }
            DispatchQueue.main.asyncAfter(deadline: .now() + 10) {
                MainActor.assumeIsolated {      // it would not end: only the end screen is left
                    guard self.runNumber == run, self.state == .running, self.isEnding else { return }
                    DiagnosticReport.log("desktop: End Session: not over after 10 s, WiniOS has to restart")
                    self.programEnded()
                    self.isEnding = false
                }
            }
            return
        }
        RunTracker.userEnded()
        EndOfProgram.disarm()     // this exit() is the app's own, not the program closing
        exit(0)
    }

    /// The Windows program closed and the app stays up (EndOfProgram in RunCoordinator.swift
    /// decided that on the Wine thread that called exit()). From here on there is the end
    /// screen and its one button: Wine can't start again in this process.
    func programEnded(crashStatus: UInt32? = nil) {
        guard state == .running || state == .starting else { return }
        RunTracker.programEnded()                    // the run is on record as finished (or crashed) from now on
        let log = String(cString: wi_wine_log_path())
        endNote = log.isEmpty ? nil
            : RunResolver.errorLine(inLogTail: RunResolver.tail(of: URL(fileURLWithPath: log), maxBytes: 32 * 1024))
        endCrashStatus = crashStatus
        state = .ended
        // The keyboard goes down: the desktop view takes the focus back.
        NotificationCenter.default.post(name: WineDesktopUIView.refocus, object: nil)
        isPresented = true                           // also when the desktop was hidden
        DiagnosticReport.log(crashStatus.map { "desktop: program ended abnormally (\(ProgramCrash.code($0))), end screen shown" }
                             ?? "desktop: program ended, end screen shown")
    }

    /// Several slots (EndOfProgram): the program and every process it started have ended. If all
    /// of it was unloaded, the app goes back to where the run was started; a crash or an error is
    /// shown first. Otherwise only the end screen is left, as with one slot.
    func sessionFinished(_ result: SessionResult) {
        let byUser = isEnding
        var result = result
        if byUser { result.crashStatus = nil }      // Windows calls it terminated
        finished = (runNumber, result)
        isEnding = false
        programEnded(crashStatus: result.crashStatus)
        guard state == .ended else { return }
        if byUser { endNote = nil }         // what Wine says when it is cut off is no news
        canContinue = result.canLaunch
        DiagnosticReport.log("desktop: session over, \(result.canLaunch ? "another program can start" : "WiniOS has to restart")")
        if canContinue, endCrashStatus == nil, endNote == nil { returnToBottles() }
    }

    /// From the end screen back to the bottles.
    func returnToBottles() {
        guard state == .ended, canContinue else { return }
        isPresented = false
        canContinue = false
        request = nil
        state = .idle
    }

    var currentRun: Int { runNumber }

    /// The end screen's button.
    func closeApp() -> Never {
        wi_wine_quit()
        _exit(0)      // not reached
    }

    #if DEBUG
    /// -ui-show=desktop-demo (UIHook.swift): the desktop cover in its "running" state with
    /// no Wine behind it, to look at the session menu and at where touches go.
    func debugPresentRunningDesktop(screen: ScreenMode) {
        guard canStart else { return }
        var demo = WineLaunchRequest(prefix: "", program: "")
        demo.title = "Demo"
        demo.screen = screen
        request = demo
        crosshair = CrosshairSetting.isOn(for: demo)
        state = .running
        isPresented = true
    }
    #endif

    // MARK: orientation

    /// The desktop asks for landscape when it is wider than tall (and portrait the other way
    /// round) while it is on screen. "Fit" leaves the device alone, as before.
    private func applyOrientation() {
        guard isPresented, let wanted = request?.screen.orientation else {
            OrientationLock.set(nil)
            return
        }
        OrientationLock.set(wanted == .landscape ? .landscape : .portrait)
    }

    // MARK: launch

    /// Runs on a background thread: the template copy and JIT priming take seconds.
    /// Returns an error message.
    private nonisolated static func launch(_ r: WineLaunchRequest, status: @escaping (String) -> Void) -> String? {
        // The environment and the current directory are changed below for this program only.
        if wi_wine_slot_count() > 1 { wi_wine_begin_session() }
        if r.preparePrefix {
            if !FileManager.default.fileExists(atPath: r.prefix + "/system.reg") { status("Setting up the bottle…") }
            if let error = PrefixPreparer.prepare(prefix: r.prefix) { return "Couldn't prepare the bottle: " + error }
            status("Starting Windows…")
        }
        // The prefix is there now (also on a bottle's first run) and Wine isn't running yet.
        if let version = r.windowsVersion { DiagnosticReport.log(WindowsVersionSetting.apply(version, prefix: r.prefix)) }
        if let cwd = r.workingDirectory, chdir(cwd) != 0 {
            // Not fatal: the program starts in C:\windows instead.
            NSLog("WiniOS: chdir(%@) failed: %s", cwd, strerror(errno))
        }
        // On a desktop the size of the phone's screen, resizable main windows fill it (read by
        // the Wine driver at start-up; unset = only windows that don't fit, as on the
        // fixed-size desktops). A value given with -wine-env= stays.
        if case .fixed = r.screen {} else { setenv("WINIOS_AUTO_MAXIMIZE", "1", 0) }
        // The Windows scale factor of this run (win32u and the display driver read it).
        if r.dpi > 96 { setenv("WINIOS_DPI", String(r.dpi), 0) }
        // Box64 settings for x86-64 programs (box64ec reads them in each process). A value
        // given with -wine-env= stays; without JIT wi_wine sets BOX64_DYNAREC=0 over all this.
        let box64 = PerformanceProfiles.settings(forProgram: r.program, own: r.box64Settings)
        let kept = box64.settings.keys.filter { getenv($0) != nil }.sorted()
        let children = PerformanceProfiles.childTable(own: r.otherPrograms,
                                                      fixed: Set(PerformanceProfiles.known.keys.filter { getenv($0) != nil }))
        for (name, value) in box64.settings { setenv(name, value, 0) }
        if !children.isEmpty { setenv("WINIOS_APP_ENV", children, 0) }
        DiagnosticReport.log("run: Box64 settings \(PerformanceProfiles.describe(box64.settings))"
                             + (kept.isEmpty ? "" : "; already in the environment (-wine-env), kept: \(kept.joined(separator: ", "))")
                             + box64.notes.map { "; ignored \($0)" }.joined())
        EndOfProgram.install(stay: r.stayAfterEnd)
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
