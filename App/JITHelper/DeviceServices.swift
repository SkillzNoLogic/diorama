// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0.
// If a copy of the MPL was not distributed with this file, You can obtain one at
// https://mozilla.org/MPL/2.0/.
//
// From StikJIT (https://github.com/StikDebug/StikJIT, commit a9ccad90c7a8, MPL-2.0; its files
// JITSession, DDISession, DeveloperDiskImageService, SynchronousDDIDownloader, EndpointProbe,
// RemotePairingPortResolver and IdeviceFFI), changed for Diorama: iOS 27 only (the disk image
// is always a cryptex), the pairing record comes from memory instead of a file, no JavaScript,
// a damaged download is fetched again.

#if canImport(idevice)
import CryptoKit
import Foundation
import Network
import idevice

struct DeviceError: LocalizedError {
    var message: String
    var errorDescription: String? { message }

    /// Throws what an idevice call returned, and frees it.
    static func check(_ what: String, _ call: () -> UnsafeMutablePointer<IdeviceFfiError>?) throws {
        guard let error = call() else { return }
        let detail = error.pointee.message.map { String(cString: $0) }
        let code = error.pointee.code
        idevice_error_free(error)
        throw DeviceError(message: "\(what): \(detail ?? "no details") (\(code))")
    }
}

/// The encrypted tunnel to this device's own developer services.
final class DeviceTunnel {
    private(set) var adapter: OpaquePointer?
    private(set) var handshake: OpaquePointer?

    init(pairing: Data, port: UInt16) throws {
        var record: OpaquePointer?
        try DeviceError.check("The pairing can't be read") {
            pairing.withUnsafeBytes { rp_pairing_file_from_bytes($0.bindMemory(to: UInt8.self).baseAddress, UInt(pairing.count), &record) }
        }
        defer { rp_pairing_file_free(record) }

        var address = sockaddr_in()
        address.sin_family = sa_family_t(AF_INET)
        address.sin_port = port.bigEndian
        inet_pton(AF_INET, DebugService.address, &address.sin_addr)
        do {
            try DeviceError.check("The device didn't accept the connection. If you changed the passcode or paired again elsewhere, pair again") {
                withUnsafePointer(to: &address) {
                    $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                        tunnel_create_rppairing($0, socklen_t(MemoryLayout<sockaddr_in>.size), "Diorama", record, nil, nil, &adapter, &handshake)
                    }
                }
            }
            guard adapter != nil, handshake != nil else { throw DeviceError(message: "The device's tunnel didn't open.") }
        } catch {
            free()
            throw error
        }
    }

    private func free() {
        if let handshake { rsd_handshake_free(handshake) }
        if let adapter { adapter_free(adapter) }
        handshake = nil
        adapter = nil
    }

    deinit { free() }
}

/// debugserver, through the tunnel.
final class DebugServer: DebugLink {
    private var proxy: OpaquePointer?
    private let tunnel: DeviceTunnel      // kept open

    init(tunnel: DeviceTunnel) throws {
        self.tunnel = tunnel
        try DeviceError.check("The device's debugger isn't available") {
            debug_proxy_connect_rsd(tunnel.adapter, tunnel.handshake, &proxy)
        }
        guard proxy != nil else { throw DeviceError(message: "The device's debugger isn't available.") }
        try DeviceError.check("debugserver") { debug_proxy_send_ack(proxy) }
        guard try command("QStartNoAckMode") == "OK" else { throw DeviceError(message: "The debugger refused the connection's mode.") }
        debug_proxy_set_ack_mode(proxy, 0)
    }

    func command(_ payload: String) throws -> String {
        guard let command = debugserver_command_new(payload, nil, 0) else { throw DeviceError(message: "Bad debugger command.") }
        defer { debugserver_command_free(command) }
        var response: UnsafeMutablePointer<CChar>?
        try DeviceError.check("The connection to the debugger ended") { debug_proxy_send_command(proxy, command, &response) }
        return Self.take(response)
    }

    func send(packets: [UInt8]) throws {
        try DeviceError.check("The connection to the debugger ended") {
            packets.withUnsafeBufferPointer { debug_proxy_send_raw(proxy, $0.baseAddress, UInt($0.count)) }
        }
    }

