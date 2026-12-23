import Foundation

// The debugger's side of App/Runtime/wi_jit.h, for the JIT helper extension: attaches
// debugserver to the app and answers its `brk #0xf00d` requests.
//
// The protocol (x16 = command) is that of StikDebug's universal.js, so the app doesn't care
// which of the two is attached:
//   0  detach                         the debugger leaves; prepared pages stay executable
//   1  prepare x0 = address, x1 = length  every 16 KB page gets one byte written by the
//                                     debugger, which is what makes it executable; x0 is
//                                     returned, or 0 if a page was refused
//   anything else                     skipped, registers unchanged
// The app decides whether to stay attached: this loop serves until it asks to detach, or ends.
//
// Differences from universal.js, all about staying attached for a whole session:
//   - bad access, bad instruction and arithmetic exceptions are left to the app (asked for
//     before the attach; debugserver refuses it later), so Wine's faults don't stop here;
//   - a signal is handed on with "continue", and for every thread that has one, not only
//     for the thread the stop names;
//   - a brk that isn't ours (an assertion, a Windows breakpoint) ends the debugging: debugserver
//     can't hand a breakpoint to the app, it only runs it again, forever. Once it has left,
//     the app gets the SIGTRAP it would get without a debugger;
//   - if this process or its connection dies, debugserver detaches (QSetDetachOnError).

/// A gdb-remote connection to debugserver, past the acknowledgement mode.
protocol DebugLink: AnyObject {
    /// Sends one packet's payload and waits for the reply's payload, however long it takes.
    func command(_ payload: String) throws -> String
    /// Sends ready-made packets without waiting; `reply()` is then called once per packet.
    func send(packets: [UInt8]) throws
    func reply() throws -> String
}

struct DebugLoopError: LocalizedError {
    var message: String
    var errorDescription: String? { message }
}

final class DebugLoop {
    enum End: Equatable {
        /// The app asked for it (command 0).
        case detached
        /// The debugger left so that the app can handle something it can't pass on.
        case letGo(String)
        /// The app ended while attached; debugserver's reply, e.g. "W00" or "X09".
        case exited(String)
    }

    struct Counts: Equatable {
        var prepares = 0, pages = 0, signals = 0, faults = 0
    }

    static let page: UInt64 = 16384
    private static let batch = 128
    /// More than any pool the app asks for; a wild length must not keep the app stopped for minutes.
    private static let maxLength: UInt64 = 4 << 30
    private static let brk: UInt32 = 0xD420_0000
    /// The same fault this often in a row is going nowhere (see `serve`).
    private static let maxRepeats = 200

    private let link: DebugLink
    private let log: (String) -> Void
    private(set) var counts = Counts()

    init(link: DebugLink, log: @escaping (String) -> Void) {
        self.link = link
        self.log = log
    }

    // MARK: Attach

    /// Attaches to `pid` and leaves it stopped. Throws if debugserver refuses.
    func attach(pid: Int32) throws {
        // The per-thread register packets below need this one.
        guard try link.command("QThreadSuffixSupported") == "OK" else {
            throw DebugLoopError(message: "The debugger doesn't support registers per thread.")
        }
        if try link.command("QListThreadsInStopReply") != "OK" { log("no thread list in stop replies") }
        if try link.command("QSetDetachOnError:1") != "OK" { log("detach on error not supported") }
        if try link.command("QSetIgnoredExceptions:EXC_BAD_ACCESS|EXC_BAD_INSTRUCTION|EXC_ARITHMETIC") != "OK" {
            log("ignored exceptions not supported: faults stop at the debugger first")
        }
        let reply = try link.command("vAttach;" + String(pid, radix: 16))
        guard reply.hasPrefix("T") || reply.hasPrefix("S") else {
            throw DebugLoopError(message: "The debugger couldn't attach to Diorama (\(Self.explain(reply))).")
        }
    }

    /// debugserver's errors are "Exx" with an optional hex text after ';'.
    private static func explain(_ reply: String) -> String {
        guard !reply.isEmpty else { return "not supported" }
        let parts = reply.split(separator: ";", maxSplits: 1)
        if parts.count == 2, let text = StopReply.text(hex: parts[1]) { return text }
        return reply
    }

    // MARK: Serve

