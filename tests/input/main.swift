// Host tests of App/Input/Core (tests/input/run.sh).
import Foundation

var failures = 0
var checks = 0
func check(_ ok: Bool, _ what: @autoclosure () -> String, line: Int = #line) {
    checks += 1
    if !ok { failures += 1; print("FAIL (line \(line)): \(what())") }
}
func section(_ s: String) { print("== \(s)") }

final class Recorder: InputSink {
    var out: [InputOutput] = []
    func emit(_ o: InputOutput) { out.append(o) }
    var lines: [String] { out.map(\.logLine) }
    func keys() -> [String] {
        out.compactMap { if case .key(let k, let d, let r) = $0 { return "\(k.id) \(d ? "down" : "up")\(r ? " rep" : "")" } else { return nil } }
    }
    func clear() { out = [] }
}

let work = URL(fileURLWithPath: CommandLine.arguments.count > 1 ? CommandLine.arguments[1] : NSTemporaryDirectory())

// MARK: key table
section("PC key table")
do {
    let all = PCKeyTable.all
    check(Set(all.map(\.id)).count == all.count, "key ids are unique")
    var byScan: [Int: String] = [:]
    for k in all where k.sendable {
        let s = PCKeyTable.scanKey(k)
        check(byScan[s] == nil, "scan 0x\(String(s, radix: 16)) used by \(byScan[s] ?? "") and \(k.id)")
        byScan[s] = k.id
    }
    var byHID: [Int: String] = [:]
    for k in all { if let h = k.hid { check(byHID[h] == nil, "HID 0x\(String(h, radix: 16)) twice"); byHID[h] = k.id } }
    // every usage of a standard keyboard (0x04...0x65, the modifiers 0xE0...0xE7, F13...F24) maps
    for u in Array(0x04...0x65) + Array(0xE0...0xE7) + Array(0x68...0x73) {
        check(PCKeyTable.key(hidUsage: u) != nil, "HID usage 0x\(String(u, radix: 16)) has a key")
    }
    // the table of the M3 desktop view (DesktopView.swift ScanCode) for the usages it knew
    var old: [Int: UInt16] = [:]
    let letters: [UInt16] = [0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32,
                             0x31, 0x18, 0x19, 0x10, 0x13, 0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C]
    for (i, s) in letters.enumerated() { old[0x04 + i] = s }
    for i in 0..<10 { old[0x1E + i] = UInt16(0x02 + i) }
    let misc: [UInt16] = [0x1C, 0x01, 0x0E, 0x0F, 0x39, 0x0C, 0x0D, 0x1A, 0x1B, 0x2B, 0x2B, 0x27, 0x28, 0x29, 0x33, 0x34, 0x35, 0x3A]
    for (i, s) in misc.enumerated() { old[0x28 + i] = s }
    for i in 0..<10 { old[0x3A + i] = UInt16(0x3B + i) }
    old[0x44] = 0x57; old[0x45] = 0x58
    let e: UInt16 = 0x100
    old[0x46] = e | 0x37; old[0x47] = 0x46
    let nav: [UInt16] = [0x52, 0x47, 0x49, 0x53, 0x4F, 0x51, 0x4D, 0x4B, 0x50, 0x48]
    for (i, s) in nav.enumerated() { old[0x49 + i] = e | s }
    old[0x53] = 0x45; old[0x54] = e | 0x35; old[0x55] = 0x37; old[0x56] = 0x4A; old[0x57] = 0x4E; old[0x58] = e | 0x1C
    let keypad: [UInt16] = [0x4F, 0x50, 0x51, 0x4B, 0x4C, 0x4D, 0x47, 0x48, 0x49, 0x52, 0x53]
    for (i, s) in keypad.enumerated() { old[0x59 + i] = s }
    old[0x64] = 0x56; old[0x65] = e | 0x5D
    old[0xE0] = 0x1D; old[0xE1] = 0x2A; old[0xE2] = 0x38; old[0xE3] = e | 0x5B
    old[0xE4] = e | 0x1D; old[0xE5] = 0x36; old[0xE6] = e | 0x38; old[0xE7] = e | 0x5C
    for (u, s) in old {
        let k = PCKeyTable.byHID[u]!
        check(PCKeyTable.scanKey(k) == Int(s), "HID 0x\(String(u, radix: 16)) -> \(k.id) scan 0x\(String(PCKeyTable.scanKey(k), radix: 16)), M3 table 0x\(String(s, radix: 16))")
    }
    check(PCKeyTable.key(named: "w") == PCKey("W") && PCKeyTable.key(named: "ctrl") == PCKey("LeftCtrl")
          && PCKeyTable.key(named: "5") == PCKey("D5") && PCKeyTable.key(named: "nope") == nil, "key names and aliases")
    let ext = all.filter(\.extended).map(\.id).sorted()
    print("   \(all.count) keys, \(PCKeyTable.byHID.count) HID usages, extended: \(ext.joined(separator: " "))")
}

