import SwiftUI
import UIKit

/// Launch arguments for looking at the app's own screens without a person at the device
/// (the Windows desktop has its own: -wine-shot= and friends in DesktopView.swift):
///   -ui-open=<bottle name or id>   start on that bottle's screen
///   -ui-show=about|new-bottle|jit|setup|logs|import:<path in Documents>|desktop-demo[:<screen>]
///                                  also present that screen (logs and import need -ui-open;
///                                  import runs a real import of the file or folder into the
///                                  bottle and stops at the sheet's list of programs)
///   -ui-shot=<s>[,<s>…]            save the app's window as Documents/ui-<n>.png that many
///                                  seconds after launch
@MainActor
enum UIHook {
    private static let args = ProcessInfo.processInfo.arguments

    private static func value(_ name: String) -> String? {
        args.first { $0.hasPrefix("-\(name)=") }.map { String($0.dropFirst(name.count + 2)) }
    }

    static var openBottle: String? { value("ui-open") }
    static var show: String? { value("ui-show") }
    /// `-ui-show=import:<path>`: the source, in Documents.
    static var importSource: URL? {
        guard let show, show.hasPrefix("import:") else { return nil }
        return FileManager.default.urls(for: .documentDirectory, in: .userDomainMask)[0]
            .appendingPathComponent(String(show.dropFirst("import:".count)))
    }

    #if DEBUG
    /// -ui-show=desktop-demo[:<screen mode>]: presents the desktop cover as if a program ran,
    /// then logs which view a touch would reach in the middle of the desktop and on the
    /// session menu's handle (the menu must not swallow the desktop's touches).
    static func desktopDemoIfAsked() {
        guard let show, show.hasPrefix("desktop-demo") else { return }
        let mode = show.split(separator: ":").dropFirst().first.flatMap { ScreenMode(text: String($0)) } ?? .fit
        afterFirstTransition {
            WineSession.shared.debugPresentRunningDesktop(screen: mode)
            let crash = ProcessInfo.processInfo.arguments.first { $0.hasPrefix("-ui-ended=0x") }
                .flatMap { UInt32($0.dropFirst("-ui-ended=0x".count), radix: 16) }       // -ui-ended=0xc0000005: as a crash
            if crash != nil || ProcessInfo.processInfo.arguments.contains("-ui-ended") {
                // The end screen, as if the program had closed: what it looks like and that
                // the desktop no longer gets touches.
                DispatchQueue.main.asyncAfter(deadline: .now() + 3.0) {
                    MainActor.assumeIsolated {
                        WineSession.shared.programEnded(crashStatus: crash)
                        DispatchQueue.main.asyncAfter(deadline: .now() + 0.7) { MainActor.assumeIsolated { logEndScreenHits() } }
                    }
                }
            }
            DispatchQueue.main.asyncAfter(deadline: .now() + 2.0) { MainActor.assumeIsolated { logDesktopHits() } }
        }
    }

