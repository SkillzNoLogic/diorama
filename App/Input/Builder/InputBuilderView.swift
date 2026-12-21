import SwiftUI

/// The Input Builder: a visual editor for one touch-control profile. The canvas is the
/// screen as the controls will be on it (over the running program when opened from the
/// desktop, so the preview is live); drag a control to move it, drag its handle to resize,
/// tap it for its settings in the sheet at the bottom (one thumb: the sheet starts low and
/// the canvas stays usable above it).
struct InputBuilderView: View {
    @Environment(\.dismiss) private var dismiss
    @State private var profile: InputProfile
    @State private var selection: UUID?
    @State private var showProfileSettings = false
    @State private var confirmDiscard = false
    private let original: InputProfile
    /// Over the running program: transparent background.
    var overDesktop = false

    init(profile: InputProfile, overDesktop: Bool = false) {
        _profile = State(initialValue: profile)
        original = profile
        self.overDesktop = overDesktop
    }

    private var selectedIndex: Int? { profile.controls.firstIndex { $0.id == selection } }

    var body: some View {
        GeometryReader { geo in
            ZStack {
                if overDesktop { Color.black.opacity(0.25).ignoresSafeArea() } else { backdrop.ignoresSafeArea() }
                // tap on empty space: deselect
                Color.clear.contentShape(Rectangle()).onTapGesture { selection = nil }
                ForEach($profile.controls) { $control in
                    EditableControl(control: $control, canvas: geo.size, selected: selection == control.id) {
                        selection = control.id
                    }
                }
                VStack {
                    topBar
                    Spacer()
                    if selection == nil { hint }
                }
                .padding(.horizontal, 12)
                .padding(.top, 6)
            }
        }
        .sheet(isPresented: Binding(get: { selectedIndex != nil }, set: { if !$0 { selection = nil } })) {
            if let i = selectedIndex {
                ControlInspector(control: $profile.controls[i],
                                 onDuplicate: { duplicate(i) },
                                 onDelete: { delete(i) })
                    .presentationDetents([.height(260), .medium, .large])
                    .presentationBackgroundInteraction(.enabled(upThrough: .medium))
                    .presentationDragIndicator(.visible)
            }
        }
        .sheet(isPresented: $showProfileSettings) {
            ProfileSettingsView(profile: $profile, onReset: reset)
                .presentationDetents([.medium, .large])
        }
        .confirmationDialog("Discard your changes?", isPresented: $confirmDiscard, titleVisibility: .visible) {
            Button("Discard", role: .destructive) { dismiss() }
        }
        .statusBarHidden()
        .persistentSystemOverlays(.hidden)
        .onAppear {
            // -ui-builder-select=<n>: open control n's settings (screenshots)
            if let n = ProcessInfo.processInfo.arguments.first(where: { $0.hasPrefix("-ui-builder-select=") })
                .flatMap({ Int($0.dropFirst("-ui-builder-select=".count)) }), n >= 1, n <= profile.controls.count {
                DispatchQueue.main.asyncAfter(deadline: .now() + 0.5) { selection = profile.controls[n - 1].id }
            }
        }
    }

    private var backdrop: some View {
        LinearGradient(colors: [Color(red: 0.13, green: 0.25, blue: 0.40), Color(red: 0.05, green: 0.08, blue: 0.14)],
                       startPoint: .top, endPoint: .bottom)
            .overlay(Text("Game").font(.system(size: 64, weight: .heavy)).foregroundStyle(.white.opacity(0.05)))
    }

    private var topBar: some View {
        HStack(spacing: 8) {
            Button {
                if profile != original { confirmDiscard = true } else { dismiss() }
            } label: { Image(systemName: "xmark").frame(width: 40, height: 40) }
                .accessibilityLabel("Close without saving")
            Button { showProfileSettings = true } label: {
                HStack(spacing: 4) {
                    Text(profile.name).font(.subheadline.weight(.semibold)).lineLimit(1)
                    Image(systemName: "chevron.down").font(.caption2.weight(.bold))
                }
                .frame(maxWidth: 200)
                .padding(.horizontal, 6)
            }
            .accessibilityLabel("Profile settings")
            Spacer(minLength: 4)
            Menu {
                Button { add(.button) } label: { Label("Button", systemImage: "circle.circle") }
                Button { add(.joystick) } label: { Label("Joystick", systemImage: "dpad") }
                Button { add(.trackpad) } label: { Label("Mouse-look area", systemImage: "hand.draw") }
            } label: { Image(systemName: "plus").frame(width: 40, height: 40) }
                .accessibilityLabel("Add a control")
            Button {
                InputSystem.shared.save(profile)
                dismiss()
            } label: { Text("Save").font(.subheadline.weight(.bold)).padding(.horizontal, 10).frame(height: 40) }
        }
        .foregroundStyle(.white)
        .background(.ultraThinMaterial.opacity(0.9), in: Capsule())
        .environment(\.colorScheme, .dark)
    }