// MARK: hub counting
section("hub: counting per source")
do {
    let r = Recorder()
    let hub = InputHub(sink: r)
    hub.setRepeat(KeyRepeatSettings(enabled: false))
    let w = PCKey("W")
    let a = InputSource.touch("stick"), b = InputSource.hardwareKeyboard
    hub.press(w, source: a)
    hub.press(w, source: b)
    check(r.keys() == ["W down"], "two holders, one press: \(r.keys())")
    hub.release(w, source: a)
    check(r.keys() == ["W down"], "first holder lets go: still down")
    check(hub.holderCount(.key(w)) == 1, "one holder left")
    hub.release(w, source: b)
    check(r.keys() == ["W down", "W up"], "last holder lets go: released \(r.keys())")
    hub.release(w, source: b)
    check(r.keys().count == 2, "an extra release does nothing")

    r.clear()
    hub.press(w, source: a); hub.press(w, source: a)       // same source twice (two fingers on one key)
    hub.release(w, source: a)
    check(r.keys() == ["W down"], "same source twice needs two releases")
    hub.release(w, source: a)
    check(r.keys() == ["W down", "W up"], "…and gets them")

    r.clear()
    hub.setHeld([.key(PCKey("LeftCtrl")), .key(PCKey("C"))], source: .touch("copy"))
    hub.setHeld([], source: .touch("copy"))
    check(r.keys() == ["LeftCtrl down", "C down", "C up", "LeftCtrl up"], "chord pressed in order, released in reverse: \(r.keys())")

    r.clear()
    hub.setHeld([.key(w)], source: .touch("stick"))
    hub.setHeld([.key(w), .key(PCKey("D"))], source: .touch("stick"))
    hub.setHeld([.key(PCKey("D"))], source: .touch("stick"))
    check(r.keys() == ["W down", "D down", "W up"], "setHeld presses and releases only the difference: \(r.keys())")
    hub.releaseAll(.touch("stick"))
    check(r.keys().last == "D up", "releaseAll of a source")
}

section("hub: nothing stays down")
do {
    let r = Recorder()
    let hub = InputHub(sink: r)
    hub.press(PCKey("A"), source: .pcKeyboard)
    hub.press(PCKey("LeftShift"), source: .hardwareKeyboard)
    hub.setHeld([.key(PCKey("W")), .mouse(.left)], source: .touch("1"))
    hub.attachPad(0, source: .controller(0))
    hub.press(.pad(0, .a), source: .controller(0))
    hub.setPadAnalog(0, source: .controller(0), PadAnalog(lx: 1))
    hub.press(PCKey("Q"), source: .script)

    // the PC keyboard hides: only its keys go
    r.clear()
    hub.releaseAll { $0.kind == .pcKeyboard }
    check(r.keys() == ["A up"], "keyboard hidden releases its keys only: \(r.keys())")
    // the profile changes: all touch controls
    r.clear()
    hub.releaseAll { $0.kind == .touch }
    check(r.lines == ["mouse left up", "key W up (scan 0x11 vk 0x57)"], "profile change releases touch controls: \(r.lines)")
    // a controller disconnects
    r.clear()
    hub.detachPad(0, source: .controller(0))
    check(r.out == [.gamepad(0, GamepadState())], "controller gone: slot neutral and disconnected: \(r.lines)")
    // focus lost: everything
    r.clear()
    hub.releaseEverything()
    check(Set(r.keys()) == ["LeftShift up", "Q up"], "focus lost releases the rest: \(r.keys())")
    check(hub.downTargets.isEmpty, "nothing down")
}

