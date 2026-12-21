import Foundation

/// The hub's output -> the Wine driver (wi_display_* for what the M3 driver had, wi_input_*
/// for relative motion, X buttons, the horizontal wheel and the controllers). Called under
/// the hub's lock, on whatever thread the source used: nothing here blocks.
final class WineInputSink: InputSink, @unchecked Sendable {
    private var x: Int32 = 0, y: Int32 = 0       // last absolute position (desktop pixels)
    private var absolute = true                   // the last motion was absolute
    /// Called with every absolute position (under the hub's lock; keep it cheap).
    var onAbsolute: ((Int32, Int32) -> Void)?
    /// Counts of what was sent, for the log at the end of a run.
    private(set) var sent = 0, failed = 0

    private func count(_ rc: Int32) { if rc == 0 { sent += 1 } else { failed += 1 } }

    func emit(_ o: InputOutput) {
        switch o {
        case .key(let k, let down, _):
            guard let info = k.info, info.sendable else { return }
            count(wi_display_key(UInt32(info.scan), (down ? 0 : UInt32(WINIOS_KEY_UP)) | info.driverFlags))
        case .text(let s):
            for unit in s.utf16 {
                count(wi_display_key(UInt32(unit), UInt32(WINIOS_KEY_UNICODE)))
                count(wi_display_key(UInt32(unit), UInt32(WINIOS_KEY_UNICODE | WINIOS_KEY_UP)))
            }
        case .mouseMoveTo(let nx, let ny):
            x = Int32(nx); y = Int32(ny); absolute = true
            onAbsolute?(x, y)
            count(wi_display_pointer(x, y, UInt32(WINIOS_POINTER_MOVE), 0))
        case .mouseMove(let dx, let dy):
            absolute = false
            let rc = wi_input_mouse(Int32(dx), Int32(dy), UInt32(WINIOS_MOUSE_MOVE), 0)
            if rc != 0 {
                // a driver without the input branch: move the absolute pointer instead
                let size = wi_display_size()
                x = min(max(x + Int32(dx), 0), Int32(max(size.width - 1, 0)))
                y = min(max(y + Int32(dy), 0), Int32(max(size.height - 1, 0)))
                count(wi_display_pointer(x, y, UInt32(WINIOS_POINTER_MOVE), 0))
            } else {
                count(rc)
            }
        case .mouseButton(let b, let down):
            let flag: Int32
            switch b {
            case .left: flag = down ? WINIOS_POINTER_LEFT_DOWN : WINIOS_POINTER_LEFT_UP
            case .right: flag = down ? WINIOS_POINTER_RIGHT_DOWN : WINIOS_POINTER_RIGHT_UP
            case .middle: flag = down ? WINIOS_POINTER_MIDDLE_DOWN : WINIOS_POINTER_MIDDLE_UP
            case .x1, .x2:
                count(wi_input_mouse(0, 0, UInt32(down ? WINIOS_MOUSE_X_DOWN : WINIOS_MOUSE_X_UP),
                                     b == .x1 ? WINIOS_MOUSE_XBUTTON1 : WINIOS_MOUSE_XBUTTON2))
                return
            }
            // At the pointer if it is absolute (the M3 entry point, works with any driver);
            // without motion while captured, so the click doesn't move the cursor.
            if absolute || wi_input_mouse(0, 0, UInt32(flag), 0) != 0 {
                count(wi_display_pointer(x, y, UInt32(WINIOS_POINTER_MOVE | flag), 0))
            } else {
                sent += 1
            }
        case .wheel(let dy, let dx):
            if dy != 0 {
                if absolute || wi_input_mouse(0, 0, UInt32(WINIOS_MOUSE_WHEEL), Int32(dy)) != 0 {
                    count(wi_display_pointer(x, y, UInt32(WINIOS_POINTER_MOVE | WINIOS_POINTER_WHEEL), Int32(dy)))
                } else {
                    sent += 1
                }
            }
            if dx != 0 { count(wi_input_mouse(0, 0, UInt32(WINIOS_MOUSE_HWHEEL), Int32(dx))) }
        case .gamepad(let slot, let g):
            var pad = wi_gamepad()
            pad.connected = g.connected
            pad.buttons = g.buttons
            pad.left_trigger = g.leftTrigger
            pad.right_trigger = g.rightTrigger
            pad.lx = g.lx; pad.ly = g.ly; pad.rx = g.rx; pad.ry = g.ry
            pad.has_rumble = true
            pad.battery_type = UInt8(WINIOS_PAD_BATTERY_WIRED)
            pad.battery_level = 3
            wi_input_set_gamepad(Int32(slot), &pad)
            sent += 1
        }
    }
}
