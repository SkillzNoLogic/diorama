// SPDX-License-Identifier: GPL-3.0-or-later
// The link, the way back and the route test are from Playport's LocalDevVPN.swift
// (https://github.com/playportdev/playport, commit 06e83ca, GPL-3.0-or-later). Changed for
// Diorama: async, no logging, the callback scheme is read from Info.plist.
import Darwin
import UIKit

/// LocalDevVPN (App Store) carries the loopback tunnel through which the device's debug service
/// is reached. An app signed with a free Apple ID can't have a tunnel of its own (Network
/// Extension entitlement), so Diorama asks LocalDevVPN to connect and waits to be opened again.
@MainActor
enum LocalDevVPN {
    enum Outcome { case connected, notConnected, notInstalled }

    static let appStore = URL(string: "https://apps.apple.com/app/id6755608044")!

    /// Opens LocalDevVPN, which connects and opens our URL scheme to come back. Returns once
    /// this app is in front again.
    static func connect() async -> Outcome {
        if tunnelUp { return .connected }
        let types = Bundle.main.object(forInfoDictionaryKey: "CFBundleURLTypes") as? [[String: Any]]
        let scheme = (types?.first?["CFBundleURLSchemes"] as? [String])?.first ?? "diorama"
        guard let link = URL(string: "localdevvpn://enable?scheme=\(scheme)") else { return .notInstalled }
        // Listen before leaving: coming back can be quick.
        let left = Flag()
        let observer = NotificationCenter.default.addObserver(forName: UIApplication.didEnterBackgroundNotification, object: nil, queue: .main) { _ in
            MainActor.assumeIsolated { left.value = true }
        }
        defer { NotificationCenter.default.removeObserver(observer) }
        guard await UIApplication.shared.open(link) else { return .notInstalled }
        // Until it has left and come back; or the tunnel came up without leaving the screen.
        var waited = 0.0
        while !(left.value && UIApplication.shared.applicationState == .active) {
            if tunnelUp && UIApplication.shared.applicationState == .active { return .connected }
            try? await Task.sleep(for: .milliseconds(250))
            waited += 0.25
            if waited > 120 { return .notConnected }
        }
        for _ in 0..<16 {
            if tunnelUp { return .connected }
            try? await Task.sleep(for: .milliseconds(250))
        }
        return .notConnected
    }

    @MainActor private final class Flag { var value = false }

    /// Whether the device routes the debug service's address through a tunnel interface now. A
    /// connected UDP socket sends nothing; its local address is the route's. Another VPN that
    /// takes all traffic reads as up too; the helper then says that nothing answers.
    nonisolated static var tunnelUp: Bool {
        let fd = socket(AF_INET, SOCK_DGRAM, 0)
        guard fd >= 0 else { return false }
        defer { close(fd) }
        var peer = sockaddr_in()
        peer.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
        peer.sin_family = sa_family_t(AF_INET)
        peer.sin_port = DebugService.defaultPort.bigEndian
        guard inet_pton(AF_INET, DebugService.address, &peer.sin_addr) == 1 else { return false }
        var length = socklen_t(MemoryLayout<sockaddr_in>.size)
        let connected = withUnsafePointer(to: &peer) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) { Darwin.connect(fd, $0, length) }
        }
        var local = sockaddr_in()
        let named = withUnsafeMutablePointer(to: &local) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) { getsockname(fd, $0, &length) }
        }
        guard connected == 0, named == 0 else { return false }

        var list: UnsafeMutablePointer<ifaddrs>?
        guard getifaddrs(&list) == 0, let first = list else { return false }
        defer { freeifaddrs(list) }
        for interface in sequence(first: first, next: { $0.pointee.ifa_next }) {
            guard let address = interface.pointee.ifa_addr, address.pointee.sa_family == sa_family_t(AF_INET) else { continue }
            let value = address.withMemoryRebound(to: sockaddr_in.self, capacity: 1) { $0.pointee.sin_addr.s_addr }
            if value == local.sin_addr.s_addr { return String(cString: interface.pointee.ifa_name).hasPrefix("utun") }
        }
        return false
    }
}