section("hub: key repeat")
do {
    let r = Recorder()
    let hub = InputHub(sink: r)
    var now = 100.0
    hub.clock = { now }
    hub.press(PCKey("LeftShift"), source: .hardwareKeyboard)
    check(hub.tick() == nil, "modifiers don't repeat")
    hub.press(PCKey("J"), source: .hardwareKeyboard)
    now = 100.4; hub.tick()
    check(r.keys().filter { $0.hasSuffix("rep") }.isEmpty, "no repeat before the delay")
    now = 100.5; hub.tick()
    check(r.keys().filter { $0.hasSuffix("rep") }.count == 1, "first repeat after 0.5 s")
    now = 100.6; hub.tick()
    check(r.keys().filter { $0.hasSuffix("rep") }.count == 4, "30 per second: \(r.keys().filter { $0.hasSuffix("rep") }.count)")
    now = 110; hub.tick()
    check(r.keys().filter { $0.hasSuffix("rep") }.count == 8, "after a stall at most 4 at once")
    hub.release(PCKey("J"), source: .hardwareKeyboard)
    check(hub.tick() == nil, "release stops the repeat")
    hub.press(PCKey("K"), source: .hardwareKeyboard)
    hub.press(PCKey("L"), source: .pcKeyboard)
    now = 111; hub.tick()
    check(r.keys().last == "L down rep", "the last pressed key repeats")
}

// MARK: joystick
section("joystick: 8 sectors, hysteresis, dead zone")
do {
    for d in StickDirection.allCases {
        var t = JoystickTracker(mode: .eightWay)
        let o = InputScript.offset(degrees: d.angle, amount: 1)
        check(t.update(x: o.x, y: o.y) == d, "\(d.label) at \(d.angle)°")
        // just inside each border from the centre
        for delta in [-21.0, 21.0] {
            var t2 = JoystickTracker(mode: .eightWay)
            let o2 = InputScript.offset(degrees: d.angle + delta, amount: 1)
            check(t2.update(x: o2.x, y: o2.y) == d, "\(d.label) at \(d.angle + delta)°")
        }
        // hysteresis: from d, crossing the border by less than 8° keeps d, by more changes
        for side in [-1.0, 1.0] {
            var h = JoystickTracker(mode: .eightWay, hysteresis: 8)
            let start = InputScript.offset(degrees: d.angle, amount: 1)
            h.update(x: start.x, y: start.y)
            let near = InputScript.offset(degrees: d.angle + side * (22.5 + 6), amount: 1)
            check(h.update(x: near.x, y: near.y) == d, "\(d.label): 6° past the border stays")
            let far = InputScript.offset(degrees: d.angle + side * (22.5 + 9), amount: 1)
            let next = StickDirection(rawValue: (d.rawValue + (side > 0 ? 1 : 7)) % 8)!
            check(h.update(x: far.x, y: far.y) == next, "\(d.label): 9° past the border is \(next.label)")
            let back = InputScript.offset(degrees: d.angle + side * (22.5 - 6), amount: 1)
            check(h.update(x: back.x, y: back.y) == next, "\(next.label): coming back 6° stays")
            let backFar = InputScript.offset(degrees: d.angle + side * (22.5 - 9), amount: 1)
            check(h.update(x: backFar.x, y: backFar.y) == d, "back to \(d.label) 9° inside")
        }
    }
    var t = JoystickTracker(mode: .eightWay, deadZone: 0.25)
    check(t.update(x: 0, y: 0.2) == nil, "inside the dead zone")
    check(t.update(x: 0, y: 0.3) == .up, "outside")
    check(t.update(x: 0, y: 0.22) == .up, "slightly back inside keeps (release at 85 %)")
    check(t.update(x: 0, y: 0.2) == nil, "centre releases")
    var f = JoystickTracker(mode: .fourWay)
    let o = InputScript.offset(degrees: 40, amount: 1)
    check(f.update(x: o.x, y: o.y) == .up, "4-way: 40° is up")
    let o2 = InputScript.offset(degrees: 50, amount: 1)
    check(f.update(x: o2.x, y: o2.y) == .up, "4-way: 50° still up (hysteresis)")
    let o3 = InputScript.offset(degrees: 55, amount: 1)
    check(f.update(x: o3.x, y: o3.y) == .right, "4-way: 55° right")
    for d in StickDirection.allCases {
        var g = JoystickTracker(mode: .fourWay)
        let p = InputScript.offset(degrees: d.angle, amount: 1)
        check(!(g.update(x: p.x, y: p.y)?.isDiagonal ?? true), "4-way never diagonal (\(d.label))")
    }
}

