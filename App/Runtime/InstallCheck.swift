import Darwin
import Foundation
import os

/// Measures how this copy of the app is signed and what iOS allows it (SetupFacts). Every
/// value is read from the system when asked; nil means it can't be read here.
enum InstallCheck {
    static let memoryEntitlement = "com.apple.developer.kernel.increased-memory-limit"

    static func facts(jitTest: JITTestOutcome?, helper: HelperFacts?) -> SetupFacts {
        let profile = Self.profile
        return SetupFacts(codesignFlags: wi_codesign_flags(),
                          debuggerAttached: wi_jit_debugger_attached(),
                          wasDebugged: wi_process_is_debugged(),
                          jitTest: jitTest,
                          memoryEntitlement: signatureHas(memoryEntitlement),
                          memoryInProfile: profile?.grants(memoryEntitlement),
                          memoryLimit: memoryLimit,
                          developerMode: developerMode,
                          signatureExpires: profile?.expires,
                          helper: helper)
    }

    /// Doesn't change while the app is installed.
    private static let profile: ProvisioningProfile? = Bundle.main.url(forResource: "embedded", withExtension: "mobileprovision")
        .flatMap { try? Data(contentsOf: $0) }.flatMap(ProvisioningProfile.init(data:))

    /// Whether this process's signature has a true entitlement. SecTask is public on macOS
    /// and exported but undeclared on iOS, so it is looked up by name: if it ever goes, the
    /// answer is nil.
    static func signatureHas(_ entitlement: String) -> Bool? {
        typealias Create = @convention(c) (CFAllocator?) -> Unmanaged<CFTypeRef>?
        typealias Copy = @convention(c) (CFTypeRef, CFString, UnsafeMutablePointer<Unmanaged<CFError>?>?) -> Unmanaged<CFTypeRef>?
        guard let security = dlopen("/System/Library/Frameworks/Security.framework/Security", RTLD_NOW),
              let create = dlsym(security, "SecTaskCreateFromSelf"),
              let copy = dlsym(security, "SecTaskCopyValueForEntitlement"),
              let task = unsafeBitCast(create, to: Create.self)(nil)?.takeRetainedValue() else { return nil }
        var error: Unmanaged<CFError>?
        let value = unsafeBitCast(copy, to: Copy.self)(task, entitlement as CFString, &error)?.takeRetainedValue()
        if let error { error.release(); return nil }
        return (value as? NSNumber)?.boolValue ?? false
    }

    /// Memory the app uses now plus what iOS says is left before it ends the app. Grows
    /// when iOS raises the limit (Game Mode), so it is read fresh each time.
    static var memoryLimit: UInt64? {
        let available = UInt64(os_proc_available_memory())
        guard available > 0 else { return nil }        // 0: no limit, or not reported
        var info = task_vm_info_data_t()
        var count = mach_msg_type_number_t(MemoryLayout<task_vm_info_data_t>.size / MemoryLayout<natural_t>.size)
        let result = withUnsafeMutablePointer(to: &info) {
            $0.withMemoryRebound(to: integer_t.self, capacity: Int(count)) {
                task_info(mach_task_self_, task_flavor_t(TASK_VM_INFO), $0, &count)
            }
        }
        guard result == KERN_SUCCESS else { return nil }
        return available + UInt64(info.phys_footprint)
    }

    /// nil when the sandbox doesn't let the app read it.
    static var developerMode: Bool? {
        var value: Int32 = 0
        var size = MemoryLayout<Int32>.size
        guard sysctlbyname("security.mac.amfi.developer_mode_status", &value, &size, nil, 0) == 0 else { return nil }
        return value != 0
    }
}
