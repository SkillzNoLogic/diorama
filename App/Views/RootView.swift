import SwiftUI

struct RootView: View {
    @Environment(BottleStore.self) private var store
    @Environment(WineSession.self) private var session
    @State private var showNewBottle = false
    @State private var showJIT = false

    var body: some View {
        @Bindable var store = store
        @Bindable var session = session
        NavigationSplitView {
            List {
                Section {
                    JITBanner().onTapGesture { showJIT = true }
                }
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
                                    Text("\(bottle.windowsVersion.label) · \(bottle.programs.count) programs")
                                        .font(.caption).foregroundStyle(.secondary)
                                }
                            } icon: { Image(systemName: "shippingbox") }
                        }
                    }
                    .onDelete { idx in idx.map { store.bottles[$0] }.forEach(store.delete) }
                }
            }
            .navigationTitle("WiniOS")
            .navigationDestination(for: UUID.self) { id in
                if let bottle = store.bottles.first(where: { $0.id == id }) {
                    BottleDetailView(bottle: bottle)
                }
            }
            .toolbar {
                Button { showNewBottle = true } label: { Label("New Bottle", systemImage: "plus") }
            }
        } detail: {
            ContentUnavailableView("Select a bottle", systemImage: "shippingbox")
        }
        .fullScreenCover(isPresented: $session.isPresented) { DesktopScreen().environment(session) }
        .sheet(isPresented: $showNewBottle) { NewBottleView() }
        .sheet(isPresented: $showJIT) { NavigationStack { JITStatusView() } }
        .alert("Error", isPresented: Binding(get: { store.lastError != nil },
                                             set: { if !$0 { store.lastError = nil } })) {
            Button("OK") {}
        } message: { Text(store.lastError ?? "") }
    }
}
