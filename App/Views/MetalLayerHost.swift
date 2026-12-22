import UIKit

/// Shows the Metal layers of Windows programs' Vulkan surfaces (App/Runtime/wi_vulkan.m) above
/// the desktop image of a desktop view, where the bitmap shows the window: a container layer whose
/// coordinates are desktop pixels, aspect-fitted and centred in the view like the image
/// (`contentsGravity = .resizeAspect`). Touches still go to the view (layers take none).
/// Rendering threads are held while the app is not active: iOS allows no GPU work in the
/// background. docs/m4/graphics.md. Frame pacing (WINIOS_VK_LINK_HZ, the display-link rate in the
/// log): docs/m4/frame-pacing.md.
///
/// Use: `MetalLayerHost.attach(to: view)` once; the host lives as long as the view.
final class MetalLayerHost: NSObject {
    private let container = CALayer()
    private weak var view: UIView?
    private var link: CADisplayLink?
    private var boundsObservation: NSKeyValueObservation?
    private var laidOut = CGSize.zero
    private static weak var current: MetalLayerHost?
    private static var associationKey: UInt8 = 0
    private static var lifecycleTokens: [NSObjectProtocol] = []
    private static var created = 0
    private var serial = 0

    @discardableResult
    static func attach(to view: UIView) -> MetalLayerHost {
        let host = MetalLayerHost(view: view)
        objc_setAssociatedObject(view, &associationKey, host, .OBJC_ASSOCIATION_RETAIN_NONATOMIC)
        return host
    }

