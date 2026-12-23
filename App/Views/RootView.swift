import SwiftUI

struct RootView: View {
    @Environment(BottleStore.self) private var store
    @Environment(WineSession.self) private var session
    @State private var showNewBottle = false
    @State private var showJIT = false
    @State private var showSetup = false
    @State private var showAbout = false
    @State private var showSettings = false     // input, graphics, sound, 32-bit, .NET (App/Input/SettingsView.swift)
    @State private var path: [UUID] = []
    @State private var openedLastRun = false

    var body: some View {
        @Bindable var store = store
        @Bindable var session = session
        NavigationStack(path: $path) {
            List {
                Section {
                    JITBanner().onTapGesture { showJIT = true }
                    SetupCheckBanner { showSetup = true }
                }
                if session.isRunning, !session.isPresented { runningSection }
                Section("Bottles") {
                    if store.bottles.isEmpty {
                        Text("No bottles yet. A bottle is a separate Windows environment with its own C: drive.")
                            .foregroundStyle(.secondary)
                    }
                    ForEach(store.bottles) { bottle in
                        NavigationLink(value: bottle.id) {
                            Label {
                                VStack(alignment: .leading) {
                                    Text(bottle.name)
                                    Text(subtitle(for: bottle)).font(.caption).foregroundStyle(.secondary)
                                }
                            } icon: { Image(systemName: "shippingbox") }
                        }
                    }
                    .onDelete { idx in idx.map { store.bottles[$0] }.forEach(store.delete) }
                }
            }
            .navigationTitle("Diorama")
            .navigationDestination(for: UUID.self) { id in
                if let bottle = store.bottles.first(where: { $0.id == id }) {
                    BottleDetailView(bottle: bottle)
                } else {
                    ContentUnavailableView("Bottle deleted", systemImage: "shippingbox")
                }
            }
            .toolbar {
                ToolbarItem(placement: .topBarLeading) {
                    Button { showAbout = true } label: { Label("About", systemImage: "info.circle") }
                }
                ToolbarItem(placement: .topBarTrailing) {
                    Button { showNewBottle = true } label: { Label("New Bottle", systemImage: "plus") }
                }
                ToolbarItem(placement: .topBarTrailing) {
                    Button { showSettings = true } label: { Label("Settings", systemImage: "gearshape") }
                }
            }
        }
        .fullScreenCover(isPresented: $session.isPresented) { DesktopScreen().environment(session) }
        .sheet(isPresented: $showNewBottle) { NewBottleView().environment(store) }
        .sheet(isPresented: $showJIT) { NavigationStack { JITStatusView() } }
        .sheet(isPresented: $showSetup) { NavigationStack { SetupCheckView() } }
        .sheet(isPresented: $showAbout) { NavigationStack { AboutView() } }
        .sheet(isPresented: $showSettings) { SettingsView().environment(InputSystem.shared) }
        .alert("Error", isPresented: Binding(get: { store.lastError != nil },
                                             set: { if !$0 { store.lastError = nil } })) {
            Button("OK") {}
        } message: { Text(store.lastError ?? "") }
        .onAppear(perform: openLastRun)
    }

    /// A Windows program's end is the end of the app. When the app comes back, go to the
    /// bottle that ran it: its screen says what happened.
    private func openLastRun() {
        guard !openedLastRun else { return }
        openedLastRun = true
        UIHook.scheduleShots()
        #if DEBUG
        UIHook.desktopDemoIfAsked()
        #endif
        if let show = UIHook.show {
            UIHook.afterFirstTransition {
                switch show {
                case "about": showAbout = true
                case "new-bottle": showNewBottle = true
                case "jit": showJIT = true
                case "setup": showSetup = true
                case "settings", "input-profiles", "input-builder", "input-keyboard": showSettings = true
                default: break
                }
            }
        }
        if let wanted = UIHook.openBottle, let bottle = store.bottle(matching: wanted) {
            path = [bottle.id]
            return
        }
        guard path.isEmpty, !session.isRunning,
              let record = store.lastRuns.values.filter({ $0.isResolved && !$0.seen }).max(by: { $0.startedAt < $1.startedAt }),
              store.bottle(withID: record.bottleID) != nil else { return }
        path = [record.bottleID]
    }

    private func subtitle(for bottle: Bottle) -> String {
        if store.preparing.contains(bottle.id) { return "Setting up Windows…" }
        let count = bottle.programs.count
        return "\(bottle.windowsVersion.label) · \(count) program\(count == 1 ? "" : "s")"
    }

    private var runningSection: some View {
        Section("Running") {
            Button { session.showDesktop() } label: {
                Label {
                    VStack(alignment: .leading) {
                        Text(session.request?.title ?? "Windows program")
                        Text("Tap to return to the desktop").font(.caption).foregroundStyle(.secondary)
                    }
                } icon: { Image(systemName: "display") }
            }
        }
    }
}
