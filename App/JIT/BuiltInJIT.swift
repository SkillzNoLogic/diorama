// SPDX-License-Identifier: GPL-3.0-or-later
// Starting an app extension of our own by its bundle ID is from Madeira's JITBuiltInHost.swift
// (https://github.com/willfaust/madeira, commit fbad430, GPL-3.0-or-later). Changed for Diorama.
import Foundation
import Observation

/// Who attaches the debugger that JIT needs (JIT screen). StikDebug is the default until the
/// built-in way is proven on a device.
enum JITMethod: String, CaseIterable, Identifiable {
    case stikDebug, builtIn
    static let key = "jitMethod"
    var id: String { rawValue }
    var label: String { self == .stikDebug ? "StikDebug" : "Built-in (experimental)" }

    /// Whether this build was made with the helper (project-jit-helper.yml). Without it there is no choice to show.
    static let hasHelper = Bundle.main.object(forInfoDictionaryKey: "WiniOSJITHelper") as? String == "1"

    static var current: JITMethod {
        guard hasHelper else { return .stikDebug }
        return UserDefaults.standard.string(forKey: key).flatMap(JITMethod.init(rawValue:)) ?? .stikDebug
    }
}

/// Turns on JIT without StikDebug: connects LocalDevVPN, then has the helper extension
/// (App/JITHelper) attach iOS's own debugger to this process. The helper stays attached until
/// wi_jit asks it to leave (wi_jit_detach) or the app ends.
@MainActor
@Observable
final class BuiltInJIT {
    static let shared = BuiltInJIT()

    enum Phase: Equatable {
        case idle
        case working(String)
        /// The debugger was attached and has left; what the helper says about it.
        case ended(String)
        case failed(String)
    }

    private(set) var phase = Phase.idle
    /// LocalDevVPN isn't installed: the JIT screen offers its App Store page.
    private(set) var needsLocalDevVPN = false

    var isWorking: Bool { if case .working = phase { true } else { false } }

    @ObservationIgnored private var requests: [HelperRequest] = []

    private init() {}

    /// Why this copy can't use the helper at all, or nil.
    static var unavailable: String? {
        if getenv("LC_HOME_PATH") != nil { return "The JIT helper can't run inside LiveContainer. Use StikDebug." }
        guard helperIdentifier != nil else {
            return "This copy has no JIT helper: the signing tool removed it. Install Diorama again and keep its app extension, or use StikDebug."
        }
        return nil
    }

    /// The helper's bundle ID as installed: signing tools rename it together with the app's.
    static var helperIdentifier: String? {
        Bundle.main.builtInPlugInsURL.flatMap { Bundle(url: $0.appendingPathComponent("DioramaJITHelper.appex")) }?.bundleIdentifier
    }

    static var facts: HelperFacts {
        HelperFacts(installed: helperIdentifier != nil, paired: PairingRecord.exists, tunnelUp: LocalDevVPN.tunnelUp)
    }

    func enable() {
        guard !isWorking, !wi_jit_debugger_attached() else { return }
        needsLocalDevVPN = false
        phase = .working("Checking…")
        Task {
            do {
                if let reason = Self.unavailable { throw Failure(reason) }
                let pairing = try PairingRecord.load()
                if !LocalDevVPN.tunnelUp {
                    phase = .working("Connecting LocalDevVPN…")
                    switch await LocalDevVPN.connect() {
                    case .connected: break
                    case .notConnected: throw Failure("LocalDevVPN didn't connect. Open it, connect, and try again.")
                    case .notInstalled:
                        needsLocalDevVPN = true
                        throw Failure("LocalDevVPN isn't installed. It's free in the App Store.")
                    }
                }
                phase = .working("Preparing the device's debugger. After a restart this downloads about 20 MB…")
                try check(await send(JITHelperRequest(operation: .prepare, pid: getpid(), pairing: pairing)))
                phase = .working("Attaching…")
                // Answered only when the debugger has left. JITMonitor sees it attach.
                let end = try check(await send(JITHelperRequest(operation: .enable, pid: getpid(), pairing: pairing)))
                phase = .ended(end)
            } catch {
                phase = .failed(error.localizedDescription)
            }
            if case .failed(let why) = phase { DiagnosticReport.log("built-in jit: \(why)") }
            if case .ended(let why) = phase { DiagnosticReport.log("built-in jit: \(why)") }
            JITMonitor.shared.refresh()
        }
    }

    @discardableResult
    private func check(_ response: JITHelperResponse) throws -> String {
        guard response.ok else { throw Failure(response.message) }
        return response.message
    }