    /// Continues the app and answers it until it detaches or ends.
    func serve() throws -> End {
        var next = "c"
        var lastFault: (UInt64, UInt64) = (0, 0), repeats = 0
        while true {
            let raw = try link.command(next)
            if raw.hasPrefix("W") || raw.hasPrefix("X") { return .exited(String(raw.prefix(3))) }
            if raw.hasPrefix("O") { next = "c"; continue }      // output of the app; not a stop
            guard let stop = StopReply(raw) else {
                throw DebugLoopError(message: "The debugger sent an unexpected reply (\(raw.prefix(40))).")
            }
            switch stop.reason {
            case .breakpoint:
                guard let pc = stop.register(StopReply.pc) else { throw DebugLoopError(message: "The debugger's reply has no registers.") }
                let word = try instruction(at: pc)
                guard word == Self.brk | (0xF00D << 5) else {
                    return try letGo(String(format: "breakpoint instruction 0x%08x at 0x%llx", word, pc))
                }
                if try request(stop, pc: pc) { return .detached }
            case .fault(let signal):
                // Only when debugserver didn't take QSetIgnoredExceptions. Its reply to the
                // kernel then says "handled", so the instruction may simply run again.
                counts.faults += 1
                let place = (stop.thread, stop.register(StopReply.pc) ?? 0)
                repeats = place == lastFault ? repeats + 1 : 0
                lastFault = place
                if repeats >= Self.maxRepeats { return try letGo("a fault the debugger can't pass on") }
                next = Self.resume(stop.signals.merging([stop.thread: signal]) { a, _ in a })
                continue
            case .signal, .other:
                break
            }
            counts.signals += stop.signals.count
            next = Self.resume(stop.signals)
        }
    }

    private func letGo(_ why: String) throws -> End {
        try detach()
        return .letGo(why)
    }

    private func detach() throws {
        let reply = try link.command("D")
        guard reply == "OK" else { throw DebugLoopError(message: "The debugger couldn't detach (\(reply)).") }
    }

    static func resume(_ signals: [UInt64: Int]) -> String {
        guard !signals.isEmpty else { return "c" }
        return "vCont" + signals.sorted { $0.key < $1.key }
            .map { String(format: ";C%02x:%llx", $0.value, $0.key) }.joined() + ";c"
    }

    /// One `brk #0xf00d`. Returns true once detached.
    private func request(_ stop: StopReply, pc: UInt64) throws -> Bool {
        guard let x0 = stop.register(0), let x1 = stop.register(1), let x16 = stop.register(16) else {
            throw DebugLoopError(message: "The debugger's reply has no registers.")
        }
        try write(register: StopReply.pc, value: pc + 4, thread: stop.thread)
        switch x16 {
        case 0:
            // A signal another thread got in the same instant is lost; the app detaches
            // before it starts Wine, or when nothing depends on it.
            if !stop.signals.isEmpty { log("detached with \(stop.signals.count) signal(s) pending") }
            try detach()
            return true
        case 1:
            let result = try prepare(address: x0, length: x1)
            try write(register: 0, value: result, thread: stop.thread)
        default:
            break
        }
        return false
    }

    private func prepare(address: UInt64, length: UInt64) throws -> UInt64 {
        guard length > 0, length <= Self.maxLength else { return 0 }
        var start = address
        if start == 0 {
            guard let allocated = UInt64(try link.command("_M" + String(length, radix: 16) + ",rx"), radix: 16) else { return 0 }
            start = allocated
        }
        guard start % Self.page == 0, start <= UInt64.max - length else { return 0 }
        let pages = Int((length + Self.page - 1) / Self.page)
        var refused = 0
        for first in stride(from: 0, to: pages, by: Self.batch) {
            let count = min(Self.batch, pages - first)
            var packets: [UInt8] = []
            for i in first..<(first + count) {
                packets += Self.packet("M" + String(start + UInt64(i) * Self.page, radix: 16) + ",1:69")
            }
            try link.send(packets: packets)
            for _ in 0..<count where try link.reply() != "OK" { refused += 1 }
        }
        counts.prepares += 1
        counts.pages += pages - refused
        if refused > 0 { log("\(refused) of \(pages) pages refused"); return 0 }
        return start
    }

    static func packet(_ payload: String) -> [UInt8] {
        let bytes = Array(payload.utf8)
        let sum = bytes.reduce(UInt8(0)) { $0 &+ $1 }
        return [UInt8(ascii: "$")] + bytes + [UInt8(ascii: "#")] + Array(String(format: "%02x", sum).utf8)
    }

    private func instruction(at pc: UInt64) throws -> UInt32 {
        let reply = try link.command("m" + String(pc, radix: 16) + ",4")
        guard reply.count == 8, let value = StopReply.littleEndian(reply) else { return 0 }
        return UInt32(truncatingIfNeeded: value)
    }