section("joystick: bindings, both diagonal styles")
do {
    var b = JoystickBindings.wasd
    let expect: [StickDirection: [String]] = [.up: ["W"], .upRight: ["W", "D"], .right: ["D"], .downRight: ["D", "S"],
                                              .down: ["S"], .downLeft: ["S", "A"], .left: ["A"], .upLeft: ["W", "A"]]
    for (d, keys) in expect {
        let got = b.actions(for: d).compactMap { if case .key(let k) = $0 { return k.id } else { return nil } }
        check(Set(got) == Set(keys), "combined style \(d.label): \(got)")
    }
    b[.upRight] = DirectionBinding(enabled: true, actions: [.key(PCKey("E"))])
    check(b.actions(for: .upRight) == [.key(PCKey("E"))], "own diagonal binding")
    b[.upRight].enabled = false
    check(Set(b.actions(for: .upRight)) == [.key(PCKey("W")), .key(PCKey("D"))], "disabled diagonal falls back to W+D")
    b[.upRight] = DirectionBinding(enabled: true, actions: [])
    check(Set(b.actions(for: .upRight)) == [.key(PCKey("W")), .key(PCKey("D"))], "enabled but empty diagonal falls back")
    b[.right] = DirectionBinding(enabled: true, actions: [.key(PCKey("Right"))])
    check(Set(b.actions(for: .downRight)) == [.key(PCKey("Right")), .key(PCKey("S"))], "rebinding a cardinal changes its diagonals")

    // the joystick driving the hub through a full turn and back to the centre
    let r = Recorder()
    let hub = InputHub(sink: r)
    hub.setRepeat(KeyRepeatSettings(enabled: false))
    var t = JoystickTracker(mode: .eightWay)
    let src = InputSource.touch("stick")
    for deg in stride(from: 0.0, through: 360.0, by: 45) {
        let o = InputScript.offset(degrees: deg, amount: 1)
        let d = t.update(x: o.x, y: o.y)
        hub.setHeld((d.map { JoystickBindings.wasd.actions(for: $0) } ?? []).map { InputTarget($0, padSlot: 0) }, source: src)
    }
    t.update(x: 0, y: 0)
    hub.setHeld([], source: src)
    check(r.keys() == ["W down", "D down", "W up", "S down", "D up", "A down", "S up", "W down", "A up", "W up"],
          "full turn: \(r.keys())")
    check(hub.downTargets.isEmpty, "centre releases all")
}

section("analogue shaping")
do {
    let a = AnalogShaper.shape(x: 0.1, y: 0, deadZone: 0.2, sensitivity: 1)
    check(a.x == 0 && a.y == 0, "inside the dead zone is 0")
    let b = AnalogShaper.shape(x: 0.6, y: 0, deadZone: 0.2, sensitivity: 1)
    check(abs(b.x - 0.5) < 1e-9, "rescaled after the dead zone: \(b.x)")
    let c = AnalogShaper.shape(x: 0, y: -1, deadZone: 0.2, sensitivity: 2)
    check(c.y == -1, "clamped to the rim")
    check(GamepadState.axis(1) == 32767 && GamepadState.axis(-1) == -32768 && GamepadState.axis(0) == 0, "axis range")
}

// MARK: virtual controllers
section("hub: virtual controllers")
do {
    let r = Recorder()
    let hub = InputHub(sink: r)
    let pad = InputSource.controller(0), touch = InputSource.touch("gp")
    hub.attachPad(0, source: pad)
    hub.attachPad(0, source: touch)
    check(hub.padState(0).connected, "slot 0 connected")
    hub.press(.pad(0, .a), source: pad)
    hub.press(.pad(0, .a), source: touch)
    hub.press(.pad(0, .lt), source: touch)
    hub.setPadAnalog(0, source: pad, PadAnalog(lx: 0.2, ly: 0, rt: 0.5))
    hub.setPadAnalog(0, source: touch, PadAnalog(lx: 0, ly: 1))
    let s = hub.padState(0)
    check(s.buttons == 0x1000 && s.leftTrigger == 255 && s.rightTrigger == 128 && s.ly == 32767 && s.lx == 0,
          "merged: \(InputOutput.gamepad(0, s).logLine)")
    hub.detachPad(0, source: pad)
    check(hub.padState(0).buttons == 0x1000 && hub.padState(0).rightTrigger == 0, "touch still holds A after the pad left")
    hub.releaseAll(touch)
    check(hub.padState(0).buttons == 0 && hub.padState(0).ly == 0 && hub.padState(0).connected, "released, still attached")
    hub.detachPad(0, source: touch)
    check(!hub.padState(0).connected, "no user: disconnected")
    check(!hub.padState(1).connected, "slot 1 untouched")
}

