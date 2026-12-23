#!/usr/bin/env python3
"""A tiny gdb-remote stub that plays a stopped iOS app to the real lldb, so that
scripts/lldb_wait_attach.py (jit_serve) can be tested on the Mac without a phone and
without debugging a local process:

    lldb --batch -o "command script import scripts/lldb_wait_attach.py" \
         -o "gdb-remote 127.0.0.1:<port>" -o "jit_serve --pass-signals" -o "process kill"

The "app" is a script of stops (EVENTS below): a thread sits on `brk #0xf00d` with a
JIT request in x16/x0/x1, lldb serves it and continues, and the stub checks what lldb
did (register writes, pc, every memory write packet) before it reports the next stop.
It also counts the packets each prepare costs, which is what the per-page time over USB
is made of.

Usage: fake_debugserver.py <port-file> [report.json] [detach]
(writes the port it listens on). With "detach" the app ends by asking lldb to leave (x16 = 0)
instead of stopping.
Exit status 0 if lldb did everything as expected.
"""
import json
import socket
import sys

PAGE = 16384
BRK_F00D = 0xD4200000 | (0xF00D << 5)
NOP = 0xD503201F
CODE = 0x100004000          # brk #0xf00d everywhere in this page
IDLE = 0x100008000          # nops
ALLOC = 0x200000000         # what _M returns
PING, PREPARE, MODE = 0x57490000, 1, 0x57490003
PING_REPLY, MODE_REPLY = 0x57494E494F53, 0x57490100
SIGSTOP, SIGUSR1 = 17, 30
NREGS = 34                  # x0..x28, fp, lr, sp, pc, cpsr


def brk(x16, x0=0, x1=0, thread=1, **kw):
    return dict(kind="brk", thread=thread, x16=x16, x0=x0, x1=x1, **kw)


# What the app does, and what the stub expects lldb to have done when it continues.
EVENTS = [
    brk(PING, expect_x0=PING_REPLY, name="ping"),
    brk(PREPARE, 0x110000000, 5 * PAGE, expect_x0=0x110000000, pages=(0x110000000, 5), name="prepare byte"),
    brk(MODE, 2, expect_x0=MODE_REPLY + 2, name="mode pair"),
    brk(PREPARE, 0x120000000, 5 * PAGE, expect_x0=0x120000000, pages=(0x120000000, 5), name="prepare pair"),
    brk(PREPARE, 0x124000000, 1 * PAGE, expect_x0=0x124000000, pages=(0x124000000, 1), name="prepare pair 1 page"),
    brk(MODE, 4, expect_x0=MODE_REPLY + 4, name="mode pair-raw"),
    brk(PREPARE, 0x130000000, 6 * PAGE, expect_x0=0x130000000, pages=(0x130000000, 6), name="prepare pair-raw"),
    brk(MODE, 3, expect_x0=MODE_REPLY + 3, name="mode byte-raw"),
    brk(PREPARE, 0x140000000, 4 * PAGE, expect_x0=0x140000000, pages=(0x140000000, 4), name="prepare byte-raw"),
    brk(MODE, 1, expect_x0=MODE_REPLY + 1, name="mode zero"),
    brk(PREPARE, 0x150000000, 2 * PAGE, expect_x0=0x150000000, pages=(0x150000000, 2), all_bytes=True, name="prepare zero"),
    brk(MODE, 9, expect_x0=9, name="mode unknown (left alone)"),
    brk(MODE, 0, expect_x0=MODE_REPLY, name="mode byte"),
    # A Wine thread takes a passed signal in the same stop as the primer thread's request.
    brk(PREPARE, 0x160000000, 2 * PAGE, thread=2, signal_thread=1, expect_x0=0x160000000,
        pages=(0x160000000, 2), name="prepare while another thread has SIGUSR1"),
    brk(0x99, 0x1234, expect_x0=0x1234, name="unknown command"),
    brk(PREPARE, 0, 3 * PAGE, expect_x0=ALLOC, pages=(ALLOC, 3), name="prepare, debugger allocates"),
    dict(kind="signal", thread=1, signal=SIGSTOP, name="SIGSTOP: the app is done"),
]


