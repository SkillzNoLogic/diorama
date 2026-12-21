import SwiftUI

/// The input button on the running desktop (next to the session capsule): touch controls on
/// or off, the profile, the PC keyboard, the Input Builder, mouse capture. One menu, so it
/// costs one small spot on the screen.
struct InputSessionMenu: View {
    @Environment(InputSystem.self) private var input
    @State private var editing: InputProfile?
    @State private var showProfiles = false

    var body: some View {
        @Bindable var input = input
        Menu {
            Toggle(isOn: $input.settings.showTouchControls) { Label("Touch controls", systemImage: "circle.grid.cross") }
            Picker(selection: Binding(get: { input.activeProfileID }, set: { input.activeProfileID = $0 })) {
                ForEach(input.profiles) { Text($0.name).tag(UUID?.some($0.id)) }
            } label: { Label("Profile: \(input.activeProfile?.name ?? "none")", systemImage: "person.crop.rectangle.stack") }
            .pickerStyle(.menu)
            Button {
                input.pcKeyboardShown.toggle()
            } label: { Label(input.pcKeyboardShown ? "Hide PC keyboard" : "PC keyboard", systemImage: "keyboard") }
            Button {
                if let p = input.activeProfile { editing = p }
            } label: { Label("Edit controls…", systemImage: "slider.horizontal.3") }
            Button { showProfiles = true } label: { Label("Profiles and settings…", systemImage: "gearshape") }
            Picker(selection: $input.settings.capture) {
                ForEach(CaptureMode.allCases, id: \.self) { Text($0.label).tag($0) }
            } label: { Label(input.mouseCaptured ? "Mouse: captured" : "Mouse: pointer", systemImage: "computermouse") }
            .pickerStyle(.menu)
        } label: {
            Image(systemName: "gamecontroller")
                .font(.system(size: 14, weight: .semibold))
                .foregroundStyle(.white)
                .frame(width: 44, height: 28)
                .background(.black.opacity(0.55), in: Capsule())
                .overlay(Capsule().strokeBorder(.white.opacity(0.35), lineWidth: 1))
                .opacity(0.7)
                .padding(4)
                .contentShape(Rectangle())
        }
        .accessibilityLabel("Controls")
        .fullScreenCover(item: $editing, onDismiss: { input.builderShown = false }) { p in
            InputBuilderView(profile: p, overDesktop: true)
                .presentationBackground(.clear)
                .onAppear { input.builderShown = true }
        }
        .sheet(isPresented: $showProfiles) {
            SettingsView().environment(input)
        }
    }
}
