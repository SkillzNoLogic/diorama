// SPDX-License-Identifier: GPL-3.0-or-later
// How the app stays alive while the user is in Settings (continued-processing task, else the short
// background time) and shows the code there is from Madeira's JITPairing.swift
// (https://github.com/willfaust/madeira, commit fbad430, GPL-3.0-or-later). The pairing itself:
// Pairing/ (from Porthole). Written for Diorama.
import BackgroundTasks
import Observation
import UIKit
import UserNotifications

/// Pairs this device with itself: the app plays the computer that Settings > Privacy & Security >
/// Developer Mode offers to pair with (iOS 27), and keeps the resulting key in the Keychain.
@MainActor
@Observable
final class OnDevicePairing {
    static let shared = OnDevicePairing()
    /// Settings shows "Pair with Diorama".
    static let hostName = "Diorama"
    private static let timeout: TimeInterval = 300

    enum Phase: Equatable {
        case idle
        /// Announced; the user has to choose this app in Settings.
        case waiting
        /// Settings asks for this code.
        case code(String)
        case paired
        case failed(String)
    }

    private(set) var phase = Phase.idle
    /// The last try failed but the app is still waiting for another.
    private(set) var note: String?
    /// iOS refused the background task: about 30 s in Settings, not five minutes.
    private(set) var shortTime = false

    var isActive: Bool {
        switch phase {
        case .waiting, .code: true
        default: false
        }
    }

    @ObservationIgnored private var host: RemotePairingHost?
    @ObservationIgnored private var deadline: Timer?
    @ObservationIgnored private var grace = UIBackgroundTaskIdentifier.invalid
    @ObservationIgnored private var continued: BGContinuedProcessingTask?
    @ObservationIgnored private var registered = false

    private init() {}

    func start() {
        guard !isActive else { return }
        note = nil
        shortTime = false
        phase = .waiting
        // The code has to be readable while Settings is in front.
        UNUserNotificationCenter.current().requestAuthorization(options: [.alert, .sound]) { _, _ in }
        beginBackground()
        deadline = Timer.scheduledTimer(withTimeInterval: Self.timeout, repeats: false) { [weak self] _ in
            MainActor.assumeIsolated { self?.end(.failed("Nothing was paired within five minutes. Start again when you are ready.")) }
        }
        let host = RemotePairingHost(displayName: Self.hostName)
        self.host = host
        host.onLog = { NSLog("pairing: %@", $0) }      // steps and sizes only
        host.onPIN = { [weak self] code in Task { @MainActor in self?.show(code, from: host) } }
        host.onAttemptFailed = { [weak self] why in
            Task { @MainActor in
                guard let self, self.host === host, self.isActive else { return }
                self.note = why
                self.phase = .waiting
            }
        }
        host.onBlocked = { [weak self] _ in
            Task { @MainActor in
                guard let self, self.host === host else { return }
                self.end(.failed("Diorama can't be found on the local network. Turn Wi-Fi on, and allow Diorama under Settings, Privacy & Security, Local Network."))
            }
        }
        Task { [weak self] in
            do {
                let result = try await host.run()
                guard let self, self.host === host else { return }
                do {
                    try PairingRecord.store(result.pairingFile)
                    self.end(.paired)
                } catch { self.end(.failed(error.localizedDescription)) }
            } catch {
                guard let self, self.host === host else { return }
                self.end(.failed(error.localizedDescription))
            }
        }
    }

    func cancel() { end(.idle) }

    private func show(_ code: String, from host: RemotePairingHost) {
        guard self.host === host, isActive else { return }
        phase = .code(code)
        continued?.updateTitle("Pairing code \(code)", subtitle: "Type it in Settings to pair with Diorama")
        continued?.progress.completedUnitCount = 1
        notify("Pairing code: \(code)", "Type it in Settings to pair with Diorama.")
    }

    private func end(_ result: Phase) {
        guard isActive else { return }
        phase = result
        let host = self.host
        self.host = nil
        host?.cancel()
        deadline?.invalidate()
        deadline = nil
        UNUserNotificationCenter.current().removeDeliveredNotifications(withIdentifiers: [Self.notification])
        if result == .paired { notify("Paired", "Go back to Diorama to turn on JIT.") }
        continued?.setTaskCompleted(success: result == .paired)
        continued = nil
        endGrace()
    }

    // MARK: Staying alive in the background

    private func beginBackground() {
        grace = UIApplication.shared.beginBackgroundTask(withName: "Pairing") { [weak self] in
            MainActor.assumeIsolated {
                guard let self else { return }
                if self.continued == nil {
                    self.end(.failed("iOS stopped Diorama before the pairing was done. Start again and go to Settings straight away."))
                }
                self.endGrace()
            }
        }
        // "<bundle ID>.pairing.*" from Info.plist. A signing tool that renames the bundle but not
        // this value makes iOS refuse the task; the short background time remains.
        let permitted = Bundle.main.object(forInfoDictionaryKey: "BGTaskSchedulerPermittedIdentifiers") as? [String] ?? []
        guard let pattern = permitted.first(where: { $0.hasSuffix(".pairing.*") }),
              let bundle = Bundle.main.bundleIdentifier, pattern.hasPrefix(bundle + ".") else { shortTime = true; return }
        let identifier = String(pattern.dropLast()) + "session"
        if !registered {
            registered = BGTaskScheduler.shared.register(forTaskWithIdentifier: identifier, using: .main) { task in
                MainActor.assumeIsolated { OnDevicePairing.shared.attach(task) }
            }
        }
        guard registered else { shortTime = true; return }
        let request = BGContinuedProcessingTaskRequest(identifier: identifier, title: "Pairing with Diorama",
                                                       subtitle: "Settings, Privacy & Security, Developer Mode")
        request.strategy = .fail
        Task { [weak self] in
            do { try await BGTaskScheduler.shared.submitTaskRequest(request) } catch { self?.shortTime = true }
        }
    }

    private func attach(_ task: BGTask) {
        guard isActive, let task = task as? BGContinuedProcessingTask else { task.setTaskCompleted(success: false); return }
        continued = task
        task.progress.totalUnitCount = 2
        task.expirationHandler = {
            Task { @MainActor in
                let pairing = OnDevicePairing.shared
                pairing.continued = nil
                task.setTaskCompleted(success: false)
                pairing.end(.failed("iOS stopped the pairing in the background. Start again."))
            }
        }
        if case .code(let code) = phase {
            task.updateTitle("Pairing code \(code)", subtitle: "Type it in Settings to pair with Diorama")
            task.progress.completedUnitCount = 1
        }
    }

    private func endGrace() {
        guard grace != .invalid else { return }
        UIApplication.shared.endBackgroundTask(grace)
        grace = .invalid
    }

    private static let notification = "dev.winios.pairing"
    private func notify(_ title: String, _ body: String) {
        guard UIApplication.shared.applicationState != .active else { return }
        let content = UNMutableNotificationContent()
        content.title = title
        content.body = body
        content.sound = .default
        UNUserNotificationCenter.current().add(UNNotificationRequest(identifier: Self.notification, content: content, trigger: nil))
    }
}
