// SPDX-License-Identifier: GPL-3.0-or-later
// The idea and shape (an app extension that iOS never offers, started by its bundle ID, one JSON
// request per extension request) are from Madeira's MadeiraJITHelper
// (https://github.com/willfaust/madeira, commit fbad430, GPL-3.0-or-later). Written for Diorama.
import Foundation

/// The JIT helper: a process of its own, because a process can't debug itself. Started by the
/// app (App/JIT/BuiltInJIT.swift); lives as long as its request, so while it is attached.
@objc(JITHelper)
final class JITHelper: NSObject, NSExtensionRequestHandling {
    func beginRequest(with context: NSExtensionContext) {
        let data = (context.inputItems.first as? NSExtensionItem)?.userInfo?[JITHelperRequest.itemKey] as? Data
        let request = data.flatMap { try? JSONDecoder().decode(JITHelperRequest.self, from: $0) }
        DispatchQueue.global(qos: .userInitiated).async {
            let response = request.map(Self.run) ?? JITHelperResponse(ok: false, message: "The JIT helper got no request.")
            NSLog("JITHelper: %@", response.message)
            let item = NSExtensionItem()
            item.userInfo = [JITHelperResponse.itemKey: (try? JSONEncoder().encode(response)) ?? Data()]
            context.completeRequest(returningItems: [item])
        }
    }

    private static func run(_ request: JITHelperRequest) -> JITHelperResponse {
        #if canImport(idevice)
        do {
            let port = try DebugServicePort.find()
            switch request.operation {
            case .prepare:
                try DeveloperDiskImage.installIfNeeded { try DeviceTunnel(pairing: request.pairing, port: port) }
                return JITHelperResponse(ok: true, message: "The device's debugger is ready.")
            case .enable:
                let server = try DebugServer(tunnel: DeviceTunnel(pairing: request.pairing, port: port))
                let loop = DebugLoop(link: server) { NSLog("JITHelper: %@", $0) }
                let start = Date()
                try loop.attach(pid: request.pid)
                let end = try loop.serve()
                let c = loop.counts
                let numbers = String(format: "after %.0f s: %d pages in %d requests, %d signals, %d faults",
                                     Date().timeIntervalSince(start), c.pages, c.prepares, c.signals, c.faults)
                switch end {
                case .detached: return JITHelperResponse(ok: true, message: "The debugger left as asked, \(numbers).")
                case .letGo(let why): return JITHelperResponse(ok: true, message: "The debugger left because of \(why), \(numbers).")
                case .exited(let how): return JITHelperResponse(ok: true, message: "Diorama ended (\(how)), \(numbers).")
                }
            }
        } catch {
            return JITHelperResponse(ok: false, message: error.localizedDescription)
        }
        #else
        return JITHelperResponse(ok: false, message: "This build has no debugger library (scripts/bootstrap-idevice.sh).")
        #endif
    }
}
