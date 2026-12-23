import Foundation

// A fake debugserver behind DebugLink. It follows the packets LLVM's debugserver documents
// and sends (stop replies with metype/medata/jstopinfo, registers as little-endian hex), and
// checks what the loop asks of it. It is not the phone's debugserver.

var failures = 0
func check(_ ok: Bool, _ what: String) { print(ok ? "PASS" : "FAIL", what); if !ok { failures += 1 } }

func le(_ v: UInt64) -> String { withUnsafeBytes(of: v.littleEndian) { $0.map { String(format: "%02x", $0) }.joined() } }
func hex(_ s: String) -> String { s.utf8.map { String(format: "%02x", $0) }.joined() }

final class FakeServer: DebugLink {
    enum Event {
        case brk(imm: UInt32, x16: UInt64, x0: UInt64, x1: UInt64, others: [[String: Any]])
        case soft(signal: Int, thread: UInt64, others: [[String: Any]])
        case fault
        case raw(String)
    }
    var events: [Event]
    var sent: [String] = []
    var resumes: [String] = []
    var written: [UInt64] = []
    var registers: [Int: UInt64] = [:]
    var refusePages: Set<UInt64> = []
    var ignoresExceptions = true
    var repeatLast = false
    private var word: UInt32 = 0
    private var replies: [String] = []
    static let thread: UInt64 = 0x1a2b, pc: UInt64 = 0x1_0000_4000

    init(_ events: [Event]) { self.events = events }

    func command(_ p: String) throws -> String {
        sent.append(p)
        if p == "c" || p.hasPrefix("vCont") { resumes.append(p); return next() }
        if p.hasPrefix("vAttach;") { return "T11thread:1;metype:5;mecount:2;medata:10003;medata:11;" }
        if p.hasPrefix("QSetIgnored") { return ignoresExceptions ? "OK" : "" }
        if p.hasPrefix("Q") || p == "D" { return "OK" }
        if p.hasPrefix("m") { return String(le(UInt64(word)).prefix(8)) }
        if p.hasPrefix("_M") { return "200000000" }
        if p.hasPrefix("P") {
            let parts = p.dropFirst().split(whereSeparator: { "=;".contains($0) })
            guard parts[2] == "thread:1a2b" else { return "E01" }
            registers[Int(parts[0], radix: 16)!] = StopReply.littleEndian(parts[1])
            return "OK"
        }
        return ""
    }
    func send(packets: [UInt8]) throws {
        // $M<addr>,1:69#<sum>, checked like the real one checks them
        for part in String(decoding: packets, as: UTF8.self).split(separator: "$") {
            let halves = part.split(separator: "#"), body = halves[0]
            let sum = body.utf8.reduce(UInt8(0)) { $0 &+ $1 }
            guard halves[1] == String(format: "%02x", sum), body.hasPrefix("M"), body.hasSuffix(",1:69"),
                  let address = UInt64(body.dropFirst().dropLast(5), radix: 16) else { replies.append("E99"); continue }
            if refusePages.contains(address) { replies.append("E09") } else { written.append(address); replies.append("OK") }
        }
    }
    func reply() throws -> String { replies.removeFirst() }

    private func next() -> String {
        guard !events.isEmpty else { return "W00" }
        let event = repeatLast && events.count == 1 ? events[0] : events.removeFirst()
        func info(_ o: [[String: Any]]) -> String {
            o.isEmpty ? "" : "jstopinfo:" + hex(String(decoding: try! JSONSerialization.data(withJSONObject: o), as: UTF8.self)) + ";"
        }
        switch event {
        case .raw(let s): return s
        case .fault: return "T0bthread:1a2b;20:\(le(Self.pc));metype:1;mecount:2;medata:1;medata:0;"
        case .soft(let s, let t, let o):
            return "T\(String(format: "%02x", s))thread:\(String(t, radix: 16));" + info(o) + "20:\(le(Self.pc));metype:5;mecount:2;medata:10003;medata:\(String(s, radix: 16));"
        case .brk(let imm, let x16, let x0, let x1, let o):
            word = 0xD4200000 | (imm << 5)
            return "T05thread:1a2b;threads:1,1a2b;" + info(o) + "00:\(le(x0));01:\(le(x1));10:\(le(x16));20:\(le(Self.pc));metype:6;mecount:2;medata:1;medata:0;"
        }
    }
}

func run(_ server: FakeServer) throws -> (DebugLoop.End, DebugLoop) {
    let loop = DebugLoop(link: server, log: { _ in })
    try loop.attach(pid: 0x4d2)
    return (try loop.serve(), loop)
}
let ours: UInt32 = 0xF00D
let page = DebugLoop.page