    private func write(register: Int, value: UInt64, thread: UInt64) throws {
        let hex = withUnsafeBytes(of: value.littleEndian) { $0.map { String(format: "%02x", $0) }.joined() }
        let reply = try link.command("P" + String(register, radix: 16) + "=" + hex + ";thread:" + String(thread, radix: 16) + ";")
        guard reply == "OK" else { throw DebugLoopError(message: "The debugger couldn't write a register (\(reply)).") }
    }
}

/// debugserver's "T" packet: why the app stopped, and the reporting thread's registers.
/// Every stop is a Mach exception (metype); a UNIX signal is EXC_SOFTWARE with the code
/// EXC_SOFT_SIGNAL and the signal's number as data.
struct StopReply {
    enum Reason: Equatable {
        case breakpoint
        /// Bad access, bad instruction, arithmetic; with the signal it stands for.
        case fault(Int)
        case signal
        case other
    }

    static let pc = 0x20
    private static let excSoftware = 5, excBreakpoint = 6, softSignal: Int = 0x10003

    let thread: UInt64
    let reason: Reason
    /// UNIX signals waiting for the app to continue, per thread: every thread's, not only
    /// that of the thread which reports.
    let signals: [UInt64: Int]
    private let registers: [Int: UInt64]

    func register(_ number: Int) -> UInt64? { registers[number] }

    init?(_ raw: String) {
        guard raw.hasPrefix("T"), raw.count >= 3, let number = Int(raw.dropFirst().prefix(2), radix: 16) else { return nil }
        var thread: UInt64?, type: Int?, data: [Int] = [], signals: [UInt64: Int] = [:]
        var registers: [Int: UInt64] = [:]
        for field in raw.dropFirst(3).split(separator: ";") {
            guard let colon = field.firstIndex(of: ":") else { continue }
            let key = field[..<colon], value = field[field.index(after: colon)...]
            switch key {
            case "thread": thread = UInt64(value, radix: 16)
            case "metype": type = Int(value, radix: 16)
            case "medata": data.append(Int(truncatingIfNeeded: UInt64(value, radix: 16) ?? 0))
            case "jstopinfo": signals = Self.signals(json: value)
            default:
                if key.count == 2, let index = Int(key, radix: 16), value.count == 16 {
                    registers[index] = Self.littleEndian(value)
                }
            }
        }
        guard let thread else { return nil }
        self.thread = thread
        self.registers = registers
        if let signal = Self.signal(type: type, data: data) { signals[thread] = signal }
        self.signals = signals
        switch type {
        case Self.excBreakpoint: reason = .breakpoint
        case 1, 2, 3: reason = .fault(number)
        case Self.excSoftware where signals[thread] != nil: reason = .signal
        default: reason = .other
        }
    }

    /// The signal to hand on, if this exception is one. Not SIGSTOP: debugserver uses it to
    /// stop the app itself, and the app would stay stopped.
    private static func signal(type: Int?, data: [Int]) -> Int? {
        guard type == excSoftware, data.count >= 2, data[0] == softSignal, data[1] != 0, data[1] != Int(SIGSTOP) else { return nil }
        return data[1]
    }

    /// `jstopinfo`: hex of a JSON list with every thread that has a stop reason. A thread
    /// that is on a brk needs nothing: it hits it again when it continues.
    private static func signals(json hex: Substring) -> [UInt64: Int] {
        guard let text = text(hex: hex), let list = try? JSONSerialization.jsonObject(with: Data(text.utf8)) as? [[String: Any]] else { return [:] }
        var result: [UInt64: Int] = [:]
        for entry in list {
            guard let tid = (entry["tid"] as? NSNumber)?.uint64Value else { continue }
            let data = (entry["medata"] as? [NSNumber])?.map(\.intValue) ?? []
            if let signal = signal(type: (entry["metype"] as? NSNumber)?.intValue, data: data) { result[tid] = signal }
        }
        return result
    }

    static func littleEndian(_ hex: some StringProtocol) -> UInt64? {
        guard let value = UInt64(hex, radix: 16) else { return nil }
        return value.byteSwapped >> UInt64(64 - hex.count * 4)
    }

    static func text(hex: some StringProtocol) -> String? {
        var bytes: [UInt8] = []
        var i = hex.startIndex
        while i < hex.endIndex {
            guard let j = hex.index(i, offsetBy: 2, limitedBy: hex.endIndex), let b = UInt8(hex[i..<j], radix: 16) else { return nil }
            bytes.append(b); i = j
        }
        return String(decoding: bytes, as: UTF8.self)
    }
}