    func reply() throws -> String {
        var response: UnsafeMutablePointer<CChar>?
        try DeviceError.check("The connection to the debugger ended") { debug_proxy_read_response(proxy, &response) }
        return Self.take(response)
    }

    private static func take(_ response: UnsafeMutablePointer<CChar>?) -> String {
        guard let response else { return "" }
        defer { idevice_string_free(response) }
        return String(cString: response)
    }

    deinit { if let proxy { debug_proxy_free(proxy) } }
}

/// Apple's Developer Disk Image, which has debugserver. iOS checks Apple's signature on it
/// and forgets it when the device restarts.
enum DeveloperDiskImage {
    /// The files Apple ships in Xcode (build 27C47), republished by the pymobiledevice3 author. One fixed
    /// version with SHA-256 checksums: what is uploaded there later must not reach this app unseen.
    private static let source = URL(string: "https://github.com/doronz88/DeveloperDiskImage/raw/d35005adb77a9912fcacda65873cd7f08fb72f7f/PersonalizedImages/Xcode_iOS_DDI_Cryptex/")!
    private static let checksums = [
        "BuildManifest.plist": "82dfaea6380c3c4e4c9f2d367b0f8524d3ccf3669ad5ce7d4a4f84b9daed61cb",
        "Image.dmg": "e4b0de4bdf85edaacd01da60813e19aace08c727acb4ceb0e5309c7a3d2d8cea",
        "Image.dmg.trustcache": "d679b8aba65c3b38a0effb50c6e64865bcf83501bf614e212bd1343731b540ba",
        "Image.dmg.cryptex_info": "d4cc2a0ac05e7df055e508a121188f046e0c811fb51df3196b47fa6d27631dfc",
        "Image.dmg.root_hash": "757685da3dbc0d572682359ae9fb6ddcc53bf46f9af178359d55a03c6d40f500",
    ]
    private static let files = checksums.keys.sorted()
    private static var folder: URL {
        FileManager.default.urls(for: .cachesDirectory, in: .userDomainMask)[0].appendingPathComponent("DeveloperDiskImage", isDirectory: true)
    }

    static func isInstalled(_ tunnel: DeviceTunnel) throws -> Bool {
        var installed: UnsafeMutablePointer<InstalledCryptexC>?
        try DeviceError.check("The Developer Disk Image's state can't be read") {
            cryptexd_installed_ddi(tunnel.adapter, tunnel.handshake, &installed)
        }
        defer { if let installed { cryptexd_free_installed_cryptex(installed) } }
        return installed != nil
    }

    /// `tunnel` makes a new connection: the services close theirs after a request.
    static func installIfNeeded(tunnel: () throws -> DeviceTunnel) throws {
        if try isInstalled(tunnel()) { return }
        let wasCached = isCached
        if !wasCached { try download() }
        do {
            try install(tunnel())
        } catch {
            // Another run may have installed it meanwhile; or the saved files are damaged or
            // too old for this iOS version.
            if (try? isInstalled(tunnel())) == true { return }
            guard wasCached else { throw error }
            try download()
            try install(tunnel())
        }
        guard try isInstalled(tunnel()) else { throw DeviceError(message: "iOS didn't keep the Developer Disk Image.") }
    }

    private static func install(_ tunnel: DeviceTunnel) throws {
        var assets: OpaquePointer?
        try DeviceError.check("The Developer Disk Image's files can't be read") { cryptex1_assets_load(folder.path, &assets) }
        defer { if let assets { cryptex1_assets_free(assets) } }
        try DeviceError.check("iOS didn't take the Developer Disk Image") {
            cryptexd_install_ddi(tunnel.adapter, tunnel.handshake, assets, nil)
        }
    }

    private static var isCached: Bool {
        files.allSatisfy { isGenuine(folder.appendingPathComponent($0), $0) }
    }

    private static func isGenuine(_ url: URL, _ file: String) -> Bool {
        guard let data = try? Data(contentsOf: url, options: .alwaysMapped) else { return false }
        return SHA256.hash(data: data).map { String(format: "%02x", $0) }.joined() == checksums[file]
    }

