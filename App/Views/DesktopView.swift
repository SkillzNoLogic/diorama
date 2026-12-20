import SwiftUI
import UIKit

/// Full-screen Windows desktop: the image composed by Wine's UIKit driver, plus touch and
/// hardware-keyboard input. Presented by RootView while WineSession is active.
struct DesktopScreen: View {
    @Environment(WineSession.self) private var session

    var body: some View {
        ZStack {
            Color.black.ignoresSafeArea()
            // Inside the safe area: the Dynamic Island and the home indicator would cover
            // parts of the Windows desktop otherwise.
            DesktopRepresentable(session: session)
            overlay
        }
        .statusBarHidden()
        .persistentSystemOverlays(.hidden)
    }

    @ViewBuilder private var overlay: some View {
        switch session.state {
        case .waitingForView, .starting:
            VStack(spacing: 12) {
                ProgressView().tint(.white)
                Text("Starting Windows…").foregroundStyle(.white)
            }
            .padding(24)
            .background(.black.opacity(0.6), in: RoundedRectangle(cornerRadius: 16))
        case .failed(let message):
            VStack(spacing: 12) {
                Text("Couldn't start the program").font(.headline)
                Text(message).font(.footnote).multilineTextAlignment(.center)
                Button("Close") { session.dismissAfterFailure() }.buttonStyle(.borderedProminent)
            }
            .padding(24)
            .background(.regularMaterial, in: RoundedRectangle(cornerRadius: 16))
            .padding()
        default:
            EmptyView()
        }
    }
}

private struct DesktopRepresentable: UIViewRepresentable {
    let session: WineSession

    func makeUIView(context: Context) -> WineDesktopUIView {
        let view = WineDesktopUIView()
        view.onFirstLayout = { size in session.desktopViewReady(size: size) }
        return view
    }

    func updateUIView(_ view: WineDesktopUIView, context: Context) {}
}

/// Shows the desktop image as its layer contents and turns touches into mouse input:
/// touch down = move there + left button down, drag = move with the button down, lift =
/// button up, holding still for 0.6 s = right click, two-finger pan = mouse wheel.
/// Hardware keyboard keys arrive as UIPress and are sent as PC scan codes.
final class WineDesktopUIView: UIView {
    var onFirstLayout: ((CGSize) -> Void)?
    private var reportedLayout = false
    private var displayLink: CADisplayLink?

    private var primaryTouch: UITouch?
    private var touchStart = CGPoint.zero
    private var leftDown = false
    private var longPressTimer: Timer?
    private var lastWheelY: CGFloat = 0

    static let longPressDelay: TimeInterval = 0.6
    static let longPressSlop: CGFloat = 10      // points