DETACH = 0
DETACH_EVENTS = [
    brk(PING, expect_x0=PING_REPLY, name="ping"),
    brk(PREPARE, 0x110000000, 5 * PAGE, expect_x0=0x110000000, pages=(0x110000000, 5), name="prepare byte"),
    brk(DETACH, 0x1234, expect_x0=0x1234, leaves=True, name="detach"),
]


def le(value, size=8):
    return value.to_bytes(size, "little").hex()


class Stub:
    def __init__(self, conn, events=EVENTS):
        self.conn = conn
        self.buf = b""
        self.noack = False
        self.regs = {1: [0] * NREGS, 2: [0] * NREGS}
        for t in self.regs:
            self.regs[t][31] = 0x16F000000 + t * 0x100000   # sp
            self.regs[t][32] = IDLE                          # pc
        self.event = None          # the stop lldb is looking at
        self.todo = list(events)
        self.writes = []           # (addr, len, data) since the last stop
        self.counts = {}           # packet kind -> count since the last stop
        self.last_vcont = ""
        self.report = []
        self.left = False          # detached, as it should
        self.failures = []
        self.packets = 0

    # ---- transport
    def recv_packet(self):
        while True:
            start = self.buf.find(b"$")
            end = self.buf.find(b"#", start + 1) if start >= 0 else -1
            if start >= 0 and end >= 0 and len(self.buf) >= end + 3:
                payload = self.buf[start + 1:end]
                self.buf = self.buf[end + 3:]
                if not self.noack:
                    self.conn.sendall(b"+")
                return payload.decode("latin-1")
            data = self.conn.recv(65536)
            if not data:
                return None
            self.buf += data

    def send(self, payload):
        data = payload.encode("latin-1")
        self.conn.sendall(b"$" + data + b"#" + ("%02x" % (sum(data) & 0xFF)).encode())

    # ---- the fake process
    def read_mem(self, addr, n):
        out = bytearray()
        for a in range(addr, addr + n):
            page, off = a & ~(PAGE - 1), a & 3
            word = BRK_F00D if page == CODE else NOP if page == IDLE else 0
            out.append((word >> (8 * off)) & 0xFF)
        return bytes(out)

    def stop_packet(self, thread):
        ev = self.event
        pcs = ",".join("%x" % self.regs[t][32] for t in sorted(self.regs))
        common = "thread:%x;threads:1,2;thread-pcs:%s;1d:%s;1e:%s;1f:%s;20:%s;" % (
            thread, pcs, le(self.regs[thread][29]), le(self.regs[thread][30]), le(self.regs[thread][31]), le(self.regs[thread][32]))
        if ev is None:
            return "T%02x%s" % (SIGSTOP if thread == 1 else 0, common)       # the attach stop
        if ev["kind"] == "brk" and thread == ev["thread"]:
            return "T05%smetype:6;mecount:2;medata:1;medata:%x;" % (common, self.regs[thread][32])
        if ev["kind"] == "brk" and thread == ev.get("signal_thread"):
            return "T%02x%s" % (SIGUSR1, common)
        if ev["kind"] == "signal" and thread == ev["thread"]:
            return "T%02x%s" % (ev["signal"], common)
        return "T00%s" % common

    def fail(self, text):
        self.failures.append("%s: %s" % (self.event.get("name") if self.event else "start", text))

    def check_event(self):
        """lldb continues: did it serve the stop it was shown?"""
        ev = self.event
        if not ev or ev["kind"] != "brk":
            return
        t = ev["thread"]
        entry = dict(name=ev["name"], writes=len(self.writes), bytes=sum(w[1] for w in self.writes),
                     packets=dict(self.counts), vcont=self.last_vcont)
        if self.regs[t][32] != CODE + 4:
            self.fail("pc is 0x%x, not past the brk" % self.regs[t][32])
        if "expect_x0" in ev and self.regs[t][0] != ev["expect_x0"]:
            self.fail("x0 is 0x%x, expected 0x%x" % (self.regs[t][0], ev["expect_x0"]))
        if "pages" in ev:
            base, n = ev["pages"]
            touched = set()
            covered = 0
            for addr, length, _ in self.writes:
                if addr < base or addr + length > base + n * PAGE:
                    self.fail("write of %d bytes at 0x%x is outside the region" % (length, addr))
                for a in range(addr, addr + length, 1 if length < 4 * PAGE else PAGE):
                    touched.add((a - base) // PAGE)
                touched.add((addr + length - 1 - base) // PAGE)
                covered += length
            missing = [p for p in range(n) if p not in touched]
            if missing:
                self.fail("pages %s got no debugger write" % missing)
            if ev.get("all_bytes") and covered != n * PAGE:
                self.fail("bulk write covered %d of %d bytes" % (covered, n * PAGE))
            entry["pages"] = n
            entry["packets_per_page"] = round(sum(self.counts.values()) / n, 2)
        if ev.get("signal_thread") and ("C%02x" % SIGUSR1) not in self.last_vcont:
            self.fail("the other thread's SIGUSR1 was not passed on (%s)" % self.last_vcont)
        self.report.append(entry)

    def next_stop(self):
        self.check_event()
        self.writes, self.counts = [], {}
        if not self.todo:
            self.event = None
            return "W00"
        ev = self.event = self.todo.pop(0)
        for t in self.regs:
            self.regs[t][32] = IDLE
        t = ev["thread"]
        if ev["kind"] == "brk":
            r = self.regs[t]
            r[32], r[16], r[0], r[1] = CODE, ev["x16"], ev["x0"], ev["x1"]
        return self.stop_packet(t)

    # ---- packets
    def count(self, kind):
        self.counts[kind] = self.counts.get(kind, 0) + 1

    def thread_of(self, p):
        i = p.find("thread:")
        return int(p[i + 7:].rstrip(";"), 16) if i >= 0 else 1

    def handle(self, p):
        self.packets += 1
        if p == "QStartNoAckMode":
            self.send("OK")
            self.noack = True
            return True
        if p.startswith("qSupported"):
            return self.send("PacketSize=20000;QStartNoAckMode+")
        if p in ("QThreadSuffixSupported", "QListThreadsInStopReply", "QEnableErrorStrings") or p.startswith(("QSetDetachOnError", "qSymbol", "Hg", "Hc", "QSetDisableASLR", "Z", "z")):
            return self.send("OK")
        if p == "qHostInfo":
            return self.send("cputype:16777228;cpusubtype:2;ostype:ios;vendor:apple;endian:little;ptrsize:8;")
        if p == "qProcessInfo":
            return self.send("pid:4d2;parent-pid:1;real-uid:1f5;real-gid:14;effective-uid:1f5;effective-gid:14;"
                             "cputype:100000c;cpusubtype:2;ptrsize:8;ostype:ios;vendor:apple;endian:little;")
        if p == "qC":
            return self.send("QC1")
        if p == "?":
            return self.send(self.stop_packet(1))
        if p == "qfThreadInfo":
            return self.send("m1,2")
        if p == "qsThreadInfo":
            return self.send("l")
        if p.startswith("qThreadStopInfo"):
            self.count("qThreadStopInfo")
            return self.send(self.stop_packet(int(p[len("qThreadStopInfo"):], 16)))
        if p.startswith("qRegisterInfo"):
            n = int(p[len("qRegisterInfo"):], 16)
            if n >= NREGS:
                return self.send("E45")
            name = "x%d" % n if n < 29 else ("fp", "lr", "sp", "pc", "cpsr")[n - 29]
            size = 32 if n == 33 else 64
            generic = {0: "arg1", 1: "arg2", 2: "arg3", 29: "fp", 30: "ra", 31: "sp", 32: "pc", 33: "flags"}.get(n)
            info = "name:%s;bitsize:%d;offset:%d;encoding:uint;format:hex;set:General Purpose Registers;gcc:%d;dwarf:%d;" % (name, size, n * 8, n, n)
            return self.send(info + ("generic:%s;" % generic if generic else ""))
        if p.startswith("qMemoryRegionInfo:"):
            self.count("qMemoryRegionInfo")
            addr = int(p.split(":")[1], 16) & ~(PAGE - 1)
            return self.send("start:%x;size:%x;permissions:rx;" % (addr, PAGE))
        if p.startswith("qEcho:"):
            return self.send(p)
        if p == "vCont?":
            return self.send("vCont;c;C;s;S")
        if p.startswith("vCont;") or p[0] in "cC":
            self.last_vcont = p
            return self.send(self.next_stop())
        if p[0] == "p":
            self.count("p")
            n = int(p[1:].split(";")[0], 16)
            return self.send(le(self.regs[self.thread_of(p)][n], 4 if n == 33 else 8))
        if p[0] == "g":
            self.count("g")
            r = self.regs[self.thread_of(p)]
            return self.send("".join(le(r[i], 4 if i == 33 else 8) for i in range(NREGS)))
        if p[0] == "P":
            self.count("P")
            n, rest = p[1:].split("=", 1)
            self.regs[self.thread_of(p)][int(n, 16)] = int.from_bytes(bytes.fromhex(rest.split(";")[0]), "little")
            return self.send("OK")
        if p[0] == "m":
            self.count("m")
            addr, n = (int(v, 16) for v in p[1:].split(","))
            return self.send(self.read_mem(addr, n).hex())
        if p[0] == "M":
            self.count("M")
            head, data = p[1:].split(":", 1)
            addr, n = (int(v, 16) for v in head.split(","))
            raw = bytes.fromhex(data)
            if len(raw) != n:
                self.fail("M packet says %d bytes, carries %d" % (n, len(raw)))
            self.writes.append((addr, n, raw[:4].hex()))
            return self.send("OK")
        if p.startswith("_M"):
            self.count("_M")
            return self.send("%x" % ALLOC)
        if p[0] == "k" or p.startswith("vKill"):
            self.send("X09")
            return False
        if p[0] == "D":
            ev = self.event or {}
            if ev.get("leaves"):
                self.check_event()     # pc past the brk and x0 untouched before the app is let go
                self.left = True
            self.send("OK")
            return False
        return self.send("")       # unsupported (x, X, jThreadsInfo, qXfer, dyld queries, ...)

    def run(self):
        while True:
            p = self.recv_packet()
            if p is None:
                break
            if self.handle(p) is False:
                break
        if self.todo or (self.event and self.event["kind"] == "brk" and not self.left):
            self.failures.append("lldb stopped serving at: %s (%d stops not reached)" % (
                self.event.get("name") if self.event else "start", len(self.todo)))


def main():
    srv = socket.socket()
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("127.0.0.1", 0))
    srv.listen(1)
    with open(sys.argv[1], "w") as f:
        f.write(str(srv.getsockname()[1]))
    srv.settimeout(60)
    conn, _ = srv.accept()
    conn.settimeout(60)
    stub = Stub(conn, DETACH_EVENTS if sys.argv[3:] == ["detach"] else EVENTS)
    try:
        stub.run()
    except (socket.timeout, ConnectionError) as e:
        stub.failures.append("connection: %r" % e)
    result = dict(ok=not stub.failures, failures=stub.failures, stops=stub.report, packets=stub.packets)
    if len(sys.argv) > 2:
        with open(sys.argv[2], "w") as f:
            json.dump(result, f, indent=1)
    for e in stub.report:
        per_page = ", %.2f packets/page" % e["packets_per_page"] if "pages" in e else ""
        print("  %-42s %2d writes  packets %s%s" % (e["name"], e["writes"], e["packets"], per_page))
    for text in stub.failures:
        print("  FAIL " + text)
    sys.exit(0 if result["ok"] else 1)


if __name__ == "__main__":
    main()