    /// The desktop sliding up for a keyboard, with a made-up keyboard frame and desktop size
    /// (this process never starts Wine): where the view goes and where touches land.
    private static func slideDemo(_ desktop: WineDesktopUIView, _ window: UIWindow) {
        guard let container = desktop.superview as? DesktopContainerView else {
            DiagnosticReport.log("ui: slide-demo: the desktop view has no container")
            return
        }
        let size = container.bounds.size
        wi_display_configure(Int32(size.width * 2), Int32(size.height * 2), 96)
        let screenRect = container.convert(container.bounds, to: window.screen.coordinateSpace)
        func keyboard(covering fraction: CGFloat) {
            var frame = screenRect
            frame.origin.y = screenRect.maxY - screenRect.height * fraction
            frame.size.height = screenRect.height * fraction + 50
            NotificationCenter.default.post(name: UIResponder.keyboardWillChangeFrameNotification, object: nil, userInfo: [
                UIResponder.keyboardFrameEndUserInfoKey: NSValue(cgRect: frame),
                UIResponder.keyboardAnimationDurationUserInfoKey: 0.0,
                UIResponder.keyboardAnimationCurveUserInfoKey: UInt(7)])
        }
        func report(_ what: String) {
            let top = container.convert(CGPoint.zero, to: window).y
            let probe = CGPoint(x: window.bounds.midX, y: top + size.height * 0.3)       // a visible spot
            let hit = window.hitTest(probe, with: nil)
            let local = desktop.convert(probe, from: window)
            DiagnosticReport.log(String(format: "ui: slide-demo: %@: view %.0fx%.0f, desktop frame y %.0f h %.0f (slid up %.0f); "
                                            + "touch %.0f below the view's top -> %@ at its y %.0f",
                                        what, size.width, size.height, desktop.frame.minY, desktop.frame.height, -desktop.frame.minY,
                                        probe.y - top, hit === desktop ? "desktop view" : String(describing: hit.map { type(of: $0) }), local.y))
        }
        keyboard(covering: 0.4)
        report("keyboard over 40 %, nothing touched yet")
        NotificationCenter.default.post(name: UIResponder.keyboardWillHideNotification, object: nil)
        desktop.sendPointer(desktopX: 100, desktopY: Int32(size.height * 2 * 0.9), WINIOS_POINTER_MOVE)
        keyboard(covering: 0.4)
        report("keyboard over 40 %, last touch at 90 % of the height")
        NotificationCenter.default.post(name: UIResponder.keyboardWillHideNotification, object: nil)
        desktop.sendPointer(desktopX: 100, desktopY: Int32(size.height * 2 * 0.65), WINIOS_POINTER_MOVE)
        keyboard(covering: 0.4)
        report("keyboard over 40 %, last touch at 65 %")
        NotificationCenter.default.post(name: UIResponder.keyboardWillHideNotification, object: nil)
        desktop.sendPointer(desktopX: 100, desktopY: Int32(size.height * 2 * 0.2), WINIOS_POINTER_MOVE)
        keyboard(covering: 0.4)
        report("keyboard over 40 %, last touch at 20 %")
        NotificationCenter.default.post(name: UIResponder.keyboardWillHideNotification, object: nil)
        report("keyboard gone")
    }

    private static func logEndScreenHits() {
        let windows = UIApplication.shared.connectedScenes.compactMap { $0 as? UIWindowScene }.flatMap(\.windows)
        for window in windows {
            for (name, point) in [("centre", CGPoint(x: window.bounds.midX, y: window.bounds.midY)),
                                  ("top", CGPoint(x: window.bounds.midX, y: 60)),
                                  ("lower left", CGPoint(x: 40, y: window.bounds.maxY - 60))] {
                let hit = window.hitTest(point, with: nil)
                DiagnosticReport.log("ui: end screen: state \(WineSession.shared.state), keyboard shown \(WineSession.shared.softwareKeyboardShown), "
                    + "touch at \(name) -> " + (hit.map { $0 is WineDesktopUIView ? "WineDesktopUIView (WRONG)" : String(describing: type(of: $0)) } ?? "nothing"))
            }
        }
    }

