import SwiftUI

/// The one settings screen: input devices, touch-control profiles, keyboard and mouse,
/// controllers, and what this build can do for graphics, sound, 32-bit and .NET
/// (Models/Capabilities.swift). Things the build lacks are shown as unavailable with the
/// reason, never as a switch that does nothing.
struct SettingsView: View {
    @Environment(InputSystem.self) private var input
    @Environment(\.dismiss) private var dismiss
    @State private var caps: [String: [Capability]] = [:]
    @State private var demoProfiles = false
    @State private var demoBuilder: InputProfile?
    @State private var demoKeyboard = false

    var body: some View {
        @Bindable var input = input
        NavigationStack {
            Form {
                Section("Input devices") {
                    device("Keyboard", input.hardwareKeyboardName, "keyboard")
                    device("Mouse", input.hardwareMouseName, "computermouse")
                    if input.connectedControllers.isEmpty {
                        device("Controller", nil, "gamecontroller")
                    } else {
                        ForEach(input.connectedControllers, id: \.self) { device("Controller", $0, "gamecontroller") }
                    }
                }
                Section {
                    NavigationLink { InputProfilesView() } label: {
                        LabeledContent("Profiles", value: input.activeProfile?.name ?? "\(input.profiles.count)")
                    }
                    Toggle("Show touch controls while playing", isOn: $input.settings.showTouchControls)
                } header: { Text("Touch controls") }
                Section {
                    Toggle("Key repeat", isOn: $input.settings.keyRepeat.enabled)
                    if input.settings.keyRepeat.enabled {
                        stepper("Delay", value: $input.settings.keyRepeat.delay, in: 0.15...1.0, step: 0.05, format: "%.2f s")
                        stepper("Rate", value: $input.settings.keyRepeat.rate, in: 5...50, step: 1, format: "%.0f per second")
                    }
                    Picker("Mouse capture", selection: $input.settings.capture) {
                        ForEach(CaptureMode.allCases, id: \.self) { Text($0.label).tag($0) }
                    }
                    stepper("Mouse speed", value: $input.settings.mouseSensitivity, in: 0.25...4, step: 0.25, format: "%.2f×")
                } header: { Text("Keyboard and mouse") } footer: {
                    Text("Keys are sent by position (scan codes): a keyboard with another layout types what a US keyboard has at that place unless the bottle's Windows layout is changed. Captured: games that hide or confine the cursor get relative motion. Pointer lock works on iPad only.")
                }
                Section {
                    Toggle("Use controllers", isOn: $input.settings.controllersEnabled)
                    Picker("Mapping", selection: Binding(
                        get: { input.settings.controller == .keyboardMouse ? 1 : 0 },
                        set: { input.settings.controller = $0 == 1 ? .keyboardMouse : .standard })) {
                        Text("Xbox controller (XInput)").tag(0)
                        Text("Keyboard and mouse").tag(1)
                    }
                    NavigationLink("Buttons and sticks") { ControllerMappingView(mapping: $input.settings.controller) }
                } header: { Text("Controllers") } footer: {
                    Text("Up to 4 controllers (MFi, Xbox, PlayStation and others iOS supports) appear to Windows as Xbox controllers, players 1 to 4 in connection order.")
                }
                capabilitySection("Input in this build", "input")
                capabilitySection("Graphics", "graphics")
                capabilitySection("Sound", "audio")
                capabilitySection("32-bit programs", "32bit")
                capabilitySection(".NET", "dotnet")
            }
            .navigationTitle("Settings")
            .toolbar { ToolbarItem(placement: .confirmationAction) { Button("Done") { dismiss() } } }
            .task { caps = await Task.detached { Capabilities.detect() }.value }
            .navigationDestination(isPresented: $demoProfiles) { InputProfilesView() }
            .fullScreenCover(item: $demoBuilder) { InputBuilderView(profile: $0) }
            .sheet(isPresented: $demoKeyboard) { PCKeyboardPreview().ignoresSafeArea().presentationDetents([.fraction(0.45)]) }
            .onAppear {
                input.hardware.start()      // the device list is live while Settings is open
                // -ui-show=input-profiles | input-builder[:<profile>] | input-keyboard (screenshots, UIHook.swift)
                let show = ProcessInfo.processInfo.arguments.first { $0.hasPrefix("-ui-show=input-") }?.dropFirst("-ui-show=".count)
                guard let show else { return }
                if show == "input-profiles" { demoProfiles = true }
                if show.hasPrefix("input-builder") {
                    let name = show.split(separator: ":").dropFirst().first.map(String.init) ?? "wasd-mouse"
                    demoBuilder = input.profile(named: name) ?? input.profiles.first
                }
                if show == "input-keyboard" { demoKeyboard = true }
            }
        }
    }