do {    // order of the attach
    let s = FakeServer([]); _ = try run(s)
    let ignore = s.sent.firstIndex { $0 == "QSetIgnoredExceptions:EXC_BAD_ACCESS|EXC_BAD_INSTRUCTION|EXC_ARITHMETIC" }
    let attach = s.sent.firstIndex(of: "vAttach;4d2")
    check(ignore != nil && attach != nil && ignore! < attach!, "exceptions are ignored before the attach")
    check(s.sent.contains("QSetDetachOnError:1"), "detach on error")
}
do {    // prepare, unknown command, prepare again: stays attached; then the app exits
    let base: UInt64 = 0x1_2000_0000
    let s = FakeServer([.brk(imm: ours, x16: 0x57490000, x0: 7, x1: 0, others: []),
                        .brk(imm: ours, x16: 1, x0: base, x1: 300 * page, others: []),
                        .brk(imm: ours, x16: 1, x0: base + 300 * page, x1: page, others: []), .raw("X09")])
    let loop = DebugLoop(link: s, log: { _ in }); try loop.attach(pid: 1)
    // after the ping only pc may have changed
    let end = try loop.serve()
    check(end == .exited("X09"), "app's end")
    check(s.written == (0..<301).map { base + $0 * page }, "every page once, across batches")
    check(s.registers[0] == base + 300 * page && s.registers[0x20] == FakeServer.pc + 4, "x0 and pc")
    check(loop.counts.pages == 301 && loop.counts.prepares == 2, "counts")
}
do {
    let s = FakeServer([.brk(imm: ours, x16: 0x57490000, x0: 7, x1: 0, others: [])]); _ = try run(s)
    check(s.registers[0] == nil && s.registers[0x20] == FakeServer.pc + 4, "unknown command: x0 untouched, stepped over")
}
do {
    let s = FakeServer([.brk(imm: ours, x16: 1, x0: 0x4000, x1: 3 * page, others: [])]); s.refusePages = [0x8000]; _ = try run(s)
    check(s.registers[0] == 0, "a refused page fails the request")
    let big = FakeServer([.brk(imm: ours, x16: 1, x0: 0x20_0000_0000, x1: page, others: [])]); _ = try run(big)
    check(big.written == [0x20_0000_0000], "addresses above 64 GB")
    let alloc = FakeServer([.brk(imm: ours, x16: 1, x0: 0, x1: page, others: [])]); _ = try run(alloc)
    check(alloc.registers[0] == 0x2_0000_0000, "debugger allocates for address 0")
    let odd = FakeServer([.brk(imm: ours, x16: 1, x0: 0x4001, x1: page, others: []), .brk(imm: ours, x16: 1, x0: 0x4000, x1: 1 << 60, others: [])]); _ = try run(odd)
    check(odd.written.isEmpty && odd.registers[0] == 0, "unaligned address and wild length refused")
}
do {    // prepare, then detach: the fixed-pool way
    let s = FakeServer([.brk(imm: ours, x16: 1, x0: 0x4000, x1: page, others: []), .brk(imm: ours, x16: 0, x0: 0, x1: 0, others: []), .raw("never")])
    let (end, _) = try run(s)
    check(end == .detached && s.sent.last == "D" && s.registers[0x20] == FakeServer.pc + 4, "detach on request, past the brk")
}
do {    // signals
    let s = FakeServer([.soft(signal: 30, thread: 0x1a2b, others: [])]); _ = try run(s)
    check(s.resumes == ["c", "vCont;C1e:1a2b;c"], "a signal is handed on, others continue")
    // one thread asks for a page while another got SIGUSR1 and a third stands on a brk
    let others: [[String: Any]] = [["tid": 0x1a2b, "metype": 6, "medata": [1, 0], "reason": "exception"],
                                   ["tid": 0x99, "metype": 5, "medata": [0x10003, 30], "reason": "exception"],
                                   ["tid": 0x98, "metype": 6, "medata": [1, 0], "reason": "exception"]]
    let t = FakeServer([.brk(imm: ours, x16: 1, x0: 0x4000, x1: page, others: others)]); _ = try run(t)
    check(t.resumes == ["c", "vCont;C1e:99;c"], "another thread's signal isn't lost")
    let stop = FakeServer([.soft(signal: 17, thread: 0x1a2b, others: [])]); _ = try run(stop)
    check(stop.resumes == ["c", "c"], "SIGSTOP isn't handed on")
}
do {    // what the debugger can't pass on
    let s = FakeServer([.brk(imm: 0xF000, x16: 1, x0: 0x4000, x1: page, others: [])])
    let (end, _) = try run(s)
    if case .letGo = end { check(s.sent.last == "D" && s.registers.isEmpty && s.written.isEmpty, "foreign brk: detach, pc unchanged") } else { check(false, "foreign brk") }
    let f = FakeServer([.fault]); f.ignoresExceptions = false; f.repeatLast = true
    let (fend, floop) = try run(f)
    if case .letGo = fend { check(floop.counts.faults > 100 && f.resumes[1] == "vCont;C0b:1a2b;c", "endless fault ends in a detach") } else { check(false, "endless fault") }
}
do {
    let s = FakeServer([.raw("E45")])
    do { _ = try run(s); check(false, "bad reply throws") } catch { check(true, "bad reply throws") }
}
print(failures == 0 ? "ok" : "\(failures) failed")
exit(failures == 0 ? 0 : 1)
