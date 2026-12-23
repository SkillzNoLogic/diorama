# lldb helpers for device-jit-test.sh.
#   wait_attached : wait until the async device attach has stopped the process
#   jit_serve     : run the process, serving the app's JIT requests until it stops
#                   for any other reason (SIGSTOP when done, a crash) or asks us to
#                   detach.
#
# Protocol = StikDebug's universal.js (see docs/m2/jit-protocol.md), so the app
# behaves the same with this Mac server and with stock StikDebug on-device:
#   brk #0xf00d, x16 = command, args x0..x2, result in x0, pc advanced past brk
#     0           detach
#     1           prepare region: x0 = addr (0 = allocate r-x), x1 = len -> x0 = addr
#                 "prepare" = write one byte (0x69, like StikDebug) at the start of
#                 every 16 KB page, which is what lets TXM run app-written code there
#     2           script text (x0 = ptr, x1 = len): StikDebug evals it; we just log it
#   WiniOS-only (stock StikDebug ignores them, leaving x0 unchanged):
#     0x57490000  ping -> x0 = 0x57494E494F53 ("WINIOS")
#     0x57490001  alloc: x0 = size, x1 = perms (1 r, 2 w, 4 x) -> addr   (M0/M1 spikes)
#     0x57490002  copy:  x0 = dst, x1 = src, x2 = len -> 1/0              (M0/M1 spikes)
#     0x57490003  prime mode: x0 = index into PRIME_MODES -> 0x57490100 + index
#                 (the app picks how the next prepares are written: -wine-jit-prime=,
#                 -spike=prime-modes; an unknown index is left alone like an unknown command)
#   brk #0xf00e (old M0/M1 copy trap) is still accepted.
#
#   jit_serve [--prime=byte|zero|pair|byte-raw|pair-raw] [--pass-signals]
#       How "prepare" writes (docs/perf/jit-pool.md section 4). Over USB the cost is the
#       number of packet round trips, and lldb's WriteMemory is two per call
#       (qMemoryRegionInfo, then M):
#         byte      StikDebug-identical: 0x69 into the first byte of every page,
#                   one WriteMemory each                          2 round trips per page
#         pair      one 2-byte zero write across every second page boundary (last byte of
#                   one page, first byte of the next)             1 per page
#         byte-raw  as byte, but the M packet is sent directly
#                   (`process plugin packet send`)                1 per page
#         pair-raw  both                                          0.5 per page
#         zero      bulk zero writes over the whole region (slow: all the bytes travel)
#       pair* assume that a write spanning two pages primes both: verify on the device
#       with -spike=prime-modes before relying on it.
#       --pass-signals: hand the signals Wine/Box64 use (SIGSEGV, SIGBUS, SIGILL, SIGFPE,
#           SIGUSR1/2, SIGQUIT, SIGPIPE, SIGALRM, SIGIO, SIGCHLD, SIGWINCH, SIGINT, SIGTERM,
#           SIGHUP, SIGXCPU, SIGXFSZ) straight to the app without stopping, like universal.js
#           forwards them. Mach exceptions EXC_BAD_ACCESS / EXC_BAD_INSTRUCTION /
#           EXC_ARITHMETIC must not be caught by debugserver either: set
#           `settings set platform.plugin.darwin.ignored-exceptions
#            EXC_BAD_ACCESS|EXC_BAD_INSTRUCTION|EXC_ARITHMETIC` BEFORE attaching
#           (device-jit-test.sh does when PASS_SIGNALS=1). Other brk immediates and
#           SIGSTOP/SIGTRAP/SIGABRT still stop the server (logged with a backtrace).
import time
import lldb

def _brk(imm):
    return 0xD4200000 | (imm << 5)

BRK_F00D = _brk(0xF00D)
BRK_F00E = _brk(0xF00E)
PAGE = 16384

CMD_DETACH, CMD_PREPARE, CMD_SCRIPT = 0, 1, 2
CMD_PING, CMD_ALLOC, CMD_COPY, CMD_PRIME_MODE = 0x57490000, 0x57490001, 0x57490002, 0x57490003
PING_REPLY = 0x57494E494F53
PRIME_MODE_REPLY = 0x57490100
PRIME_MODES = ["byte", "zero", "pair", "byte-raw", "pair-raw"]   # index = x0 of CMD_PRIME_MODE (wi_jit.c)

def wait_attached(debugger, command, result, internal_dict):
    deadline = time.time() + 20
    while time.time() < deadline:
        proc = debugger.GetSelectedTarget().GetProcess()
        if proc and proc.IsValid() and proc.GetState() == lldb.eStateStopped:
            result.PutCString("attached, pid %d stopped" % proc.GetProcessID())
            return
        time.sleep(0.25)
    result.PutCString("attach not complete")

def _reg(frame, name):
    return frame.FindRegister(name).GetValueAsUnsigned()

def _set(frame, name, value):
    e = lldb.SBError()
    frame.FindRegister(name).SetValueFromCString(str(value), e)