    private var hint: some View {
        Text("Drag to move · drag the corner to resize · tap for settings")
            .font(.footnote).foregroundStyle(.white.opacity(0.8))
            .padding(.horizontal, 12).padding(.vertical, 8)
            .background(.black.opacity(0.4), in: Capsule())
            .padding(.bottom, 16)
    }

    private func add(_ kind: ControlKind) {
        let c: TouchControl
        switch kind {
        case .button: c = .button([.key(PCKey("Space"))], x: 0.5, y: 0.5, size: 64)
        case .joystick: c = .joystick(JoystickConfig(), x: 0.5, y: 0.5)
        case .trackpad: c = .trackpad(x: 0.5, y: 0.5, width: 200, height: 160)
        }
        profile.controls.append(c)
        selection = c.id
    }

    private func duplicate(_ i: Int) {
        let c = profile.controls[i].duplicated()
        profile.controls.append(c)
        selection = c.id
    }

    private func delete(_ i: Int) {
        selection = nil
        profile.controls.remove(at: i)
    }

    private func reset() {
        if let fresh = InputSystem.shared.reset(profile) {
            selection = nil
            profile = fresh
        }
    }
}

/// One control on the canvas.
private struct EditableControl: View {
    @Binding var control: TouchControl
    let canvas: CGSize
    let selected: Bool
    let onSelect: () -> Void
    @State private var dragStart: CGPoint?
    @State private var sizeStart: (Double, Double?)?

    private var width: CGFloat { control.size }
    private var height: CGFloat { control.height ?? control.size }

    var body: some View {
        ControlPreview(control: control)
            .frame(width: width, height: height)
            .overlay {
                if selected {
                    shape.stroke(Color.accentColor, style: StrokeStyle(lineWidth: 3, dash: [6, 4]))
                }
            }
            .overlay(alignment: .bottomTrailing) { if selected { handle } }
            .position(x: control.x * canvas.width, y: control.y * canvas.height)
            .gesture(DragGesture(minimumDistance: 2)
                .onChanged { v in
                    if dragStart == nil { dragStart = CGPoint(x: control.x, y: control.y); onSelect() }
                    guard let s = dragStart, canvas.width > 0, canvas.height > 0 else { return }
                    control.x = min(max(s.x + v.translation.width / canvas.width, 0), 1)
                    control.y = min(max(s.y + v.translation.height / canvas.height, 0), 1)
                }
                .onEnded { _ in dragStart = nil })
            .onTapGesture { onSelect() }
            .accessibilityElement(children: .ignore)
            .accessibilityLabel("\(control.kind.label) \(control.displayLabel)")
            .accessibilityAddTraits(.isButton)
    }

    private var shape: AnyShape {
        switch control.style.shape {
        case .circle: AnyShape(Ellipse())
        case .capsule: AnyShape(Capsule())
        case .roundedRect: AnyShape(RoundedRectangle(cornerRadius: min(width, height) * 0.22))
        }
    }

    private var handle: some View {
        Image(systemName: "arrow.up.left.and.arrow.down.right")
            .font(.system(size: 12, weight: .bold))
            .foregroundStyle(.white)
            .frame(width: 30, height: 30)
            .background(Color.accentColor, in: Circle())
            .offset(x: 10, y: 10)
            .gesture(DragGesture(minimumDistance: 1)
                .onChanged { v in
                    if sizeStart == nil { sizeStart = (control.size, control.height) }
                    guard let s = sizeStart else { return }
                    if control.kind == .trackpad {
                        control.size = min(max(s.0 + v.translation.width * 2, 60), 400)
                        control.height = min(max((s.1 ?? s.0) + v.translation.height * 2, 60), 600)
                    } else {
                        let d = (v.translation.width + v.translation.height)
                        control.size = min(max(s.0 + d, 32), 300)
                    }
                }
                .onEnded { _ in sizeStart = nil })
            .accessibilityLabel("Resize")
    }
}

/// How a control looks on the canvas (the overlay draws the same in UIKit).
struct ControlPreview: View {
    let control: TouchControl