// MARK: controller mapping
section("controller mapping")
do {
    var m = ControllerMapper(mapping: .standard, slot: 1)
    var snap = ControllerSnapshot()
    snap.buttons = [.a, .menu, .up]
    snap.lt = 0.5; snap.lx = 0.05; snap.ry = 1
    let r = m.map(snap)
    check(Set(r.held) == [.pad(1, .a), .pad(1, .start), .pad(1, .up)], "standard buttons: \(r.held)")
    check(r.analog.lt == 0.5 && r.analog.lx == 0 && r.analog.ry == 1, "standard analog: \(r.analog)")

    var k = ControllerMapper(mapping: .keyboardMouse, slot: 0)
    var s2 = ControllerSnapshot()
    let o = InputScript.offset(degrees: 45, amount: 1)
    s2.lx = o.x; s2.ly = o.y; s2.rt = 0.6; s2.lt = 0.2; s2.ry = 1; s2.buttons = [.a]
    let r2 = k.map(s2)
    check(Set(r2.held) == [.key(PCKey("W")), .key(PCKey("D")), .mouse(.left), .key(PCKey("Space"))], "keyboard+mouse: \(r2.held)")
    check(r2.mouseVelocity.y < -800 && abs(r2.mouseVelocity.x) < 1e-6, "right stick up moves the mouse up: \(r2.mouseVelocity)")
    var remap = ControllerMapping.standard
    remap.buttons[.a] = [.pad(.b)]
    remap.buttons[.b] = [.key(PCKey("Escape"))]
    var m3 = ControllerMapper(mapping: remap, slot: 0)
    var s3 = ControllerSnapshot(); s3.buttons = [.a, .b]
    check(Set(m3.map(s3).held) == [.pad(0, .b), .key(PCKey("Escape"))], "remapped buttons")
    let data = try! JSONEncoder().encode(ControllerMapping.keyboardMouse)
    check((try? JSONDecoder().decode(ControllerMapping.self, from: data)) == ControllerMapping.keyboardMouse, "controller mapping JSON round trip")
}