def _finish(thread, pc, x0=None):
    """Result into x0, then step over the brk. In this order: moving the pc can invalidate
    the frame object when the brk has no symbol (stripped build), and a register write
    through a stale frame is silently dropped."""
    if x0 is not None:
        _set(thread.GetFrameAtIndex(0), "x0", x0)
    thread.GetFrameAtIndex(0).SetPC(pc + 4)

def _prime_writes(addr, n, mode):
    """The (address, bytes) writes that prepare [addr, addr+n) in this mode (not zero)."""
    pages = (n + PAGE - 1) // PAGE
    if mode.startswith("pair"):
        writes = [(addr + i * PAGE - 1, b"\0\0") for i in range(1, pages, 2)]
        if pages % 2:
            writes.append((addr + (pages - 1) * PAGE, b"\0"))
        return writes
    return [(addr + i * PAGE, b"\x69") for i in range(pages)]

_raw_broken = False

def _raw_write(debugger, addr, data):
    """One M packet, without lldb's memory layer (which asks qMemoryRegionInfo first)."""
    res = lldb.SBCommandReturnObject()
    debugger.GetCommandInterpreter().HandleCommand(
        "process plugin packet send M%x,%x:%s" % (addr, len(data), data.hex()), res)
    return res.Succeeded() and "response: OK" in (res.GetOutput() or "")

def _prepare(proc, addr, n, mode, out, debugger=None):
    global _raw_broken
    e = lldb.SBError()
    if addr == 0:
        addr = proc.AllocateMemory(n, lldb.ePermissionsReadable | lldb.ePermissionsExecutable, e)
        if e.Fail():
            out("prepare: alloc %d failed: %s" % (n, e.GetCString()))
            return 0
    t = time.time()
    pages = (n + PAGE - 1) // PAGE
    count = 0
    if mode == "zero":
        chunk = 4 << 20
        zeros = bytes(chunk)
        off = 0
        while off < n:
            k = min(chunk, n - off)
            if proc.WriteMemory(addr + off, zeros[:k], e) != k:
                out("prepare: write at 0x%x failed: %s" % (addr + off, e.GetCString()))
                return 0
            off += k
            count += 1
    else:
        raw = mode.endswith("-raw") and debugger is not None
        for a, b in _prime_writes(addr, n, mode):
            if raw and not _raw_broken:
                if _raw_write(debugger, a, b):
                    count += 1
                    continue
                _raw_broken = True
                out("prepare: raw packet write at 0x%x failed; using WriteMemory from here on" % a)
            if proc.WriteMemory(a, b, e) != len(b):
                out("prepare: write at 0x%x failed: %s" % (a, e.GetCString()))
                return 0
            count += 1
    dt = time.time() - t
    out("prepare(0x%x, %d KB, %s): %d pages in %.2f s (%.2f ms/page), %d writes" %
        (addr, n >> 10, mode, pages, dt, dt * 1000 / max(pages, 1), count))
    return addr

PASS_SIGNALS = ["SIGSEGV", "SIGBUS", "SIGILL", "SIGFPE", "SIGUSR1", "SIGUSR2", "SIGQUIT",
                "SIGPIPE", "SIGALRM", "SIGVTALRM", "SIGPROF", "SIGIO", "SIGCHLD", "SIGWINCH",
                "SIGINT", "SIGTERM", "SIGHUP", "SIGXCPU", "SIGXFSZ", "SIGURG"]

def _pass_signals(proc, out):
    sigs = proc.GetUnixSignals()
    done = []
    for name in PASS_SIGNALS:
        n = sigs.GetSignalNumberFromName(name)
        if n > 0:
            sigs.SetShouldStop(n, False)
            sigs.SetShouldNotify(n, False)
            sigs.SetShouldSuppress(n, False)
            done.append(name)
    out("passing signals to the app: %s" % " ".join(done))

def _report_stop(proc, thread, out):
    out("stopped: %s at 0x%x" % (thread.GetStopDescription(200), thread.GetFrameAtIndex(0).GetPC()))
    for t in proc:
        if t.GetStopReason() in (lldb.eStopReasonNone, lldb.eStopReasonInvalid) and t.GetIndexID() != thread.GetIndexID():
            continue
        out("thread #%d %s:" % (t.GetIndexID(), t.GetName() or ""))
        for i, f in enumerate(t):
            if i >= 24:
                break
            out("  #%d 0x%x %s" % (i, f.GetPC(), f.GetFunctionName() or f.GetModule().GetFileSpec().GetFilename() or "?"))
        regs = " ".join("%s=0x%x" % (r, _reg(t.GetFrameAtIndex(0), r)) for r in ("x0", "x1", "x2", "x16", "x18", "lr", "sp", "fp"))
        out("  regs: " + regs)

