import UIKit

/// The app delegate exists for two things SwiftUI's App can't do: saying which interface
/// orientations are allowed right now, and hearing that the app is about to be terminated.
final class AppDelegate: NSObject, UIApplicationDelegate {
    func application(_ application: UIApplication,
                     supportedInterfaceOrientationsFor window: UIWindow?) -> UIInterfaceOrientationMask {
        OrientationLock.mask
    }
}

/// The Windows desktop can ask for landscape or portrait while it is on screen (a 1024 x 768
/// desktop is unreadable in a portrait phone). Without a lock the app rotates as Info.plist
/// allows.
@MainActor
enum OrientationLock {
    static var unlocked: UIInterfaceOrientationMask {
        UIDevice.current.userInterfaceIdiom == .pad ? .all : .allButUpsideDown
    }
    private(set) static var mask: UIInterfaceOrientationMask = unlocked

    /// nil removes the lock. Rotates the interface now if it isn't in an allowed orientation.
    static func set(_ lock: UIInterfaceOrientationMask?) {
        let new = lock ?? unlocked
        guard new != mask else { return }
        mask = new
        for case let scene as UIWindowScene in UIApplication.shared.connectedScenes {
            for window in scene.windows {
                // The presented controller (the desktop cover) is the one UIKit asks.
                var controller = window.rootViewController
                while let c = controller {
                    c.setNeedsUpdateOfSupportedInterfaceOrientations()
                    controller = c.presentedViewController
                }
            }
            scene.requestGeometryUpdate(.iOS(interfaceOrientations: new)) { error in
                // iPad multitasking and some devices refuse: the desktop is then letterboxed.
                NSLog("WiniOS: orientation request refused: %@", error.localizedDescription)
            }
        }
    }
}