// MARK: profiles
section("profiles: JSON")
do {
    for p in BuiltinProfiles.all {
        let data = try! ProfileCodec.encode(p)
        let back = try? ProfileCodec.decode(data)
        check(back == p, "round trip \(p.name)")
    }
    var p = BuiltinProfiles.make("wasd-mouse")!
    p.controls[0].joystick!.bindings[.upLeft] = DirectionBinding(enabled: true, actions: [.key(PCKey("Q")), .mouse(.x1)])
    p.controls.append(.button([.key(PCKey("LeftCtrl")), .key(PCKey("LeftAlt")), .key(PCKey("Delete"))], x: 0.5, y: 0.5))
    check((try? ProfileCodec.decode(try! ProfileCodec.encode(p))) == p, "round trip with an own diagonal and a 3-key chord")
    let json = String(data: try! ProfileCodec.encode(p), encoding: .utf8)!
    check(json.contains("\"key:W\"") && json.contains("\"mode\" : \"8-way\"") && json.contains("\"mouse:x1\""), "readable JSON")

    func damaged(_ text: String) -> ProfileError? {
        do { _ = try ProfileCodec.decode(Data(text.utf8)); return nil } catch let e as ProfileError { return e } catch { return .invalid("?") }
    }
    let good = json
    check(damaged(String(good.prefix(good.count / 2))) == .notJSON("not JSON"), "truncated file")
    check(damaged("{\"name\":\"x\"}") == .wrongFormat, "not a profile")
    check(damaged("[1,2]") == .wrongFormat, "an array")
    check(damaged(good.replacingOccurrences(of: "\"version\" : 1", with: "\"version\" : 7")) == .newerVersion(7), "newer version")
    if case .invalid(let why) = damaged(good.replacingOccurrences(of: "\"key:W\"", with: "\"key:Foo\"")) {
        check(why.contains("key:Foo"), "unknown key named: \(why)")
    } else { check(false, "unknown key rejected") }
    if case .invalid = damaged(good.replacingOccurrences(of: "\"kind\" : \"joystick\"", with: "\"kind\" : \"wheel\"")) {} else {
        check(false, "unknown control kind rejected")
    }
    // 7 directions
    var seven = BuiltinProfiles.make("platformer")!
    seven.controls[0].joystick!.bindings.directions.removeLast()
    let sevenJSON = try! JSONEncoder().encode(seven)
    var sevenNotes: [String] = []
    let fixed = try? ProfileCodec.decode(sevenJSON, notes: &sevenNotes)
    check(fixed?.controls[0].joystick?.bindings.directions.count == 8, "a missing direction is filled in")
    // clamping
    var wild = BuiltinProfiles.make("gamepad")!
    wild.controls[0].x = 3; wild.controls[0].size = 5000; wild.controls[0].style.opacity = 0; wild.controls[0].style.color = "red"
    wild.controls[1].id = wild.controls[0].id
    var notes: [String] = []
    let clamped = try? ProfileCodec.decode(try! JSONEncoder().encode(wild), notes: &notes)
    check(clamped?.controls[0].x == 1 && clamped?.controls[0].size == 400 && clamped?.controls[0].style.opacity == 0.05
          && clamped?.controls[0].style.color == "#FFFFFF" && clamped?.controls[1].id != clamped?.controls[0].id,
          "out of range values repaired, notes: \(notes)")
    check(notes.count == 5, "five notes: \(notes)")
    check(BuiltinProfiles.make("gamepad")!.usesGamepad && !BuiltinProfiles.make("wasd-mouse")!.usesGamepad, "usesGamepad")
}

section("profiles: ready-made Doom controls")
do {
    let doom = BuiltinProfiles.make("doom")!
    check(BuiltinProfiles.key(forProgram: "C:\\Programs\\doom\\crispy-doom.exe") == "doom", "crispy-doom.exe gets the Doom profile")
    check(BuiltinProfiles.key(forProgram: "C:\\Programs\\doom\\crispy-doom-truecolor.exe") == "doom", "the truecolor build too")
    check(BuiltinProfiles.key(forProgram: "C:/Games/DOOM2.EXE") == "doom", "case and slashes do not matter")
    check(BuiltinProfiles.key(forProgram: "C:\\Programs\\npp\\notepad++.exe") == nil, "other programs keep the default")
    check(doom.controls.filter { $0.kind == .joystick }.count == 1 && doom.controls[0].joystick?.mode == .eightWay
          && doom.controls[0].joystick?.bindings == .arrows, "one 8-way arrow joystick")
    let keys = Set(doom.allActions.compactMap { a -> String? in if case .key(let k) = a { return k.id } else { return nil } })
    for need in ["Up", "Down", "Left", "Right", "LeftCtrl", "Space", "Comma", "Period", "LeftShift", "Escape", "Enter", "Y", "Tab",
                 "D1", "D2", "D3", "D4", "D5", "D6", "D7"] {
        check(keys.contains(need), "Doom profile has \(need)")
    }
    check(doom.allActions.allSatisfy { if case .key(let k) = $0 { return k.isKnown } else { return false } }, "only known keys")
    check(doom.touchMouse == .none && !doom.usesGamepad, "no stray clicks, no virtual pad")
    var notes: [String] = []
    var copy = doom
    try? ProfileCodec.validate(&copy, notes: &notes)
    check(notes.isEmpty && copy == doom, "nothing out of range: \(notes)")
    // no two controls overlap on a landscape phone (874 x 402 points)
    let w = 874.0, h = 402.0
    for (i, a) in doom.controls.enumerated() {
        for b in doom.controls[(i + 1)...] {
            let d = ((a.x - b.x) * w * (a.x - b.x) * w + (a.y - b.y) * h * (a.y - b.y) * h).squareRoot()
            check(d >= (a.size + b.size) / 2, "\(a.displayLabel) and \(b.displayLabel) do not overlap (\(Int(d)) pt)")
        }
    }
}

