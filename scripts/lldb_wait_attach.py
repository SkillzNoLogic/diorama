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
#   brk #0xf00e (old M0/M1 copy trap) is still accepted.
#
#   jit_serve [--prime=byte|zero] [--pass-signals]
#       --prime=byte (default): StikDebug-identical 1 byte/page; zero: one bulk zero write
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
CMD_PING, CMD_ALLOC, CMD_COPY = 0x57490000, 0x57490001, 0x57490002
PING_REPLY = 0x57494E494F53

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

def _prepare(proc, addr, n, mode, out):
    e = lldb.SBError()
    if addr == 0:
        addr = proc.AllocateMemory(n, lldb.ePermissionsReadable | lldb.ePermissionsExecutable, e)
        if e.Fail():
            out("prepare: alloc %d failed: %s" % (n, e.GetCString()))
            return 0
    t = time.time()
    pages = (n + PAGE - 1) // PAGE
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
    else:
        b = b"\x69"
        for i in range(pages):
            if proc.WriteMemory(addr + i * PAGE, b, e) != 1:
                out("prepare: write at 0x%x failed: %s" % (addr + i * PAGE, e.GetCString()))
                return 0
    dt = time.time() - t
    out("prepare(0x%x, %d KB, %s): %d pages in %.2f s (%.2f ms/page)" %
        (addr, n >> 10, mode, pages, dt, dt * 1000 / max(pages, 1)))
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

def jit_serve(debugger, command, result, internal_dict):
    mode = "zero" if "--prime=zero" in command else "byte"
    out = result.PutCString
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
        thread = next((t for t in proc if t.GetStopReason() not in (lldb.eStopReasonNone, lldb.eStopReasonInvalid)), None)
        if thread is None:
            continue
        frame = thread.GetFrameAtIndex(0)
        pc = frame.GetPC()
        insn = proc.ReadUnsignedFromMemory(pc, 4, err)
        x0, x1, x2 = _reg(frame, "x0"), _reg(frame, "x1"), _reg(frame, "x2")
        if insn == BRK_F00D:
            cmd = _reg(frame, "x16")
            frame.SetPC(pc + 4)
            if cmd == CMD_DETACH:
                out("detach requested")
                proc.Detach()
                out("process state: detached")
                return
            elif cmd == CMD_PREPARE:
                _set(frame, "x0", _prepare(proc, x0, x1, mode, out))
            elif cmd == CMD_SCRIPT:
                e = lldb.SBError()
                text = proc.ReadMemory(x0, x1, e) if x1 else b""
                out("script (ignored by lldb server): %r" % (text[:200],))
            elif cmd == CMD_PING:
                _set(frame, "x0", PING_REPLY)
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
                _set(frame, "x0", addr)
            elif cmd == CMD_COPY:
                _set(frame, "x0", _copy(proc, x0, x1, x2, out))
            else:
                out("unknown command x16=0x%x (ignored, like StikDebug)" % cmd)
        elif insn == BRK_F00E:
            frame.SetPC(pc + 4)
            _set(frame, "x0", _copy(proc, x0, x1, x2, out))
        else:
            _report_stop(proc, thread, out)
            return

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