    fileprivate struct Failure: LocalizedError {
        var errorDescription: String?
        init(_ text: String) { errorDescription = text }
    }

    // MARK: The extension

    private func send(_ message: JITHelperRequest) async throws -> JITHelperResponse {
        guard let identifier = Self.helperIdentifier else { throw Failure("The JIT helper is missing.") }
        if NSClassFromString("NSExtension") == nil {
            dlopen("/System/Library/Frameworks/ExtensionFoundation.framework/ExtensionFoundation", RTLD_NOW)
        }
        guard let type = NSClassFromString("NSExtension"),
              (type as AnyObject).responds(to: NSSelectorFromString("extensionWithIdentifier:error:")) else {
            throw Failure("This iOS version doesn't let Diorama start its JIT helper. Use StikDebug.")
        }
        let found: AnyObject
        do { found = try unsafeBitCast(type as AnyObject, to: NSExtensionClass.self).extension(withIdentifier: identifier) } catch {
            throw Failure("iOS doesn't know Diorama's JIT helper (\(error.localizedDescription)). Install Diorama again and keep its app extension, or use StikDebug.")
        }
        for name in ["beginExtensionRequestWithInputItems:completion:", "setRequestCompletionBlock:", "setRequestCancellationBlock:", "setRequestInterruptionBlock:"]
        where !found.responds(to: NSSelectorFromString(name)) {
            throw Failure("This iOS version doesn't let Diorama start its JIT helper. Use StikDebug.")
        }
        let data = try JSONEncoder().encode(message)
        let request = HelperRequest(found)
        requests.append(request)
        defer { requests.removeAll { $0 === request } }
        return try await withCheckedThrowingContinuation { request.begin(data, $0) }
    }
}

/// The private NSExtension API (ExtensionFoundation), as far as it is used.
@objc private protocol NSExtensionClass {
    @objc(extensionWithIdentifier:error:)
    func `extension`(withIdentifier identifier: String) throws -> AnyObject
}

@objc private protocol NSExtensionInstance {
    @objc(beginExtensionRequestWithInputItems:completion:)
    func beginExtensionRequest(withInputItems items: [Any], completion: @escaping (NSUUID?) -> Void)
    @objc(setRequestCompletionBlock:)
    func setRequestCompletionBlock(_ block: @escaping (NSUUID?, [Any]?) -> Void)
    @objc(setRequestCancellationBlock:)
    func setRequestCancellationBlock(_ block: @escaping (NSUUID?, NSError?) -> Void)
    @objc(setRequestInterruptionBlock:)
    func setRequestInterruptionBlock(_ block: @escaping (NSUUID?) -> Void)
}

/// One request to the helper: the first of its possible ends counts. Its blocks arrive on any
/// queue.
private final class HelperRequest: @unchecked Sendable {
    private let instance: AnyObject
    private let lock = NSLock()
    private var continuation: CheckedContinuation<JITHelperResponse, Error>?

    init(_ instance: AnyObject) { self.instance = instance }

    func begin(_ data: Data, _ continuation: CheckedContinuation<JITHelperResponse, Error>) {
        self.continuation = continuation
        let shim = unsafeBitCast(instance, to: NSExtensionInstance.self)
        shim.setRequestCompletionBlock { [weak self] _, items in
            let answer = (items?.first as? NSExtensionItem)?.userInfo?[JITHelperResponse.itemKey] as? Data
            if let response = answer.flatMap({ try? JSONDecoder().decode(JITHelperResponse.self, from: $0) }) {
                self?.end(.success(response))
            } else { self?.fail("The JIT helper finished without an answer.") }
        }
        shim.setRequestCancellationBlock { [weak self] _, error in
            self?.fail("The JIT helper stopped: \(error?.localizedDescription ?? "cancelled").")
        }
        shim.setRequestInterruptionBlock { [weak self] _ in
            self?.fail("iOS ended the JIT helper. Close and reopen Diorama before you try again.")
        }
        let item = NSExtensionItem()
        item.userInfo = [JITHelperRequest.itemKey: data]
        shim.beginExtensionRequest(withInputItems: [item]) { [weak self] id in
            if id == nil { self?.fail("iOS didn't start the JIT helper. Install Diorama again and keep its app extension, or use StikDebug.") }
        }
    }

    private func fail(_ text: String) { end(.failure(BuiltInJIT.Failure(text))) }

    private func end(_ result: Result<JITHelperResponse, Error>) {
        let waiting = lock.withLock { () -> CheckedContinuation<JITHelperResponse, Error>? in
            defer { continuation = nil }
            return continuation
        }
        waiting?.resume(with: result)
    }
}