section("profiles: storage and per-game assignment")
do {
    let dir = work.appendingPathComponent("Input/Profiles")
    let store = ProfileStorage(directory: dir)
    check(store.loadAll().map(\.name) == BuiltinProfiles.all.map(\.name), "fresh: the built-ins")
    var mine = BuiltinProfiles.make("wasd-mouse")!
    mine.id = UUID(); mine.name = "Doom"; mine.builtin = nil
    try! store.save(mine)
    var edited = BuiltinProfiles.make("platformer")!
    edited.controls.removeLast()
    try! store.save(edited)
    let all = store.loadAll()
    check(all.count == BuiltinProfiles.all.count + 1 && all.last?.name == "Doom", "saved profile listed")
    check(all.first { $0.id == edited.id }?.controls.count == edited.controls.count, "an edited built-in replaces the default")
    try! Data("garbage".utf8).write(to: dir.appendingPathComponent("broken.json"))
    check(store.loadAll().count == all.count, "a broken file is skipped")
    let key = ProfileStorage.assignmentKey(bottle: "B1", program: "C:\\Programs\\Doom\\DOOM.EXE")
    store.saveAssignments([key: mine.id])
    check(store.loadAssignments()[ProfileStorage.assignmentKey(bottle: "B1", program: "c:\\programs\\doom\\doom.exe")] == mine.id,
          "assignment found, case-insensitive path")
    store.delete(mine.id)
    check(store.loadAll().count == BuiltinProfiles.all.count, "deleted")
}

// MARK: script and capture
section("input script")
do {
    var errors: [String] = []
    let steps = InputScript.parse("stick:1:45@3;stick:1:release@4;btn:Jump:tap@5;key:w:down@6;key:LeftShift:up@6.5;"
                                  + "mouse:move:40,-10@7;mouse:btn:x1:tap@7.5;mouse:wheel:-2@8;pad:0:connect@1;"
                                  + "pad:0:axis:lx:-1@9;pad:0:btn:a:down@9;profile:Arrows + Z/X/C@10;focus:lost@11;"
                                  + "focus:back@12;capture:on@2;osk:show@13;osk:F5:tap@14;log:hello world@1;"
                                  + "bogus@1;stick:1:45:2@1;key:Nope:down@1;pad:7:connect@1;stick:1@x", errors: &errors)
    check(steps.count == 18, "18 understood: \(steps.count)")
    check(errors.count == 5, "5 rejected: \(errors)")
    check(steps.first?.time == 1 && steps.last?.time == 14, "sorted by time")
    check(steps.contains(InputScriptStep(time: 3, action: .stick(1, degrees: 45, amount: 1))), "stick")
    check(steps.contains(InputScriptStep(time: 6, action: .key(PCKey("W"), .down))), "key")
    check(steps.contains(InputScriptStep(time: 10, action: .profile("Arrows + Z/X/C"))), "profile name with spaces")
    check(steps.contains(InputScriptStep(time: 9, action: .padAxis(0, "lx", -1))), "axis")
}

section("mouse capture policy")
do {
    let desk = (w: 1206, h: 2622)
    check(!CapturePolicy.captured(mode: .auto, cursorVisible: true, clipped: false, clip: (0, 0, 0, 0), desktop: desk), "desktop program")
    check(CapturePolicy.captured(mode: .auto, cursorVisible: false, clipped: false, clip: (0, 0, 0, 0), desktop: desk), "hidden cursor")
    check(CapturePolicy.captured(mode: .auto, cursorVisible: true, clipped: true, clip: (100, 100, 900, 700), desktop: desk), "confined")
    check(!CapturePolicy.captured(mode: .auto, cursorVisible: true, clipped: true, clip: (0, 0, 1206, 2622), desktop: desk), "full-screen clip")
    check(CapturePolicy.captured(mode: .on, cursorVisible: true, clipped: false, clip: (0, 0, 0, 0), desktop: desk), "forced on")
    check(!CapturePolicy.captured(mode: .off, cursorVisible: false, clipped: true, clip: (1, 1, 2, 2), desktop: desk), "forced off")
}

print("\(checks - failures) of \(checks) checks passed")
if failures > 0 { print("RESULT input tests: \(failures) FAILED"); exit(1) }
print("RESULT input tests: all passed")