    private static func download() throws {
        let manager = FileManager.default
        try? manager.removeItem(at: folder)
        try manager.createDirectory(at: folder, withIntermediateDirectories: true)
        let configuration = URLSessionConfiguration.ephemeral
        configuration.timeoutIntervalForRequest = 60
        configuration.timeoutIntervalForResource = 600
        let session = URLSession(configuration: configuration)
        defer { session.finishTasksAndInvalidate() }
        for file in files {
            let done = DispatchSemaphore(value: 0)
            nonisolated(unsafe) var failure: String?
            session.downloadTask(with: source.appendingPathComponent(file)) { temporary, response, error in
                defer { done.signal() }
                let status = (response as? HTTPURLResponse)?.statusCode ?? 0
                guard let temporary, error == nil, status == 200 else {
                    failure = error?.localizedDescription ?? "HTTP status \(status)"
                    return
                }
                guard isGenuine(temporary, file) else {
                    failure = "\(file) isn't the expected version"
                    return
                }
                do { try manager.moveItem(at: temporary, to: folder.appendingPathComponent(file)) } catch { failure = error.localizedDescription }
            }.resume()
            done.wait()
            if let failure { throw DeviceError(message: "The Developer Disk Image couldn't be downloaded: \(failure)") }
        }
    }
}

/// Where the debug service listens.
enum DebugServicePort {
    /// Bonjour knows the port; iOS has used 49152 so far. Throws if nothing answers there.
    static func find() throws -> UInt16 {
        let port = PortBrowser.port(timeout: 5) ?? DebugService.defaultPort
        if answers(port) { return port }
        if port != DebugService.defaultPort, answers(DebugService.defaultPort) { return DebugService.defaultPort }
        throw DeviceError(message: "The device's debug service can't be reached. Connect LocalDevVPN, and turn cellular data off or use Wi-Fi.")
    }

    private static func answers(_ port: UInt16) -> Bool {
        let connection = NWConnection(host: NWEndpoint.Host(DebugService.address), port: NWEndpoint.Port(rawValue: port)!, using: .tcp)
        let done = DispatchSemaphore(value: 0)
        nonisolated(unsafe) var ready = false
        connection.stateUpdateHandler = { state in
            switch state {
            case .ready: ready = true; done.signal()
            case .failed: done.signal()
            default: break
            }
        }
        connection.start(queue: DispatchQueue(label: "dev.winios.jit.probe"))
        _ = done.wait(timeout: .now() + 5)
        connection.cancel()
        return ready
    }
}

private final class PortBrowser: @unchecked Sendable {
    private let queue = DispatchQueue(label: "dev.winios.jit.browse")
    private let done = DispatchSemaphore(value: 0)
    private var browser: NWBrowser?
    private var connection: NWConnection?
    private var found: UInt16?

    static func port(timeout: TimeInterval) -> UInt16? {
        let worker = PortBrowser()
        worker.queue.async { worker.start() }
        _ = worker.done.wait(timeout: .now() + timeout)
        return worker.queue.sync {
            worker.browser?.cancel()
            worker.connection?.cancel()
            return worker.found
        }
    }

    private func start() {
        let browser = NWBrowser(for: .bonjour(type: "_remotepairing._tcp", domain: "local."), using: .tcp)
        self.browser = browser
        browser.browseResultsChangedHandler = { [weak self] results, _ in
            guard let self, self.connection == nil else { return }
            // Other devices on the network advertise this too: only this one's own (loopback).
            guard let own = results.first(where: { $0.interfaces.contains { $0.type == .loopback } }) else { return }
            let connection = NWConnection(to: own.endpoint, using: .tcp)
            self.connection = connection
            connection.stateUpdateHandler = { [weak self, weak connection] state in
                guard let self, self.found == nil else { return }
                switch state {
                case .ready, .waiting:
                    if case .hostPort(_, let port)? = connection?.currentPath?.remoteEndpoint, port.rawValue != 0 {
                        self.found = port.rawValue
                        self.done.signal()
                    }
                case .failed: self.done.signal()
                default: break
                }
            }
            connection.start(queue: self.queue)
        }
        browser.stateUpdateHandler = { [weak self] state in if case .failed = state { self?.done.signal() } }
        browser.start(queue: queue)
    }
}
#endif
