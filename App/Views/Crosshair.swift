import UIKit

/// The crosshair of the session menu ("…"): a fixed mark in the middle of the game, for games
/// that have none. Drawn by the app over the picture; the game doesn't know about it, and it
/// takes no touches (a layer, like MetalLayerHost). On or off, and its height, are remembered
/// per program: a game with a status bar aims above the middle of its picture.
///
/// `-crosshair` as a launch argument turns it on for that run without saving it (tests).
enum CrosshairSetting {
    private static let key = "WiniOS.Crosshair"        // [String]: the programs that have it on

    private static let heightKey = "WiniOS.CrosshairHeight"     // [String: Double]

    static let heightStep = 0.01
    /// Fractions of the picture's height, down from the middle. Doom's status bar takes the
    /// lowest 32 of 200 rows, so its view's middle is 16 rows higher.
    static func height(for request: WineLaunchRequest?) -> Double {
        guard let request, let name = name(request) else { return 0 }
        if let saved = UserDefaults.standard.dictionary(forKey: heightKey)?[name] as? Double { return saved }
        return name.hasSuffix("\\crispy-doom.exe") ? -0.08 : 0
    }

    static func setHeight(_ height: Double, for request: WineLaunchRequest?) {
        guard let name = name(request) else { return }
        var heights = UserDefaults.standard.dictionary(forKey: heightKey) ?? [:]
        heights[name] = height
        UserDefaults.standard.set(heights, forKey: heightKey)
    }

    private static func name(_ request: WineLaunchRequest?) -> String? {
        guard let request else { return nil }
        if let record = request.record { return "\(record.bottleID.uuidString)|\(record.programPath.lowercased())" }
        return request.program.isEmpty ? nil : request.program.lowercased()
    }

    static func isOn(for request: WineLaunchRequest?) -> Bool {
        if ProcessInfo.processInfo.arguments.contains("-crosshair") { return true }
        guard let name = name(request) else { return false }
        return UserDefaults.standard.stringArray(forKey: key)?.contains(name) ?? false
    }

    static func set(_ on: Bool, for request: WineLaunchRequest?) {
        guard let name = name(request) else { return }
        var names = UserDefaults.standard.stringArray(forKey: key) ?? []
        names.removeAll { $0 == name }
        if on { names.append(name) }
        UserDefaults.standard.set(names, forKey: key)
    }
}

/// Four green arms with a gap and a dot, outlined in black so that it shows on any background.
final class CrosshairLayer: CALayer {
    private static let side: CGFloat = 26       // points, whatever the game's resolution

    override init() {
        super.init()
        bounds = CGRect(x: 0, y: 0, width: Self.side, height: Self.side)
        zPosition = 1                           // above MetalLayerHost's container
        actions = ["position": NSNull(), "hidden": NSNull()]
        isHidden = true
        let path = CGMutablePath()
        let c = Self.side / 2, gap: CGFloat = 4, end = c - 2
        for (dx, dy) in [(1.0, 0.0), (-1.0, 0.0), (0.0, 1.0), (0.0, -1.0)] {
            path.move(to: CGPoint(x: c + dx * gap, y: c + dy * gap))
            path.addLine(to: CGPoint(x: c + dx * end, y: c + dy * end))
        }
        path.move(to: CGPoint(x: c, y: c))      // zero length + round cap = a dot
        path.addLine(to: CGPoint(x: c, y: c))
        for (color, width) in [(UIColor.black.withAlphaComponent(0.75), 3.5), (UIColor.green, 1.75)] as [(UIColor, CGFloat)] {
            let line = CAShapeLayer()
            line.path = path
            line.fillColor = nil
            line.strokeColor = color.cgColor
            line.lineWidth = width
            line.lineCap = .round
            addSublayer(line)
        }
    }

    override init(layer: Any) { super.init(layer: layer) }
    required init?(coder: NSCoder) { fatalError("not used") }
}
