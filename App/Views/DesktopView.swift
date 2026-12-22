import SwiftUI
import UIKit

/// Full-screen Windows desktop: the image composed by Wine's UIKit driver, plus touch and
/// hardware-keyboard input, and the iOS keyboard on request (DesktopKeyboard.swift).
/// Presented by RootView while WineSession is active.
///
/// The keyboard doesn't resize the desktop (a shrunken desktop is unreadable): the view keeps
/// its place in the safe area and DesktopContainerView slides the desktop up under it.
struct DesktopScreen: View {
    @Environment(WineSession.self) private var session
    @State private var viewSize = CGSize.zero

    var body: some View {
        ZStack {
            Color.black.ignoresSafeArea()
            // Inside the safe area: the Dynamic Island and the home indicator would cover
            // parts of the Windows desktop otherwise.
            DesktopRepresentable(session: session)
                .background(GeometryReader { geometry in
                    Color.clear
                        .onAppear { viewSize = geometry.size }
                        .onChange(of: geometry.size) { _, new in viewSize = new }
                })
                // The session menu is an overlay sized to itself, so it takes touches only
                // where it is drawn; everything else goes to the desktop.
                .overlay(alignment: .top) {
                    if session.state == .running { SessionMenu(container: viewSize) }
                }
                // touch controls, PC keyboard, Input Builder (App/Input, docs/m4/input.md)
                .overlay(alignment: .topLeading) {
                    if session.state == .running { InputSessionMenu().environment(InputSystem.shared) }
                }
            overlay
        }
        .ignoresSafeArea(.keyboard)     // the desktop is slid, not squeezed: DesktopContainerView
        .statusBarHidden()
        .persistentSystemOverlays(.hidden)
    }

    @ViewBuilder private var overlay: some View {
        switch session.state {
        case .waitingForView, .starting:
            VStack(spacing: 12) {
                ProgressView().tint(.white)
                if let title = session.request?.title { Text(title).font(.headline).foregroundStyle(.white) }
                Text(session.statusText).foregroundStyle(.white)
            }
            .padding(24)
            .background(.black.opacity(0.6), in: RoundedRectangle(cornerRadius: 16))
        case .failed(let message):
            VStack(spacing: 12) {
                Text("Couldn't start the program").font(.headline)
                Text(verbatim: message).font(.footnote).multilineTextAlignment(.center).lineLimit(10)
                Button("Close") { session.dismissAfterFailure() }.buttonStyle(.borderedProminent)
            }
            .padding(24)
            .background(.regularMaterial, in: RoundedRectangle(cornerRadius: 16))
            .padding()
        case .ended:
            // The last frame stays, dimmed; the dimming takes the touches. One way on.
            ZStack {
                Color.black.opacity(0.55).ignoresSafeArea()
                VStack(spacing: 14) {
                    Text(verbatim: EndScreenPolicy.title(programName: session.request?.title, crashed: session.endCrashStatus != nil))
                        .font(.title3.weight(.semibold)).multilineTextAlignment(.center)
                    if let status = session.endCrashStatus {
                        Text(verbatim: ProgramCrash.reason(status: status))
                            .font(.subheadline).multilineTextAlignment(.center)
                    }
                    if !session.canContinue {
                        Text("Diorama has to restart before it can run another program.")
                            .font(.subheadline).foregroundStyle(.secondary).multilineTextAlignment(.center)
                    }
                    if let note = session.endNote {
                        Text(verbatim: note).font(.caption2.monospaced()).foregroundStyle(.secondary).lineLimit(4)
                    }
                    Button { if session.canContinue { session.returnToBottles() } else { session.closeApp() } } label: {
                        Text(session.canContinue ? "Back to Bottles" : "Close Diorama").fontWeight(.semibold).frame(maxWidth: .infinity)
                    }
                    .buttonStyle(.borderedProminent)
                    .controlSize(.large)
                    .padding(.top, 4)
                }
                .padding(24)
                .frame(maxWidth: 340)
                .background(.regularMaterial, in: RoundedRectangle(cornerRadius: 20))
                .padding()
            }
        default:
            if session.isEnding {
                ZStack {
                    Color.black.opacity(0.55).ignoresSafeArea()
                    VStack(spacing: 12) {
                        ProgressView().tint(.white)
                        Text("Ending…").foregroundStyle(.white)
                    }
                }
            }
        }
    }
}