    var body: some View {
        let color = Color(uiColor: UIColor(hex: control.style.color) ?? .white)
        let o = control.style.opacity
        ZStack {
            switch control.kind {
            case .joystick:
                Circle().fill(color.opacity(o * 0.5)).overlay(Circle().stroke(color.opacity(min(o * 2, 1)), lineWidth: 2))
                Circle().fill(color.opacity(min(o * 2.2, 0.9))).padding(control.size * 0.29)
                if let j = control.joystick, j.mode != .analog {
                    ForEach(StickDirection.allCases, id: \.self) { d in
                        let enabled = !d.isDiagonal || (j.bindings[d].enabled && !j.bindings[d].actions.isEmpty)
                        if (j.mode == .eightWay || !d.isDiagonal) && enabled {
                            Text(j.bindings.actions(for: d).map(\.label).joined(separator: "+"))
                                .font(.system(size: 10, weight: .bold)).foregroundStyle(.white).lineLimit(1)
                                .offset(x: sin(d.angle * .pi / 180) * control.size * 0.38,
                                        y: -cos(d.angle * .pi / 180) * control.size * 0.38)
                        }
                    }
                } else {
                    Text(control.joystick?.analogTarget.label ?? "").font(.system(size: 9, weight: .semibold))
                        .foregroundStyle(.white).multilineTextAlignment(.center).padding(control.size * 0.3)
                }
            default:
                shape.fill(color.opacity(control.kind == .trackpad ? o : o * 0.6))
                    .overlay(shape.stroke(color.opacity(min(o * 2, 1)), lineWidth: 2))
                Text(control.displayLabel).font(.system(size: 14, weight: .semibold)).foregroundStyle(.white)
                    .minimumScaleFactor(0.4).lineLimit(2).multilineTextAlignment(.center).padding(4)
                    .shadow(color: .black.opacity(0.6), radius: 1)
            }
        }
    }

    private var shape: AnyShape {
        switch control.style.shape {
        case .circle: AnyShape(Ellipse())
        case .capsule: AnyShape(Capsule())
        case .roundedRect: AnyShape(RoundedRectangle(cornerRadius: min(control.size, control.height ?? control.size) * 0.22))
        }
    }
}

/// Settings of the selected control.
private struct ControlInspector: View {
    @Binding var control: TouchControl
    let onDuplicate: () -> Void
    let onDelete: () -> Void

    var body: some View {
        NavigationStack {
            Form {
                switch control.kind {
                case .button: buttonSection
                case .joystick: joystickSections
                case .trackpad: trackpadSection
                }
                appearanceSection
                Section {
                    Button { onDuplicate() } label: { Label("Duplicate", systemImage: "plus.square.on.square") }
                    Button(role: .destructive) { onDelete() } label: { Label("Delete", systemImage: "trash") }
                }
            }
            .navigationTitle(control.kind.label)
            .navigationBarTitleDisplayMode(.inline)
        }
    }

    private var buttonSection: some View {
        Section {
            ActionListEditor(actions: Binding(get: { control.button?.actions ?? [] },
                                              set: { control.button = ButtonConfig(actions: $0, toggle: control.button?.toggle ?? false) }))
            Toggle("Toggle (tap on, tap off)", isOn: Binding(get: { control.button?.toggle ?? false },
                                                             set: { control.button?.toggle = $0 }))
        } header: { Text("Keys and buttons") } footer: {
            Text("Held while the finger is down, unless Toggle is on.")
        }
    }

    @ViewBuilder private var joystickSections: some View {
        let j = Binding(get: { control.joystick ?? JoystickConfig() }, set: { control.joystick = $0 })
        Section("Mode") {
            Picker("Mode", selection: j.mode) {
                ForEach(JoystickMode.allCases, id: \.self) { Text($0.label).tag($0) }
            }
            .pickerStyle(.segmented)
            if j.wrappedValue.mode == .analog {
                Picker("Drives", selection: j.analogTarget) {
                    ForEach(AnalogTarget.allCases, id: \.self) { Text($0.label).tag($0) }
                }
            }
            Toggle("Floating (centres where the thumb lands)", isOn: j.floating)
            slider("Dead zone", j.deadZone, 0...0.6, percent: true)
            if j.wrappedValue.mode == .analog {
                slider("Sensitivity", j.sensitivity, 0.3...3)
            } else {
                slider("Direction hysteresis", j.hysteresis, 0...20, unit: "°")
            }
        }
        if j.wrappedValue.mode != .analog {
            Section {
                ForEach(StickDirection.allCases, id: \.self) { d in
                    if j.wrappedValue.mode == .eightWay || !d.isDiagonal {
                        DirectionRow(direction: d, bindings: j.bindings)
                    }
                }
            } header: { Text("Directions") } footer: {
                Text("A diagonal that is off presses its two neighbours together (up-right = up + right).")
            }
        }
    }