    private static func logDesktopHits() {
        let windows = UIApplication.shared.connectedScenes.compactMap { $0 as? UIWindowScene }.flatMap(\.windows)
        func find(_ view: UIView) -> WineDesktopUIView? {
            if let d = view as? WineDesktopUIView { return d }
            for sub in view.subviews { if let d = find(sub) { return d } }
            return nil
        }
        guard let desktop = windows.compactMap({ find($0) }).first, let window = desktop.window else {
            DiagnosticReport.log("ui: desktop-demo: no desktop view on screen")
            return
        }
        let frame = desktop.convert(desktop.bounds, to: window)
        let orientation = window.windowScene.map { $0.effectiveGeometry.interfaceOrientation.isLandscape ? "landscape" : "portrait" } ?? "?"
        DiagnosticReport.log("ui: desktop-demo: desktop view \(Int(frame.width))x\(Int(frame.height)) at \(Int(frame.minX)),\(Int(frame.minY)) "
            + "in a \(Int(window.bounds.width))x\(Int(window.bounds.height)) window, interface \(orientation), first responder \(desktop.isFirstResponder)")
        let points = [("centre", CGPoint(x: frame.midX, y: frame.midY)),
                      ("top left", CGPoint(x: frame.minX + 20, y: frame.minY + 20)),
                      ("bottom right", CGPoint(x: frame.maxX - 20, y: frame.maxY - 20)),
                      ("beside the handle", CGPoint(x: frame.midX + 60, y: frame.minY + 15)),
                      ("below the handle", CGPoint(x: frame.midX, y: frame.minY + 60)),
                      ("menu handle", CGPoint(x: frame.midX, y: frame.minY + 15))]
        for (name, point) in points {
            let hit = window.hitTest(point, with: nil)
            DiagnosticReport.log("ui: desktop-demo: touch at \(name) (\(Int(point.x)),\(Int(point.y))) -> "
                + (hit.map { $0 === desktop ? "WineDesktopUIView" : String(describing: type(of: $0)) } ?? "nothing"))
        }
        slideDemo(desktop, window)
        // The on-screen keyboard's plumbing (there is no iOS keyboard to see on a Mac).
        func responder() -> String {
            desktop.isFirstResponder ? "desktop view" : desktop.keyboard.isShown ? "keyboard proxy" : "something else"
        }
        NotificationCenter.default.post(name: WineDesktopUIView.toggleKeyboard, object: nil)
        DiagnosticReport.log("ui: desktop-demo: keyboard button -> first responder: \(responder()), session says shown: \(WineSession.shared.softwareKeyboardShown)")
        desktop.keyboard.toggle(.ctrl)
        desktop.keyboard.toggle(.shift)
        let documents = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask)[0]
        for width in [393, 852] {
            let image = desktop.keyboard.debugBarImage(width: CGFloat(width))
            try? image.pngData()?.write(to: documents.appendingPathComponent("ui-bar-\(width).png"))
        }
        DiagnosticReport.log("ui: desktop-demo: armed \(desktop.keyboard.debugArmed)")
        desktop.keyboard.insertText("s")
        DiagnosticReport.log("ui: desktop-demo: after a key, armed \(desktop.keyboard.debugArmed)")
        // -ui-keyboard-stays: leave it "up" for the -ui-shot that follows.
        if ProcessInfo.processInfo.arguments.contains("-ui-keyboard-stays") { return }
        NotificationCenter.default.post(name: WineDesktopUIView.toggleKeyboard, object: nil)
        DiagnosticReport.log("ui: desktop-demo: keyboard button again -> first responder: \(responder()), session says shown: \(WineSession.shared.softwareKeyboardShown)")
    }
    #endif

    private static var scheduled = false

    /// Presenting from onAppear, in the middle of the first screen's own transition, gets
    /// dropped: -ui-show waits a moment.
    static func afterFirstTransition(_ body: @escaping @MainActor () -> Void) {
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.8) { MainActor.assumeIsolated { body() } }
    }

    /// Call once the first screen is up.
    static func scheduleShots() {
        guard !scheduled, let list = value("ui-shot") else { return }
        scheduled = true
        for (n, text) in list.split(separator: ",").enumerated() {
            guard let seconds = Double(text) else { continue }
            DispatchQueue.main.asyncAfter(deadline: .now() + seconds) { MainActor.assumeIsolated { shoot(n + 1) } }
        }
    }

    private static func shoot(_ n: Int) {
        let scenes = UIApplication.shared.connectedScenes.compactMap { $0 as? UIWindowScene }
        guard let window = scenes.flatMap(\.windows).first(where: \.isKeyWindow) ?? scenes.flatMap(\.windows).first else {
            DiagnosticReport.log("ui: shot \(n): no window")
            return
        }
        // A sheet can live in a window of its own (it does on a Mac): draw the window of
        // whatever is presented on top.
        var presented = 0
        var controller = window.rootViewController
        while let next = controller?.presentedViewController { presented += 1; controller = next }
        let target = controller?.viewIfLoaded?.window ?? window
        let image = UIGraphicsImageRenderer(bounds: target.bounds).image { _ in
            target.drawHierarchy(in: target.bounds, afterScreenUpdates: true)
        }
        let url = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask)[0]
            .appendingPathComponent("ui-\(n).png")
        let ok = (try? image.pngData()?.write(to: url)) != nil
        DiagnosticReport.log("ui: shot \(n) -> \(url.lastPathComponent) \(Int(target.bounds.width))x\(Int(target.bounds.height)), "
            + "\(presented) presented, \(ok ? "saved" : "FAILED")")
    }
}