/// The desktop's own controls: a small capsule at the top (drag it out of the way) with a
/// keyboard button, which shows and hides the iOS keyboard, and a menu of four actions.
/// Touch and hardware-keyboard handling stay in WineDesktopUIView.
private struct SessionMenu: View {
    @Environment(WineSession.self) private var session
    let container: CGSize
    @State private var expanded = false
    @State private var position = CGSize.zero
    @GestureState private var drag = CGSize.zero
    @State private var confirmEnd = false

    private var title: String { session.request?.title ?? "Windows program" }

    private func clamped(_ offset: CGSize) -> CGSize {
        let halfWidth = max(container.width / 2 - 54, 0)
        return CGSize(width: min(max(offset.width, -halfWidth), halfWidth),
                      height: min(max(offset.height, 0), max(container.height - 40, 0)))
    }

    var body: some View {
        VStack(spacing: 6) {
            HStack(spacing: 0) {
                Button {
                    NotificationCenter.default.post(name: WineDesktopUIView.toggleKeyboard, object: nil)
                } label: {
                    Image(systemName: session.softwareKeyboardShown ? "keyboard.chevron.compact.down" : "keyboard")
                        .font(.system(size: 14, weight: .semibold))
                        .foregroundStyle(.white)
                        .frame(width: 48, height: 28)
                        .contentShape(Rectangle())
                }
                .buttonStyle(.plain)
                .accessibilityLabel(session.softwareKeyboardShown ? "Hide keyboard" : "Show keyboard")
                Rectangle().fill(.white.opacity(0.35)).frame(width: 1, height: 16)
                Button {
                    expanded.toggle()
                } label: {
                    Image(systemName: expanded ? "chevron.up" : "ellipsis")
                        .font(.system(size: 13, weight: .bold))
                        .foregroundStyle(.white)
                        .frame(width: 48, height: 28)
                        .contentShape(Rectangle())
                }
                .buttonStyle(.plain)
                .accessibilityLabel("Session menu")
            }
            .background(.black.opacity(0.55), in: Capsule())
            .overlay(Capsule().strokeBorder(.white.opacity(0.35), lineWidth: 1))
            .opacity(expanded || session.softwareKeyboardShown ? 1 : 0.6)
            .padding(4)                              // a bigger target than the drawing
            .contentShape(Rectangle())
            .highPriorityGesture(
                DragGesture(minimumDistance: 8)
                    .updating($drag) { value, state, _ in state = value.translation }
                    .onEnded { value in
                        position = clamped(CGSize(width: position.width + value.translation.width,
                                                  height: position.height + value.translation.height))
                    })
            if expanded { panel }
        }
        .offset(clamped(CGSize(width: position.width + drag.width, height: position.height + drag.height)))
        .confirmationDialog("End \(title)?", isPresented: $confirmEnd, titleVisibility: .visible) {
            Button("End Session", role: .destructive) { session.endSession() }
            Button("Cancel", role: .cancel) {}
        } message: {
            Text(wi_wine_slot_count() > 1 ? "The Windows program stops at once and unsaved changes are lost."
                 : "The Windows program stops at once and unsaved changes are lost. Diorama closes with it: one Windows session per app launch.")
        }
        .onChange(of: confirmEnd) { _, showing in
            // The dialog took the keyboard focus away from the desktop.
            if !showing { NotificationCenter.default.post(name: WineDesktopUIView.refocus, object: nil) }
        }
    }

    private var panel: some View {
        VStack(alignment: .leading, spacing: 0) {
            Text(title).font(.caption).foregroundStyle(.secondary).lineLimit(1)
                .padding(.horizontal, 14).padding(.top, 10).padding(.bottom, 4)
            action("Close Window", "xmark.square") {
                expanded = false
                session.sendCloseWindow()
            }
            Divider()
            action("Crosshair", "scope", checked: session.crosshair) {
                expanded = false
                session.setCrosshair(!session.crosshair)
            }
            if session.crosshair {
                HStack(spacing: 0) {
                    Text("Height").font(.subheadline).foregroundStyle(.secondary)
                    Spacer(minLength: 0)
                    nudge("chevron.up", "Move crosshair up", -1)
                    nudge("chevron.down", "Move crosshair down", 1)
                }
                .padding(.leading, 14).padding(.trailing, 6).padding(.bottom, 4)
            }
            Divider()
            action("Hide Desktop", "rectangle.on.rectangle") {
                expanded = false
                session.hideDesktop()
            }
            Divider()
            action("End Session…", "power", destructive: true) {
                expanded = false
                confirmEnd = true
            }
        }
        .frame(width: 210)
        .background(.regularMaterial, in: RoundedRectangle(cornerRadius: 12))
    }

