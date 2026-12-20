import SwiftUI
import UIKit

/// Launch arguments for looking at the app's own screens without a person at the device
/// (the Windows desktop has its own: -wine-shot= and friends in DesktopView.swift):
///   -ui-open=<bottle name or id>   start on that bottle's screen
///   -ui-show=about|new-bottle|jit|logs|import:<path in Documents>|desktop-demo[:<screen>]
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
            DispatchQueue.main.asyncAfter(deadline: .now() + 2.0) { MainActor.assumeIsolated { logDesktopHits() } }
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