    private func device(_ kind: String, _ name: String?, _ symbol: String) -> some View {
        Label {
            LabeledContent(kind, value: name ?? "None connected")
        } icon: { Image(systemName: symbol) }
            .foregroundStyle(name == nil ? .secondary : .primary)
    }

    private func stepper(_ title: String, value: Binding<Double>, in range: ClosedRange<Double>, step: Double, format: String) -> some View {
        Stepper(value: value, in: range, step: step) {
            LabeledContent(title, value: String(format: format, value.wrappedValue))
        }
    }

    @ViewBuilder private func capabilitySection(_ title: String, _ key: String) -> some View {
        Section(title) {
            if let list = caps[key] {
                ForEach(list) { c in
                    VStack(alignment: .leading, spacing: 3) {
                        HStack {
                            Text(c.title)
                            Spacer()
                            Text(c.available ? "Available" : "Unavailable")
                                .font(.caption.weight(.semibold))
                                .foregroundStyle(c.available ? .green : .secondary)
                        }
                        Text(c.detail).font(.caption).foregroundStyle(.secondary)
                    }
                    .accessibilityElement(children: .combine)
                }
            } else {
                ProgressView()
            }
        }
    }
}

/// Every element of a controller: XInput button, other button, or keys / mouse.
struct ControllerMappingView: View {
    @Binding var mapping: ControllerMapping
    @State private var editing: ControllerElement?

    var body: some View {
        Form {
            Section("Buttons") {
                ForEach(ControllerElement.allCases, id: \.self) { e in
                    Button { editing = e } label: {
                        LabeledContent(e.label, value: mapping.actions(for: e).map(\.label).joined(separator: " + ").ifEmpty("Nothing"))
                    }
                    .foregroundStyle(.primary)
                }
                Button("All buttons back to XInput") { mapping.buttons = [:] }
            }
            stick("Left stick", $mapping.leftStick)
            stick("Right stick", $mapping.rightStick)
            Section("Triggers") {
                LabeledContent("Dead zone", value: "\(Int(mapping.triggerDeadZone * 100)) %")
                Slider(value: $mapping.triggerDeadZone, in: 0...0.4)
                LabeledContent("Pressed from (as a button)", value: "\(Int(mapping.triggerThreshold * 100)) %")
                Slider(value: $mapping.triggerThreshold, in: 0.1...0.9)
                Toggle("Rumble", isOn: $mapping.rumble)
            }
        }
        .navigationTitle("Controller")
        .sheet(item: $editing) { e in
            NavigationStack {
                Form {
                    Section {
                        ActionListEditor(actions: Binding(get: { mapping.actions(for: e) }, set: { mapping.buttons[e] = $0 }))
                    } footer: { Text("Default: \(e.defaultPad.label) of the Xbox controller.") }
                    Button("Back to \(e.defaultPad.label)") { mapping.buttons[e] = nil }
                }
                .navigationTitle(e.label)
                .navigationBarTitleDisplayMode(.inline)
            }
            .presentationDetents([.medium])
        }
    }

    private func stick(_ title: String, _ m: Binding<StickMapping>) -> some View {
        Section(title) {
            Picker("Does", selection: m.route) {
                ForEach(StickRoute.allCases, id: \.self) { Text($0.label).tag($0) }
            }
            LabeledContent("Dead zone", value: "\(Int(m.wrappedValue.deadZone * 100)) %")
            Slider(value: m.deadZone, in: 0...0.5)
            LabeledContent("Sensitivity", value: String(format: "%.1f×", m.wrappedValue.sensitivity))
            Slider(value: m.sensitivity, in: 0.3...3)
            Toggle("Invert vertical", isOn: m.invertY)
            if m.wrappedValue.route == .keys {
                ForEach([StickDirection.up, .right, .down, .left], id: \.self) { d in
                    HStack {
                        Text(d.arrow).frame(width: 24)
                        ActionListEditor(actions: Binding(get: { m.wrappedValue.keys[d].actions },
                                                          set: { m.wrappedValue.keys[d].actions = $0 }), allowPad: false, max: 3)
                    }
                }
            }
        }
    }
}

extension ControllerElement: Identifiable { var id: String { rawValue } }

private extension String {
    func ifEmpty(_ s: String) -> String { isEmpty ? s : self }
}

/// The PC keyboard outside a run (a look at it in Settings and in screenshots).
struct PCKeyboardPreview: UIViewRepresentable {
    func makeUIView(context: Context) -> PCKeyboardView { PCKeyboardView() }
    func updateUIView(_ view: PCKeyboardView, context: Context) {}
}
