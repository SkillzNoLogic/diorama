import ObjectiveC
import UIKit

/// Pointer lock (UIViewController.prefersPointerLocked): iPadOS hides its pointer and keeps
/// it in the app while a captured game runs, so GCMouse deltas are the only mouse input.
/// iOS honours it only on an iPad, with the app full screen (not in Slide Over / Split View /
/// Stage Manager windows that don't fill the screen). On an iPhone there is no system pointer
/// and the request does nothing: GCMouse delivers motion there without it (not measured yet).
///
/// The desktop is a SwiftUI full-screen cover whose hosting controller we don't own, so the
/// getter is exchanged on UIViewController once: every controller answers `wanted`, and the
/// system asks the one at the top of the window (or its childViewControllerForPointerLock).
@MainActor
enum PointerLock {
    private(set) static var wanted = false
    private static var installed = false

    static func set(_ on: Bool) {
        install()
        guard on != wanted else { return }
        wanted = on
        for scene in UIApplication.shared.connectedScenes {
            guard let ws = scene as? UIWindowScene else { continue }
            for window in ws.windows {
                var vc = window.rootViewController
                while let c = vc {
                    c.setNeedsUpdateOfPrefersPointerLocked()
                    vc = c.presentedViewController
                }
            }
        }
    }

    /// What the system granted (false on an iPhone).
    static var isLocked: Bool {
        UIApplication.shared.connectedScenes.compactMap { ($0 as? UIWindowScene)?.pointerLockState?.isLocked }.contains(true)
    }

    private static func install() {
        guard !installed else { return }
        installed = true
        let cls: AnyClass = UIViewController.self
        guard let original = class_getInstanceMethod(cls, #selector(getter: UIViewController.prefersPointerLocked)),
              let replacement = class_getInstanceMethod(cls, #selector(getter: UIViewController.wi_prefersPointerLocked)) else { return }
        method_exchangeImplementations(original, replacement)
        NotificationCenter.default.addObserver(forName: UIPointerLockState.didChangeNotification, object: nil, queue: .main) { _ in
            MainActor.assumeIsolated { InputSystem.shared.log("input: pointer lock \(PointerLock.isLocked ? "granted" : "not granted / released")") }
        }
    }
}

extension UIViewController {
    @objc var wi_prefersPointerLocked: Bool { MainActor.assumeIsolated { PointerLock.wanted } }
}