    private init(view: UIView) {
        self.view = view
        super.init()
        container.anchorPoint = CGPoint(x: 0.5, y: 0.5)
        container.masksToBounds = true          // a window partly off the desktop stays inside it
        container.actions = ["sublayers": NSNull(), "bounds": NSNull(), "position": NSNull(), "transform": NSNull()]
        view.layer.addSublayer(container)
        boundsObservation = view.layer.observe(\.bounds, options: [.new]) { [weak self] _, _ in
            MainActor.assumeIsolated { self?.layout() }
        }
        let link = CADisplayLink(target: LinkTarget(self), selector: #selector(LinkTarget.tick))
        link.add(to: .main, forMode: .common)
        self.link = link
        wi_vulkan_set_display_rate(Double(UIScreen.main.maximumFramesPerSecond))
        Self.created += 1
        serial = Self.created
        // The layers go to the host whose view is in a window (tick): SwiftUI may make more than
        // one desktop view, and the last one made need not be the one on screen.
        Self.observeLifecycle()
        layout()
    }

    deinit {
        link?.invalidate()
        if Self.current === self || Self.current == nil { wi_vulkan_attach(nil) }
    }

    /// The largest visible Vulkan surface, in the coordinates of `view`. nil: none is shown there.
    static func gameFrame(in view: UIView) -> CGRect? {
        guard let host = current, host.view === view else { return nil }
        let shown = (host.container.sublayers ?? []).filter { !$0.isHidden && $0.opacity > 0 && !$0.bounds.isEmpty }
        guard let game = shown.max(by: { $0.bounds.width * $0.bounds.height < $1.bounds.width * $1.bounds.height }) else { return nil }
        return host.container.convert(game.frame, to: view.layer)
    }

    /// Container = desktop image rectangle; its sublayers are placed in desktop pixels.
    private func layout() {
        guard let view else { return }
        let size = wi_display_size()
        let bounds = view.layer.bounds
        guard size.width > 0, size.height > 0, bounds.width > 0, bounds.height > 0 else { return }
        let fit = min(bounds.width / size.width, bounds.height / size.height)
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        container.bounds = CGRect(origin: .zero, size: size)
        container.position = CGPoint(x: bounds.midX, y: bounds.midY)
        container.transform = CATransform3DMakeScale(fit, fit, 1)
        CATransaction.commit()
        laidOut = bounds.size
    }

    fileprivate func tick() {
        if let view, view.window != nil, Self.current !== self {
            Self.current = self
            layout()
            wi_vulkan_attach(Unmanaged.passUnretained(container).toOpaque())
            wi_vulkan_note("host \(serial) of \(Self.created) is on screen (view \(Int(view.bounds.width))x\(Int(view.bounds.height)) pt, container \(Int(container.bounds.width))x\(Int(container.bounds.height)) px): it shows the Vulkan surfaces")
        }
        if let view, view.layer.bounds.size != laidOut { layout() }   // desktop size known only after start
        if getenv("WINIOS_VK_TINT") != nil, container.backgroundColor == nil {     // debug: where the layers are
            container.backgroundColor = UIColor.red.withAlphaComponent(0.35).cgColor
            container.borderColor = UIColor.green.cgColor
            container.borderWidth = 6
            wi_vulkan_note("tint on: container frame \(container.frame) in a view of \(view?.bounds ?? .zero), \(container.sublayers?.count ?? 0) layers, superlayer \(container.superlayer != nil)")
        }
        applyLinkRate()
        noteLinkRate()
        wi_vulkan_sync()
    }

    /// Frame-pacing switch WINIOS_VK_LINK_HZ (docs/m4/frame-pacing.md): this display link's
    /// preferredFrameRateRange, which ProMotion takes into account when it picks the screen's rate.
    /// "120" = 80...120 preferring 120, "60" = 60...60, "min:max:preferred" as given. Unset: the
    /// system's default, as before. Read when first seen (the run sets it before Wine starts).
    private var linkRateApplied = false
    private func applyLinkRate() {
        guard !linkRateApplied, let link else { return }
        guard let text = getenv("WINIOS_VK_LINK_HZ").map({ String(cString: $0) }) else {
            if wi_vulkan_get_stats().created > 0 { linkRateApplied = true }   // set by now if at all
            return
        }
        linkRateApplied = true
        let parts = text.split(separator: ":").compactMap { Float($0) }
        let range: CAFrameRateRange
        switch parts.count {
        case 1 where parts[0] >= 80: range = CAFrameRateRange(minimum: 80, maximum: parts[0], preferred: parts[0])
        case 1: range = CAFrameRateRange(minimum: parts[0], maximum: parts[0], preferred: parts[0])
        case 3: range = CAFrameRateRange(minimum: parts[0], maximum: parts[1], preferred: parts[2])
        default:
            wi_vulkan_note("WINIOS_VK_LINK_HZ=\(text) not understood (60, 120 or min:max:preferred)")
            return
        }
        link.preferredFrameRateRange = range
        wi_vulkan_note("display link frame rate range \(range.minimum)...\(range.maximum), preferred \(range.preferred ?? 0) (WINIOS_VK_LINK_HZ)")
    }

    /// Logs the display link's rate when it changes (rounded, at most once a second): how often the
    /// screen refreshes while Vulkan surfaces are shown, the unit the pacing line counts in.
    private var loggedLinkHz = 0
    private var linkLogTime: CFTimeInterval = 0
    private func noteLinkRate() {
        guard let link, link.timestamp - linkLogTime >= 1, wi_vulkan_get_stats().surfaces > 0 else { return }
        let interval = link.targetTimestamp - link.timestamp
        guard interval > 0 else { return }
        let hz = Int((1 / interval).rounded())
        if abs(hz - loggedLinkHz) > 2 {
            loggedLinkHz = hz
            linkLogTime = link.timestamp
            wi_vulkan_note("display link at \(hz) Hz (screen up to \(UIScreen.main.maximumFramesPerSecond) Hz)")
        }
    }

    private static func observeLifecycle() {
        guard lifecycleTokens.isEmpty else { return }
        let center = NotificationCenter.default
        lifecycleTokens = [
            center.addObserver(forName: UIApplication.willResignActiveNotification, object: nil, queue: .main) { _ in
                wi_vulkan_set_paused(true)
            },
            center.addObserver(forName: UIApplication.didBecomeActiveNotification, object: nil, queue: .main) { _ in
                wi_vulkan_set_paused(false)
            },
        ]
        wi_vulkan_set_paused(UIApplication.shared.applicationState != .active)
    }

    /// CADisplayLink retains its target: this one holds the host weakly.
    private final class LinkTarget: NSObject {
        weak var host: MetalLayerHost?
        init(_ host: MetalLayerHost) { self.host = host }
        @objc func tick() { MainActor.assumeIsolated { host?.tick() } }
    }
}
