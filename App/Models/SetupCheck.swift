import Foundation

/// The judgements behind the setup check (Views/SetupCheckView.swift): measured facts in, one
/// line per fact out. No UIKit and no measuring here, so tests/setup-check runs it on the Mac.
/// A fact that couldn't be measured is nil, and then has no line at all.
struct SetupFacts {
    /// Code-signing flags of this process (csops); 0 = unreadable.
    var codesignFlags: UInt32 = 0
    var debuggerAttached = false
    var wasDebugged = false
    /// Result of the JIT memory test, when it was run in this session.
    var jitTest: JITTestOutcome?
    /// The increased-memory-limit entitlement in this process's own signature.
    var memoryEntitlement: Bool?
    /// The same entitlement in the provisioning profile the app was signed with.
    var memoryInProfile: Bool?
    /// What iOS lets the app use: used now + still available.
    var memoryLimit: UInt64?
    var developerMode: Bool?
    var signatureExpires: Date?
    /// Only with the built-in JIT method; nil otherwise.
    var helper: HelperFacts?
}

struct HelperFacts {
    var installed: Bool
    var paired: Bool
    /// The phone routes the debug service's address through a VPN tunnel now.
    var tunnelUp: Bool
}

struct JITTestOutcome: Equatable {
    enum Result { case passed, skipped, failed }
    var result: Result
    var message: String
}

struct SetupItem: Identifiable, Equatable {
    enum State { case good, attention, information }
    var id: String
    var title: String
    var value: String
    var state: State
    /// One short sentence on what to do; nil when there is nothing to fix.
    var fix: String?
}

enum SetupCheck {
    /// CS_GET_TASK_ALLOW: a debugger may attach to this process.
    static let getTaskAllow: UInt32 = 0x4

    static func items(_ facts: SetupFacts, now: Date = Date()) -> [SetupItem] {
        var items: [SetupItem] = []

        if facts.codesignFlags != 0 {
            let allowed = facts.codesignFlags & getTaskAllow != 0
            items.append(SetupItem(id: "signature", title: "Signature allows a debugger", value: allowed ? "Yes" : "No",
                                   state: allowed ? .good : .attention,
                                   fix: allowed ? nil : "Sign Diorama again with a development certificate (Sideloadly or Xcode do this); without it JIT can't work."))
        }

        items.append(SetupItem(id: "debugger", title: "Debugger attached",
                               value: facts.debuggerAttached ? "Yes" : facts.wasDebugged ? "No, it has left" : "No",
                               state: facts.debuggerAttached ? .good : .attention,
                               fix: facts.debuggerAttached ? nil : "Enable JIT on the JIT screen; you need it again each time Diorama starts."))

        if let test = facts.jitTest {
            switch test.result {
            case .passed: items.append(SetupItem(id: "jit-test", title: "JIT memory test", value: "Passed", state: .good, fix: nil))
            case .skipped: items.append(SetupItem(id: "jit-test", title: "JIT memory test", value: "Not run", state: .information, fix: test.message))
            case .failed: items.append(SetupItem(id: "jit-test", title: "JIT memory test", value: "Failed", state: .attention, fix: test.message))
            }
        }

        if let item = memoryItem(facts) { items.append(item) }

        if let on = facts.developerMode {
            items.append(SetupItem(id: "developer-mode", title: "Developer Mode", value: on ? "On" : "Off", state: on ? .good : .attention,
                                   fix: on ? nil : "Turn it on in Settings, Privacy & Security, Developer Mode, then restart the device."))
        }

        if let expires = facts.signatureExpires {
            items.append(expiryItem(expires, now: now))
        }

        if let helper = facts.helper {
            items.append(SetupItem(id: "helper", title: "JIT helper", value: helper.installed ? "Installed" : "Missing",
                                   state: helper.installed ? .good : .attention,
                                   fix: helper.installed ? nil : "Install Diorama again and keep its app extension, or choose StikDebug on the JIT screen."))
            items.append(SetupItem(id: "pairing", title: "Paired with this device", value: helper.paired ? "Yes" : "No",
                                   state: helper.paired ? .good : .attention,
                                   fix: helper.paired ? nil : "Pair once on the JIT screen, under Built-in JIT."))
            items.append(SetupItem(id: "tunnel", title: "LocalDevVPN tunnel", value: helper.tunnelUp ? "Connected" : "Not connected",
                                   state: helper.tunnelUp ? .good : .attention,
                                   fix: helper.tunnelUp ? nil : "Connect LocalDevVPN (free, App Store); Enable JIT on the JIT screen opens it for you."))
        }
        return items
    }

    private static func memoryItem(_ facts: SetupFacts) -> SetupItem? {
        let limit = facts.memoryLimit.map { String(format: "%.1f GB", Double($0) / 1_073_741_824) }
        guard let signed = facts.memoryEntitlement else {
            // Can't tell whether the limit is the raised one: say what it is, judge nothing.
            return limit.map { SetupItem(id: "memory", title: "Memory limit", value: $0, state: .information, fix: nil) }
        }
        let value = [signed ? "Raised" : "Standard", limit].compactMap { $0 }.joined(separator: ", ")
        if signed { return SetupItem(id: "memory", title: "Memory limit", value: value, state: .good, fix: nil) }
        let fix = facts.memoryInProfile == true
            ? "The signing tool left out the increased-memory-limit entitlement although your profile has it: sign with Xcode or another tool that keeps it."
            : "The signature lacks the increased-memory-limit entitlement, so big programs such as Steam may run out of memory: sign with a tool that asks for it, such as Xcode."
        return SetupItem(id: "memory", title: "Memory limit", value: value, state: .attention, fix: fix)
    }

    private static func expiryItem(_ expires: Date, now: Date) -> SetupItem {
        let left = expires.timeIntervalSince(now)
        let days = Int(left / 86400)
        let value = left <= 0 ? "Expired" : days == 0 ? "Less than a day" : "\(days) day\(days == 1 ? "" : "s")"
        let soon = left < 2 * 86400
        return SetupItem(id: "expiry", title: "Signature valid for", value: value, state: soon ? .attention : .good,
                         fix: soon ? "Install Diorama again over this copy with the same Apple ID; your bottles stay." : nil)
    }
}

/// What the app needs from its own embedded.mobileprovision.
struct ProvisioningProfile {
    var expires: Date?
    var entitlements: [String: Any]

    /// The file is a signed (CMS) container with the property list in clear text inside.
    init?(data: Data) {
        guard let start = data.range(of: Data("<?xml".utf8)),
              let end = data.range(of: Data("</plist>".utf8), in: start.lowerBound..<data.endIndex),
              let plist = try? PropertyListSerialization.propertyList(from: data.subdata(in: start.lowerBound..<end.upperBound),
                                                                      format: nil) as? [String: Any] else { return nil }
        expires = plist["ExpirationDate"] as? Date
        entitlements = plist["Entitlements"] as? [String: Any] ?? [:]
    }

    func grants(_ key: String) -> Bool { entitlements[key] as? Bool ?? false }
}