def _stopped(proc, err):
    """(thread, pc, instruction at pc) of every thread that has a stop reason."""
    found = []
    for t in proc:
        if t.GetStopReason() in (lldb.eStopReasonNone, lldb.eStopReasonInvalid):
            continue
        pc = t.GetFrameAtIndex(0).GetPC()
        found.append((t, pc, proc.ReadUnsignedFromMemory(pc, 4, err)))
    return found

def _passes_by(proc, thread):
    """True if the thread only stopped along with another one: it holds a signal that lldb
    hands to the app without stopping (--pass-signals), delivered when we continue."""
    if thread.GetStopReason() != lldb.eStopReasonSignal:
        return False
    return not proc.GetUnixSignals().GetShouldStop(thread.GetStopReasonDataAtIndex(0))

def jit_serve(debugger, command, result, internal_dict):
    mode = "pair"   # measured on device 2026-12-20: 0.70 ms/page against 1.42 for byte, all pages run
    for word in command.split():
        if word.startswith("--prime="):
            mode = word[len("--prime="):]
    out = result.PutCString
    if mode not in PRIME_MODES:
        out("unknown --prime=%s, using byte" % mode)
        mode = "byte"
    debugger.SetAsync(False)
    proc = debugger.GetSelectedTarget().GetProcess()
    err = lldb.SBError()
    if "--pass-signals" in command:
        _pass_signals(proc, out)
    while True:
        proc.Continue()
        if proc.GetState() != lldb.eStateStopped:
            out("process state: %s" % lldb.SBDebugger.StateAsCString(proc.GetState()))
            return
        stopped = _stopped(proc, err)
        if not stopped:
            continue
        # The thread with a JIT request. Several threads can be reported in one stop (a
        # Wine thread takes a passed signal just as the primer thread asks for a chunk):
        # serve the request, the signal is delivered when the process continues. Anything
        # else that would have stopped us on its own (a crash) ends the serving as before.
        request = next((s for s in stopped if s[2] in (BRK_F00D, BRK_F00E)), None)
        other = next((s for s in stopped if s is not request and not _passes_by(proc, s[0])), None)
        if request is None or other is not None:
            _report_stop(proc, (other or stopped[0])[0], out)
            return
        thread, pc, insn = request
        frame = thread.GetFrameAtIndex(0)
        x0, x1, x2 = _reg(frame, "x0"), _reg(frame, "x1"), _reg(frame, "x2")
        if insn == BRK_F00D:
            cmd = _reg(frame, "x16")
            if cmd == CMD_DETACH:
                _finish(thread, pc)
                out("detach requested")
                # The app sees that we are gone by P_TRACED (docs/m5/jit-detach.md): no reply.
                e = proc.Detach()
                if e.Success():
                    out("process state: detached")
                    return
                out("detach failed: %s; serving on" % e.GetCString())
            elif cmd == CMD_PREPARE:
                _finish(thread, pc, _prepare(proc, x0, x1, mode, out, debugger))
            elif cmd == CMD_SCRIPT:
                e = lldb.SBError()
                text = proc.ReadMemory(x0, x1, e) if x1 else b""
                out("script (ignored by lldb server): %r" % (text[:200],))
                _finish(thread, pc)
            elif cmd == CMD_PING:
                _finish(thread, pc, PING_REPLY)
            elif cmd == CMD_PRIME_MODE and x0 < len(PRIME_MODES):
                mode = PRIME_MODES[x0]
                out("prime mode: %s" % mode)
                _finish(thread, pc, PRIME_MODE_REPLY + x0)
            elif cmd == CMD_ALLOC:
                p = (lldb.ePermissionsReadable if x1 & 1 else 0) | \
                    (lldb.ePermissionsWritable if x1 & 2 else 0) | \
                    (lldb.ePermissionsExecutable if x1 & 4 else 0)
                e = lldb.SBError()
                addr = proc.AllocateMemory(x0, p, e)
                if e.Fail():
                    out("alloc(%d, %o) failed: %s" % (x0, x1, e.GetCString()))
                    addr = 0
                else:
                    out("alloc(%d, %o) -> 0x%x" % (x0, x1, addr))
                _finish(thread, pc, addr)
            elif cmd == CMD_COPY:
                _finish(thread, pc, _copy(proc, x0, x1, x2, out))
            else:
                out("unknown command x16=0x%x (ignored, like StikDebug)" % cmd)
                _finish(thread, pc)
        else:
            _finish(thread, pc, _copy(proc, x0, x1, x2, out))

def _copy(proc, dst, src, n, out):
    e = lldb.SBError()
    data = proc.ReadMemory(src, n, e)
    ok = 0
    if e.Success():
        written = proc.WriteMemory(dst, data, e)
        ok = 1 if (e.Success() and written == n) else 0
    out("copy(0x%x <- 0x%x, %d) -> %d %s" % (dst, src, n, ok, "" if ok else e.GetCString()))
    return ok

def __lldb_init_module(debugger, internal_dict):
    debugger.HandleCommand("command script add -f lldb_wait_attach.wait_attached wait_attached")
    debugger.HandleCommand("command script add -f lldb_wait_attach.jit_serve jit_serve")
