import CryptoKit
import Foundation
import Security

/// The pairing record: the key this app uses to prove to the device that it is a paired
/// computer. Whoever has it, and reaches the device's debug service, can debug and install apps
/// on the device. So it lives in the Keychain only, on this device only, readable only while
/// the device is unlocked; never in Documents (the Files app and Windows programs see
/// that folder), never in a log, never in an error text.
enum PairingRecord {
    struct Problem: LocalizedError {
        var message: String
        var errorDescription: String? { message }
    }

    /// A property list with an identifier and an Ed25519 key pair that belongs together. Same
    /// format as StikDebug's remote pairing file.
    static func validate(_ data: Data) throws {
        guard !data.isEmpty, data.count < 1 << 16,
              let plist = try? PropertyListSerialization.propertyList(from: data, format: nil) as? [String: Any],
              let identifier = plist["identifier"] as? String, !identifier.isEmpty,
              let publicKey = plist["public_key"] as? Data, let privateKey = plist["private_key"] as? Data, privateKey.count == 32,
              let key = try? Curve25519.Signing.PrivateKey(rawRepresentation: privateKey),
              key.publicKey.rawRepresentation == publicKey else {
            throw Problem(message: "That isn't a remote pairing file (the kind StikDebug uses on iOS 27).")
        }
    }

    // MARK: Keychain

    private static let item: [String: Any] = [
        kSecClass as String: kSecClassGenericPassword,
        kSecAttrService as String: "dev.winios.jit",
        kSecAttrAccount as String: "pairing",
    ]

    static func store(_ data: Data) throws {
        try validate(data)
        var add = item
        add[kSecValueData as String] = data
        add[kSecAttrAccessible as String] = kSecAttrAccessibleWhenUnlockedThisDeviceOnly
        add[kSecAttrSynchronizable as String] = false
        SecItemDelete(item as CFDictionary)
        let status = SecItemAdd(add as CFDictionary, nil)
        guard status == errSecSuccess else { throw Problem(message: "The pairing couldn't be saved in the Keychain (\(status)).") }
    }

    static func load() throws -> Data {
        var query = item
        query[kSecReturnData as String] = true
        var result: CFTypeRef?
        let status = SecItemCopyMatching(query as CFDictionary, &result)
        guard status == errSecSuccess, let data = result as? Data else {
            throw Problem(message: status == errSecItemNotFound ? "Diorama isn't paired with this device yet."
                          : "The pairing couldn't be read from the Keychain (\(status)).")
        }
        return data
    }

    /// Asks for the item's existence only; the key isn't read.
    static var exists: Bool { SecItemCopyMatching(item as CFDictionary, nil) == errSecSuccess }

    static func forget() { SecItemDelete(item as CFDictionary) }
}