    override init(frame: CGRect) {
        super.init(frame: frame)
        backgroundColor = .black
        isMultipleTouchEnabled = true
        layer.magnificationFilter = .nearest    // Windows pixels stay crisp when scaled up
        layer.minificationFilter = .linear
        layer.contentsGravity = .resizeAspect   // after a rotation the desktop keeps its shape
        let pan = UIPanGestureRecognizer(target: self, action: #selector(twoFingerPan(_:)))
        pan.minimumNumberOfTouches = 2
        pan.maximumNumberOfTouches = 2
        addGestureRecognizer(pan)
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    override var canBecomeFirstResponder: Bool { true }

    override func didMoveToWindow() {
        super.didMoveToWindow()
        displayLink?.invalidate()
        displayLink = nil
        guard window != nil else { return }
        becomeFirstResponder()
        let link = CADisplayLink(target: self, selector: #selector(tick))
        link.add(to: .main, forMode: .common)
        displayLink = link
    }

    override func layoutSubviews() {
        super.layoutSubviews()
        if !reportedLayout, bounds.width > 0, bounds.height > 0 {
            reportedLayout = true
            onFirstLayout?(bounds.size)
        }
    }

    @objc private func tick() {
        DesktopDiagnostics.shared.tick(view: self)
        guard wi_display_needs_refresh() else { return }
        guard let image: CGImage = wi_display_copy_image(nil) else { return }
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        layer.contents = image
        CATransaction.commit()
    }

    // MARK: pointer

    /// View point -> desktop pixel. The image is aspect-fitted and centred in the view.
    private func desktopPoint(_ p: CGPoint) -> (Int32, Int32) {
        let size = wi_display_size()
        guard bounds.width > 0, bounds.height > 0, size.width > 0, size.height > 0 else { return (0, 0) }
        let fit = min(bounds.width / size.width, bounds.height / size.height)
        let x = (p.x - (bounds.width - size.width * fit) / 2) / fit
        let y = (p.y - (bounds.height - size.height * fit) / 2) / fit
        return (Int32(x.rounded(.down)), Int32(y.rounded(.down)))   // the driver clamps to the desktop
    }

    func sendPointer(_ p: CGPoint, _ flags: Int32, wheel: Int32 = 0) {
        let (x, y) = desktopPoint(p)
        sendPointer(desktopX: x, desktopY: y, flags, wheel: wheel)
    }

    func sendPointer(desktopX x: Int32, desktopY y: Int32, _ flags: Int32, wheel: Int32 = 0) {
        wi_display_pointer(x, y, UInt32(flags), wheel)
    }

    override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent?) {
        guard primaryTouch == nil, let touch = touches.first else { return }
        primaryTouch = touch
        touchStart = touch.location(in: self)
        sendPointer(touchStart, WINIOS_POINTER_MOVE)
        sendPointer(touchStart, WINIOS_POINTER_MOVE | WINIOS_POINTER_LEFT_DOWN)
        leftDown = true
        longPressTimer?.invalidate()
        longPressTimer = Timer.scheduledTimer(withTimeInterval: Self.longPressDelay, repeats: false) { [weak self] _ in
            MainActor.assumeIsolated { self?.longPress() }
        }
    }

    override func touchesMoved(_ touches: Set<UITouch>, with event: UIEvent?) {
        guard let touch = primaryTouch, touches.contains(touch) else { return }
        let p = touch.location(in: self)
        if hypot(p.x - touchStart.x, p.y - touchStart.y) > Self.longPressSlop { longPressTimer?.invalidate() }
        sendPointer(p, WINIOS_POINTER_MOVE)
    }

    override func touchesEnded(_ touches: Set<UITouch>, with event: UIEvent?) {
        endTouch(touches)
    }

    override func touchesCancelled(_ touches: Set<UITouch>, with event: UIEvent?) {
        endTouch(touches)
    }

    private func endTouch(_ touches: Set<UITouch>) {
        guard let touch = primaryTouch, touches.contains(touch) else { return }
        longPressTimer?.invalidate()
        primaryTouch = nil
        if leftDown {
            sendPointer(touch.location(in: self), WINIOS_POINTER_MOVE | WINIOS_POINTER_LEFT_UP)
            leftDown = false
        }
    }

    /// The finger stayed put: turn the press into a right click at that spot.
    private func longPress() {
        guard primaryTouch != nil, leftDown else { return }
        sendPointer(touchStart, WINIOS_POINTER_MOVE | WINIOS_POINTER_LEFT_UP)
        leftDown = false
        sendPointer(touchStart, WINIOS_POINTER_MOVE | WINIOS_POINTER_RIGHT_DOWN)
        sendPointer(touchStart, WINIOS_POINTER_MOVE | WINIOS_POINTER_RIGHT_UP)
        UIImpactFeedbackGenerator(style: .medium).impactOccurred()
    }

    @objc private func twoFingerPan(_ pan: UIPanGestureRecognizer) {
        let y = pan.translation(in: self).y
        switch pan.state {
        case .began:
            lastWheelY = y
        case .changed:
            // 120 wheel units (one notch) per 24 points of travel; content follows the fingers.
            let notches = Int32((y - lastWheelY) / 24)
            if notches != 0 {
                lastWheelY += CGFloat(notches) * 24
                sendPointer(pan.location(in: self), WINIOS_POINTER_MOVE | WINIOS_POINTER_WHEEL, wheel: notches * 120)
            }
        default:
            break
        }
    }

    // MARK: hardware keyboard

    override func pressesBegan(_ presses: Set<UIPress>, with event: UIPressesEvent?) {
        if !sendKeys(presses, up: false) { super.pressesBegan(presses, with: event) }
    }

    override func pressesEnded(_ presses: Set<UIPress>, with event: UIPressesEvent?) {
        if !sendKeys(presses, up: true) { super.pressesEnded(presses, with: event) }
    }

    override func pressesCancelled(_ presses: Set<UIPress>, with event: UIPressesEvent?) {
        if !sendKeys(presses, up: true) { super.pressesCancelled(presses, with: event) }
    }

    private func sendKeys(_ presses: Set<UIPress>, up: Bool) -> Bool {
        var handled = false
        for press in presses {
            guard let key = press.key, let scan = ScanCode.from(hidUsage: key.keyCode.rawValue) else { continue }
            var flags: Int32 = up ? WINIOS_KEY_UP : 0
            if scan.extended { flags |= WINIOS_KEY_EXTENDED }
            wi_display_key(UInt32(scan.code), UInt32(flags))
            handled = true
        }
        return handled
    }
}

/// USB HID keyboard usage (page 7) -> PC scan code set 1, as Windows expects in WM_KEYDOWN.
enum ScanCode {
    private static let table: [Int: UInt16] = {
        var t: [Int: UInt16] = [:]
        let letters: [UInt16] = [0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32,
                                 0x31, 0x18, 0x19, 0x10, 0x13, 0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C]
        for (i, s) in letters.enumerated() { t[0x04 + i] = s }                 // a-z
        for i in 0..<10 { t[0x1E + i] = UInt16(0x02 + i) }                     // 1-9, 0
        let misc: [UInt16] = [0x1C, 0x01, 0x0E, 0x0F, 0x39, 0x0C, 0x0D, 0x1A, 0x1B, 0x2B, 0x2B, 0x27, 0x28,
                              0x29, 0x33, 0x34, 0x35, 0x3A]                    // Enter ... CapsLock
        for (i, s) in misc.enumerated() { t[0x28 + i] = s }
        for i in 0..<10 { t[0x3A + i] = UInt16(0x3B + i) }                     // F1-F10
        t[0x44] = 0x57; t[0x45] = 0x58                                         // F11, F12
        let e: UInt16 = 0x100                                                  // 0xE0 prefix
        t[0x46] = e | 0x37; t[0x47] = 0x46                                     // PrintScreen, ScrollLock
        let nav: [UInt16] = [0x52, 0x47, 0x49, 0x53, 0x4F, 0x51, 0x4D, 0x4B, 0x50, 0x48]
        for (i, s) in nav.enumerated() { t[0x49 + i] = e | s }                 // Insert ... Up
        t[0x53] = 0x45; t[0x54] = e | 0x35; t[0x55] = 0x37; t[0x56] = 0x4A; t[0x57] = 0x4E; t[0x58] = e | 0x1C
        let keypad: [UInt16] = [0x4F, 0x50, 0x51, 0x4B, 0x4C, 0x4D, 0x47, 0x48, 0x49, 0x52, 0x53]
        for (i, s) in keypad.enumerated() { t[0x59 + i] = s }                  // keypad 1-9, 0, .
        t[0x64] = 0x56; t[0x65] = e | 0x5D                                     // non-US \, Menu
        t[0xE0] = 0x1D; t[0xE1] = 0x2A; t[0xE2] = 0x38; t[0xE3] = e | 0x5B     // left Ctrl Shift Alt Win
        t[0xE4] = e | 0x1D; t[0xE5] = 0x36; t[0xE6] = e | 0x38; t[0xE7] = e | 0x5C
        return t
    }()

    static func from(hidUsage: Int) -> (code: UInt8, extended: Bool)? {
        guard let v = table[hidUsage] else { return nil }
        return (UInt8(v & 0xFF), v & 0x100 != 0)
    }
}

/// Launch-argument driven checks for device runs without a person at the phone
/// (scripts/device-jit-test.sh):
///   -wine-tap=<x>,<y>@<s>[;…]   left click at desktop pixel x,y, s seconds after the Windows
///                               desktop started (goes through the same code as a real touch,
///                               from the view's pointer path on)
///   -wine-rtap=<x>,<y>@<s>[;…]  right click
///   -wine-key=<hex scan>@<s>[;…] press and release a key (PC scan code, e.g. 1c = Enter)
///   -wine-shot=<s>[,<s>…]       save the desktop image to Documents/desktop-<n>.png
@MainActor
final class DesktopDiagnostics {
    static let shared = DesktopDiagnostics()

    private struct Action { var time: Double; var run: (WineDesktopUIView) -> Void }
    private var actions: [Action] = []
    private var runningSince: Date?
    private var loggedRunning = false

    private init() {
        let args = ProcessInfo.processInfo.arguments
        func values(_ name: String, separator: Character) -> [Substring] {
            args.filter { $0.hasPrefix("-\(name)=") }
                .flatMap { $0.dropFirst(name.count + 2).split(separator: separator) }
        }
        func clicks(_ name: String, down: Int32, up: Int32) {
            for spec in values(name, separator: ";") {
                let parts = spec.split(separator: "@")
                let xy = parts.first?.split(separator: ",").compactMap { Int32($0) } ?? []
                guard parts.count == 2, xy.count == 2, let t = Double(parts[1]) else { continue }
                actions.append(Action(time: t) { view in
                    DiagnosticReport.log("desktop: synthetic \(name) at \(xy[0]),\(xy[1])")
                    view.sendPointer(desktopX: xy[0], desktopY: xy[1], WINIOS_POINTER_MOVE)
                    view.sendPointer(desktopX: xy[0], desktopY: xy[1], WINIOS_POINTER_MOVE | down)
                })
                actions.append(Action(time: t + 0.12) { view in
                    view.sendPointer(desktopX: xy[0], desktopY: xy[1], WINIOS_POINTER_MOVE | up)
                })
            }
        }
        clicks("wine-tap", down: WINIOS_POINTER_LEFT_DOWN, up: WINIOS_POINTER_LEFT_UP)
        clicks("wine-rtap", down: WINIOS_POINTER_RIGHT_DOWN, up: WINIOS_POINTER_RIGHT_UP)
        for spec in values("wine-key", separator: ";") {
            let parts = spec.split(separator: "@")
            guard parts.count == 2, let scan = UInt32(parts[0], radix: 16), let t = Double(parts[1]) else { continue }
            actions.append(Action(time: t) { _ in
                DiagnosticReport.log(String(format: "desktop: synthetic key scan 0x%02x", scan))
                wi_display_key(scan, 0)
            })
            actions.append(Action(time: t + 0.08) { _ in wi_display_key(scan, UInt32(WINIOS_KEY_UP)) })
        }
        // Images from an earlier run would otherwise be pulled as this run's evidence.
        let documents = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask)[0]
        for n in 1...9 { try? FileManager.default.removeItem(at: documents.appendingPathComponent("desktop-\(n).png")) }
        for (n, spec) in values("wine-shot", separator: ",").enumerated() {
            guard let t = Double(spec) else { continue }
            actions.append(Action(time: t) { _ in
                let url = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask)[0]
                    .appendingPathComponent("desktop-\(n + 1).png")
                let rc = wi_display_save_png(url.path)
                let s = wi_display_get_stats()
                DiagnosticReport.log(String(format: "desktop: shot %d -> %@ rc %d (presents %lu, %.1f ms in present, images %lu)",
                                            n + 1, url.lastPathComponent, rc, s.presents, s.present_seconds * 1000, s.images))
            })
        }
        actions.sort { $0.time < $1.time }
    }

    /// Called every frame by the desktop view.
    func tick(view: WineDesktopUIView) {
        guard wi_display_running() else { return }
        if runningSince == nil { runningSince = Date() }
        if !loggedRunning {
            loggedRunning = true
            let s = wi_display_get_stats()
            let size = wi_display_size()
            DiagnosticReport.log(String(format: "desktop: running, %dx%d, first present +%.3f s", Int(size.width),
                                        Int(size.height), s.first_present_time))
        }
        let elapsed = Date().timeIntervalSince(runningSince!)
        while let next = actions.first, next.time <= elapsed {
            actions.removeFirst()
            next.run(view)
        }
    }
}