    private func nudge(_ symbol: String, _ label: String, _ steps: Double) -> some View {
        Button { session.moveCrosshair(down: steps) } label: {
            Image(systemName: symbol).font(.system(size: 14, weight: .semibold))
                .frame(width: 44, height: 36).contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .buttonRepeatBehavior(.enabled)
        .accessibilityLabel(label)
    }

    /// `checked`: an on/off entry, with a check mark while it is on.
    private func action(_ title: String, _ symbol: String, destructive: Bool = false, checked: Bool? = nil,
                        _ run: @escaping () -> Void) -> some View {
        Button(role: destructive ? .destructive : nil, action: run) {
            HStack {
                Label(title, systemImage: symbol)
                Spacer(minLength: 0)
                if checked == true { Image(systemName: "checkmark").font(.footnote.weight(.semibold)) }
            }
                .padding(.horizontal, 14).padding(.vertical, 11)
                .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .foregroundStyle(destructive ? Color.red : Color.primary)
        .accessibilityValue(checked.map { $0 ? "On" : "Off" } ?? "")
    }
}

private struct DesktopRepresentable: UIViewRepresentable {
    let session: WineSession

    func makeUIView(context: Context) -> DesktopContainerView {
        let view = DesktopContainerView()
        view.desktop.onLayout = { size in session.desktopViewReady(size: size) }
        return view
    }

    func updateUIView(_ view: DesktopContainerView, context: Context) {}
}

/// Holds the desktop view at its own size and moves it up while the keyboard covers the
/// place the user last touched (KeyboardSlide in Models/KeyboardInput.swift): same image,
/// same scale, same touch mapping as with the keyboard down, only higher. What leaves at the
/// top is clipped; the strip that opens at the bottom is behind the keyboard.
final class DesktopContainerView: UIView {
    let desktop = WineDesktopUIView()
    /// The keyboard's frame (with its bar) in screen coordinates, nil while it is away.
    private var keyboardFrame: CGRect?
    private var slide: CGFloat = 0
    private var slideKey = CGRect.null
    private var loggedKey = CGRect.null

    override init(frame: CGRect) {
        super.init(frame: frame)
        backgroundColor = .black
        clipsToBounds = true
        addSubview(desktop)
        InputOverlayView.attach(to: self, desktop: desktop)     // touch controls over the desktop (App/Input)
        let center = NotificationCenter.default
        center.addObserver(forName: UIResponder.keyboardWillChangeFrameNotification, object: nil, queue: .main) { [weak self] note in
            let frame = (note.userInfo?[UIResponder.keyboardFrameEndUserInfoKey] as? NSValue)?.cgRectValue
            let duration = note.userInfo?[UIResponder.keyboardAnimationDurationUserInfoKey] as? Double ?? 0.25
            let curve = note.userInfo?[UIResponder.keyboardAnimationCurveUserInfoKey] as? UInt ?? 7
            MainActor.assumeIsolated { self?.keyboardChanged(frame, duration: duration, curve: curve) }
        }
        center.addObserver(forName: UIResponder.keyboardWillHideNotification, object: nil, queue: .main) { [weak self] note in
            let duration = note.userInfo?[UIResponder.keyboardAnimationDurationUserInfoKey] as? Double ?? 0.25
            let curve = note.userInfo?[UIResponder.keyboardAnimationCurveUserInfoKey] as? UInt ?? 7
            MainActor.assumeIsolated { self?.keyboardChanged(nil, duration: duration, curve: curve) }
        }
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    private func keyboardChanged(_ frame: CGRect?, duration: Double, curve: UInt) {
        keyboardFrame = frame
        guard window != nil else { return }
        // Move with the keyboard.
        UIView.animate(withDuration: duration, delay: 0,
                       options: [UIView.AnimationOptions(rawValue: curve << 16), .beginFromCurrentState]) {
            self.place()
        }
    }

    override func layoutSubviews() {
        super.layoutSubviews()
        place()
    }

    /// How much of this view's bottom the keyboard covers.
    private var keyboardOverlap: CGFloat {
        guard let keyboardFrame, let window, bounds.height > 0 else { return 0 }
        let top = convert(keyboardFrame, from: window.screen.coordinateSpace).minY
        return min(max(bounds.maxY - top, 0), bounds.height)
    }

    private func place() {
        let overlap = keyboardOverlap
        // The slide is decided when the keyboard or the view changes, not at every touch:
        // the desktop must not move under a finger.
        let key = CGRect(x: overlap, y: 0, width: bounds.width, height: bounds.height)
        if key != slideKey {
            slideKey = key
            slide = CGFloat(KeyboardSlide.amount(viewHeight: Double(bounds.height), overlap: Double(overlap),
                                                 interestY: desktop.pointOfInterestY(viewSize: bounds.size)))
        }
        desktop.bounds = CGRect(origin: .zero, size: bounds.size)
        desktop.center = CGPoint(x: bounds.midX, y: bounds.midY - slide)
        let logKey = CGRect(x: overlap, y: slide, width: bounds.width, height: bounds.height)
        if logKey != loggedKey, desktop.logLayout(keyboardOverlap: overlap, slide: slide) { loggedKey = logKey }
    }
}

/// Shows the desktop image as its layer contents and turns touches into mouse input:
/// touch down = move there + left button down, drag = move with the button down, lift =
/// button up, holding still for 0.6 s = right click, two-finger pan = mouse wheel.
/// Hardware keyboard keys arrive as UIPress and are sent as PC scan codes. The iOS keyboard
/// is a separate object (`keyboard`) with its own responder: this view never asks for it.
final class WineDesktopUIView: UIView {
    /// Called after every layout with a non-empty size. The session starts Wine on the
    /// first one that has the orientation the desktop asked for, and ignores the rest.
    var onLayout: ((CGSize) -> Void)?
    private var displayLink: CADisplayLink?
    private var filterKey = CGSize.zero
    private let crosshair = CrosshairLayer()        // the session menu's crosshair (Crosshair.swift)
    private var crosshairLogged = false
    private var framesWithoutImage = 0
    /// Posted when something else (a dialog) had the keyboard focus and gave it up.
    static let refocus = Notification.Name("WineDesktopUIView.refocus")
    /// Posted by the session capsule's keyboard button.
    static let toggleKeyboard = Notification.Name("WineDesktopUIView.toggleKeyboard")
    /// The on-screen keyboard (DesktopKeyboard.swift).
    let keyboard = DesktopKeyboard()
    /// The last place a pointer event went, as a desktop pixel row (it stays right through a
    /// rotation): what has to stay in view when the keyboard comes up.
    private var pointOfInterestDesktopY: Int32?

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
        NotificationCenter.default.addObserver(forName: Self.refocus, object: nil, queue: .main) { [weak self] _ in
            MainActor.assumeIsolated { if self?.window != nil { self?.becomeFirstResponder() } }
        }
        keyboard.attach(to: self)
        layer.addSublayer(crosshair)
        MetalLayerHost.attach(to: self)     // Vulkan/Direct3D output of Windows programs (docs/m4/graphics.md)
        keyboard.onVisibilityChange = { shown in WineSession.shared.softwareKeyboardShown = shown }
        NotificationCenter.default.addObserver(forName: Self.toggleKeyboard, object: nil, queue: .main) { [weak self] _ in
            MainActor.assumeIsolated { if self?.window != nil { self?.keyboard.toggle() } }
        }
    }

    required init?(coder: NSCoder) { fatalError("not used") }

    override var canBecomeFirstResponder: Bool { true }

    override func didMoveToWindow() {
        super.didMoveToWindow()
        displayLink?.invalidate()
        displayLink = nil
        keyboard.syncVisibility()
        guard window != nil else { return }
        becomeFirstResponder()
        let link = CADisplayLink(target: self, selector: #selector(tick))
        link.add(to: .main, forMode: .common)
        displayLink = link
    }

    override func layoutSubviews() {
        super.layoutSubviews()
        if bounds.width > 0, bounds.height > 0 { onLayout?(bounds.size) }
        updateFilters()
    }

    /// One line per change of a running desktop's place (the keyboard coming and going, a
    /// rotation): where the image is drawn and how far it is slid up, for checks without a
    /// person at the phone. Called by DesktopContainerView; false if there is no desktop yet.
    func logLayout(keyboardOverlap: CGFloat, slide: CGFloat) -> Bool {
        let size = wi_display_size()
        guard wi_display_running(), size.width > 0, size.height > 0, bounds.width > 0, bounds.height > 0 else { return false }
        let fit = min(bounds.width / size.width, bounds.height / size.height)
        let interest = pointOfInterestY(viewSize: bounds.size).map { String(format: "%.0f", $0) } ?? "none"
        DiagnosticReport.log(String(format: "desktop: view %.0fx%.0f pt, keyboard %@, %dx%d image drawn %.0fx%.0f pt at %.0f,%.0f, "
                                        + "slid up %.0f pt (keyboard covers %.0f pt, point of interest y %@)",
                                    bounds.width, bounds.height, keyboardOverlap > 0 ? "up" : "down",
                                    Int(size.width), Int(size.height), size.width * fit, size.height * fit,
                                    (bounds.width - size.width * fit) / 2, (bounds.height - size.height * fit) / 2,
                                    slide, keyboardOverlap, interest))
        return true
    }

    /// Where the last pointer event went, from the top of a view of that size (the inverse
    /// of desktopPoint). nil before the first one.
    func pointOfInterestY(viewSize: CGSize) -> Double? {
        let size = wi_display_size()
        guard let row = pointOfInterestDesktopY, size.width > 0, size.height > 0, viewSize.width > 0, viewSize.height > 0 else { return nil }
        let fit = min(viewSize.width / size.width, viewSize.height / size.height)
        return Double((viewSize.height - size.height * fit) / 2 + min(max(CGFloat(row), 0), size.height) * fit)
    }

    /// A desktop shown at a whole number of screen pixels per Windows pixel stays crisp with
    /// nearest-neighbour (the 1:1 "fit" modes). A fixed-size desktop scaled by 1.49 would
    /// get uneven pixel columns that way: it is filtered instead.
    private func updateFilters() {
        let size = wi_display_size()
        guard size.width > 0, size.height > 0, bounds.width > 0, bounds.height > 0 else { return }
        let key = CGSize(width: size.width * 10000 + bounds.width, height: size.height * 10000 + bounds.height)
        guard key != filterKey else { return }
        filterKey = key
        let pixelsPerWindowsPixel = min(bounds.width / size.width, bounds.height / size.height) * (window?.screen.scale ?? 3)
        let whole = pixelsPerWindowsPixel >= 1 && abs(pixelsPerWindowsPixel - pixelsPerWindowsPixel.rounded()) < 0.02
        layer.magnificationFilter = whole ? .nearest : .linear
        layer.minificationFilter = whole ? .linear : .trilinear
    }

    /// In the middle of the game's picture: its Direct3D/Vulkan surface if it has one (a game in a
    /// window need not be in the middle of the desktop), else the whole desktop.
    private func updateCrosshair() {
        let session = WineSession.shared
        let show = session.crosshair && session.state == .running
        if crosshair.isHidden == show { crosshair.isHidden = !show }
        guard show else { crosshairLogged = false; return }
        let surface = MetalLayerHost.gameFrame(in: self)
        let size = wi_display_size()
        let fit = size.width > 0 && size.height > 0 ? min(bounds.width / size.width, bounds.height / size.height) : 0
        let desktop = bounds.insetBy(dx: (bounds.width - size.width * fit) / 2, dy: (bounds.height - size.height * fit) / 2)
        let area = surface ?? desktop
        let center = CGPoint(x: area.midX, y: area.midY + area.height * session.crosshairHeight)
        if crosshair.position != center { crosshair.position = center; crosshairLogged = false }
        if !crosshairLogged {
            crosshairLogged = true
            DiagnosticReport.log(String(format: "crosshair: on at %.1f,%.1f in a view of %.0fx%.0f pt (middle of the %@)",
                                        center.x, center.y, bounds.width, bounds.height, surface == nil ? "desktop" : "game's surface"))
        }
    }

    @objc private func tick() {
        DesktopDiagnostics.shared.tick(view: self)
        updateCrosshair()
        if layer.contents == nil {
            // A view that joins a running desktop (the cover was closed and reopened) has
            // to fetch the image itself: nothing may change on the Windows side for a while.
            framesWithoutImage += 1
            guard wi_display_needs_refresh() || framesWithoutImage % 20 == 1 else { return }
        } else {
            guard wi_display_needs_refresh() else { return }
        }
        guard let image: CGImage = wi_display_copy_image(nil) else { return }
        updateFilters()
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
        guard WineSession.shared.state != .ended else { return }     // nobody is listening any more
        pointOfInterestDesktopY = y      // touches and -wine-tap alike
        InputSystem.shared.desktopPointer(x: x, y: y, flags: flags, wheel: wheel)    // through the input hub
    }

    override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent?) {
        guard primaryTouch == nil, let touch = touches.first, InputSystem.shared.acceptsDesktopTouch(touch) else { return }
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
        if !Self.sendKeys(presses, up: false) { super.pressesBegan(presses, with: event) }
    }

    override func pressesEnded(_ presses: Set<UIPress>, with event: UIPressesEvent?) {
        if !Self.sendKeys(presses, up: true) { super.pressesEnded(presses, with: event) }
    }

    override func pressesCancelled(_ presses: Set<UIPress>, with event: UIPressesEvent?) {
        if !Self.sendKeys(presses, up: true) { super.pressesCancelled(presses, with: event) }
    }

    /// Also used by the on-screen keyboard's responder, so that a hardware keyboard works
    /// the same while that one has the focus.
    static func sendKeys(_ presses: Set<UIPress>, up: Bool) -> Bool {
        guard WineSession.shared.state != .ended else { return false }
        var handled = false
        for press in presses {
            // through the input hub (GCKeyboard takes over when it delivers keys: HardwareInput.swift)
            guard let key = press.key, InputSystem.shared.hardware.uiPress(usage: key.keyCode.rawValue, down: !up) else { continue }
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
///   -wine-type=<text>@<s>[;…]   type text through the on-screen keyboard's own path (insertText /
///                               deleteBackward, one character every 40 ms). \n Return, \b Backspace,
///                               \t Tab, \\ backslash, \xHH any character (\x3b = ;)
///   -wine-chord=<mods>+<key>@<s>[;…]  arm the accessory bar's modifiers (ctrl, alt, shift) and press
///                               a key: ctrl+s@9, alt+f@9, ctrl+shift+s@12, alt+f4@20, ctrl+home@5, f5@6
///   -wine-keyboard=<s>[,<s>…]   show the iOS keyboard (as the capsule's keyboard button does)
///   -wine-keyboard-hide=<s>[,<s>…]  hide it
///   -wine-end=<s>[,<s>…]        End Session of the session menu, without the question
/// (-wine-type and -wine-chord work with the keyboard hidden too. TypeCommand / ChordCommand in
/// Models/KeyboardInput.swift parse them.)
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
                InputSystem.shared.driverKey(scan, flags: 0, source: .script)
            })
            actions.append(Action(time: t + 0.08) { _ in InputSystem.shared.driverKey(scan, flags: UInt32(WINIOS_KEY_UP), source: .script) })
        }
        for argument in args where argument.hasPrefix("-wine-type=") {
            for command in TypeCommand.parse(String(argument.dropFirst("-wine-type=".count))) {
                actions.append(Action(time: command.time - 0.001) { _ in
                    DiagnosticReport.log("desktop: synthetic type \(command.items)")
                })
                var time = command.time
                for item in command.items {
                    switch item {
                    case .text(let text):
                        for character in text {
                            actions.append(Action(time: time) { view in view.keyboard.insertText(String(character)) })
                            time += 0.04
                        }
                    case .backspace:
                        actions.append(Action(time: time) { view in view.keyboard.deleteBackward() })
                        time += 0.04
                    }
                }
            }
        }
        for argument in args where argument.hasPrefix("-wine-chord=") {
            let value = String(argument.dropFirst("-wine-chord=".count))
            let chords = ChordCommand.parse(value)
            if chords.count != value.split(separator: ";").count {
                DiagnosticReport.log("desktop: -wine-chord=\(value): \(chords.count) of \(value.split(separator: ";").count) entries understood")
            }
            for chord in chords {
                actions.append(Action(time: chord.time) { view in
                    DiagnosticReport.log("desktop: synthetic chord \(chord.modifiers.map(\.rawValue)) + \(chord.key)")
                    view.keyboard.perform(chord)
                })
            }
        }
        for spec in values("wine-keyboard", separator: ",") {
            guard let t = Double(spec) else { continue }
            actions.append(Action(time: t) { view in view.keyboard.show() })
        }
        for spec in values("wine-keyboard-hide", separator: ",") {
            guard let t = Double(spec) else { continue }
            actions.append(Action(time: t) { view in view.keyboard.hide() })
        }
        for spec in values("wine-end", separator: ",") {
            guard let t = Double(spec) else { continue }
            actions.append(Action(time: t) { _ in WineSession.shared.endSession() })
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
        // Once started, the schedule runs on after the program's end (a -wine-shot then).
        guard runningSince != nil || wi_display_running() else { return }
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
