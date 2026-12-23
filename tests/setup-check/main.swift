import Foundation

var failures = 0
func check(_ ok: Bool, _ what: String) { print(ok ? "PASS" : "FAIL", what); if !ok { failures += 1 } }
let now = Date(timeIntervalSince1970: 1_800_000_000)
func item(_ facts: SetupFacts, _ id: String) -> SetupItem? { SetupCheck.items(facts, now: now).first { $0.id == id } }

// Nothing measured: only the debugger line, which is always known.
check(SetupCheck.items(SetupFacts(), now: now).map(\.id) == ["debugger"], "unmeasured facts have no line")

check(item(SetupFacts(codesignFlags: 0x4), "signature")?.state == .good, "get-task-allow set")
check(item(SetupFacts(codesignFlags: 0x1), "signature")?.state == .attention, "get-task-allow missing")
check(item(SetupFacts(debuggerAttached: true), "debugger")?.fix == nil, "attached needs no fix")
check(item(SetupFacts(wasDebugged: true), "debugger")?.value == "No, it has left", "debugger left")

let gb: UInt64 = 1 << 30
check(item(SetupFacts(memoryEntitlement: true, memoryLimit: 6 * gb), "memory") ==
      SetupItem(id: "memory", title: "Memory limit", value: "Raised, 6.0 GB", state: .good, fix: nil), "raised limit")
check(item(SetupFacts(memoryLimit: 3 * gb), "memory")?.state == .information, "unknown entitlement is not judged")
let dropped = item(SetupFacts(memoryEntitlement: false, memoryInProfile: true, memoryLimit: 3 * gb), "memory")
let absent = item(SetupFacts(memoryEntitlement: false, memoryInProfile: false, memoryLimit: 3 * gb), "memory")
check(dropped?.state == .attention && absent?.state == .attention && dropped?.fix != absent?.fix, "dropped and absent differ")

func expiry(_ days: Double) -> SetupItem? { item(SetupFacts(signatureExpires: now.addingTimeInterval(days * 86400)), "expiry") }
check(expiry(6.5)?.value == "6 days" && expiry(6.5)?.state == .good, "six days left")
check(expiry(1.5)?.value == "1 day" && expiry(1.5)?.state == .attention, "one day left")
check(expiry(0.5)?.value == "Less than a day" && expiry(-1)?.value == "Expired", "last day and expired")

let missing = SetupFacts(helper: HelperFacts(installed: false, paired: false, tunnelUp: false))
check(["helper", "pairing", "tunnel"].allSatisfy { item(missing, $0)?.state == .attention }, "helper lines")
check(SetupCheck.items(missing, now: now).allSatisfy { $0.state != .attention || $0.fix != nil }, "every problem has a fix")

// A profile: CMS bytes around a plist in clear text.
let plist: [String: Any] = ["ExpirationDate": now, "Entitlements": ["get-task-allow": true, "x": "y"]]
let xml = try PropertyListSerialization.data(fromPropertyList: plist, format: .xml, options: 0)
let profile = ProvisioningProfile(data: Data([0x30, 0x82, 0xFF, 0x00]) + xml + Data([0x00, 0x80, 0xFE]))
check(profile?.expires == now && profile?.grants("get-task-allow") == true && profile?.grants("x") == false, "profile read")
check(ProvisioningProfile(data: Data([1, 2, 3])) == nil, "garbage is no profile")

print(failures == 0 ? "ok" : "\(failures) failed")
exit(failures == 0 ? 0 : 1)
