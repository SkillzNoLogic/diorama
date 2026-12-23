import Foundation

/// What the app and its JIT helper extension say to each other: one request, one answer, as
/// JSON in the extension request's items. Compiled into both.
///
/// `pairing` is a private key (PairingRecord). It exists in these messages and in the
/// Keychain only; never log a request.
struct JITHelperRequest: Codable {
    enum Operation: String, Codable {
        /// Reach the device's debug service through the VPN tunnel and see to it that the
        /// Developer Disk Image is installed (once per restart of the device; downloads it).
        case prepare
        /// Attach the debugger to `pid` and serve it. Answered when the debugger has left.
        case enable
    }
    static let itemKey = "dev.winios.jit.request"

    var operation: Operation
    var pid: Int32
    var pairing: Data
}

struct JITHelperResponse: Codable {
    static let itemKey = "dev.winios.jit.response"

    var ok: Bool
    var message: String
}

enum DebugService {
    /// The device as seen through LocalDevVPN's loopback tunnel.
    static let address = "10.7.0.1"
    static let defaultPort: UInt16 = 49152
}