    private var trackpadSection: some View {
        let t = Binding(get: { control.trackpad ?? TrackpadConfig() }, set: { control.trackpad = $0 })
        return Section {
            slider("Sensitivity", t.sensitivity, 0.3...6)
            Toggle("Tap to click", isOn: t.tapClick)
        } header: { Text("Mouse-look area") } footer: {
            Text("Drag in the area to move the mouse: relative motion while a game captures the mouse, the pointer otherwise.")
        }
    }

    private var appearanceSection: some View {
        Section("Appearance") {
            TextField("Label (empty: the key names)", text: $control.style.label)
            if control.kind != .joystick {
                Picker("Shape", selection: $control.style.shape) {
                    ForEach(ControlShape.allCases, id: \.self) { Text($0.label).tag($0) }
                }
            }
            ColorPicker("Colour", selection: Binding(
                get: { Color(uiColor: UIColor(hex: control.style.color) ?? .white) },
                set: { control.style.color = UIColor($0).hexString }), supportsOpacity: false)
            slider("Opacity", $control.style.opacity, 0.05...1, percent: true)
            slider(control.kind == .trackpad ? "Width" : "Size", $control.size, control.kind == .trackpad ? 60...400 : 32...300, unit: " pt")
            if control.kind == .trackpad {
                slider("Height", Binding(get: { control.height ?? control.size }, set: { control.height = $0 }), 60...600, unit: " pt")
            }
        }
    }

    private func slider(_ title: String, _ value: Binding<Double>, _ range: ClosedRange<Double>, percent: Bool = false,
                        unit: String = "") -> some View {
        VStack(alignment: .leading, spacing: 2) {
            HStack {
                Text(title)
                Spacer()
                Text(percent ? "\(Int(value.wrappedValue * 100)) %" : unit.isEmpty ? String(format: "%.1f", value.wrappedValue)
                     : "\(Int(value.wrappedValue))\(unit)")
                    .foregroundStyle(.secondary).monospacedDigit()
            }
            Slider(value: value, in: range)
        }
    }
}

private struct DirectionRow: View {
    let direction: StickDirection
    @Binding var bindings: JoystickBindings

    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            HStack {
                Text(direction.arrow).font(.title3.weight(.bold)).frame(width: 28)
                Text(direction.label)
                Spacer()
                Toggle("Own binding", isOn: $bindings.directions[direction.rawValue].enabled).labelsHidden()
                    .accessibilityLabel("\(direction.label) enabled")
            }
            if bindings[direction].enabled {
                ActionListEditor(actions: $bindings.directions[direction.rawValue].actions)
            } else if direction.isDiagonal {
                Text("Presses " + bindings.actions(for: direction).map(\.label).joined(separator: " + "))
                    .font(.caption).foregroundStyle(.secondary)
            } else {
                Text("Off").font(.caption).foregroundStyle(.secondary)
            }
        }
    }
}

/// Name, what touches outside the controls do, controller slot and mapping, reset, per-game use.
private struct ProfileSettingsView: View {
    @Binding var profile: InputProfile
    let onReset: () -> Void
    @Environment(\.dismiss) private var dismiss

    var body: some View {
        NavigationStack {
            Form {
                Section("Name") { TextField("Name", text: $profile.name) }
                Section {
                    Picker("Touches outside controls", selection: $profile.touchMouse) {
                        ForEach(TouchMouseMode.allCases, id: \.self) { Text($0.label).tag($0) }
                    }
                    Picker("Virtual controller", selection: $profile.padSlot) {
                        ForEach(0..<InputHub.padSlots, id: \.self) { Text("Player \($0 + 1)").tag($0) }
                    }
                    Picker("Physical controller", selection: Binding(
                        get: { profile.controller == nil ? 0 : profile.controller == .keyboardMouse ? 2 : 1 },
                        set: { profile.controller = $0 == 0 ? nil : $0 == 2 ? .keyboardMouse : .standard })) {
                        Text("As in Settings").tag(0)
                        Text("Standard (XInput)").tag(1)
                        Text("Keyboard and mouse").tag(2)
                    }
                } header: { Text("Behaviour") } footer: {
                    Text("Controller buttons in this profile are player \(profile.padSlot + 1) to Windows (XInput).")
                }
                if profile.builtin != nil {
                    Section {
                        Button("Reset to default", role: .destructive) {
                            onReset()
                            dismiss()
                        }
                    }
                }
            }
            .navigationTitle("Profile")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar { ToolbarItem(placement: .confirmationAction) { Button("Done") { dismiss() } } }
        }
    }
}
