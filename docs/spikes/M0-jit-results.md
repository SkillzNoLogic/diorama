# M0 — JIT results on device (2026-12-20)

**Device:** iPhone 18 Pro (iPhone19,2), iOS 27.0.1 (24A446), 16 KB pages.
**Signing:** free Personal Team via Xcode (`App/Resources/WiniOS-FreeTeam.entitlements`):
`get-task-allow` + `increased-memory-limit` accepted, `extended-virtual-addressing` **rejected**
for free teams.
**Debugger:** lldb from the Mac over USB (`scripts/device-jit-test.sh`), same effect as StikDebug.

| Test | Result |
|---|---|
| Code-sign flags, no debugger | `0x22003305`, not debugged |
| Flags after lldb attach | `0x32003005`, `CS_DEBUGGED` set ✅ |
| App: mmap RW → write → mprotect RX → call | ❌ `EXC_BAD_ACCESS code=2` on first instruction |
| Debugger allocates r-x, debugger writes code, app calls | ✅ returned 42 |
| Debugger rewrites existing executable code, app calls | ✅ returned 7 |
| Debugger allocates rwx, app writes, app calls | ❌ `EXC_BAD_ACCESS code=2` |
| Debugger write throughput (4 MB, one call) | 0.80 s → **5.0 MB/s** |
| Debugger small write (256 B) | **25.6 ms per write** |

## What it means
- A debugger alone isn't enough on this device (TXM era): the app can never make its
  own pages executable. **Only memory the debugger writes can run.**
- That works, so the project isn't blocked, but it reshapes the design:
  - The x86 translator must **batch** generated code into big flushes, and a
    **persistent translated-code cache** (was M6) becomes essential.
  - Wine must load DLL/EXE code sections through the debugger, which is slow at 5 MB/s.
    Load lazily and cache.
- Numbers are for lldb + Python over USB, the worst case. An on-device debugger
  (StikDebug) should be much faster per write; still to be measured.

## Next spikes (M1)
1. **Mirror mapping:** debugger allocates r-x; can the app create an RW alias of the
   same pages (`vm_remap` / `mach_make_memory_entry`) and write through it? If yes,
   JIT is nearly free after setup. Biggest open question.
2. Per-write cost with StikDebug on device, compared with lldb over USB.
3. Large reservations, address-space layout, what sits below 4 GB.

Reproduce: `./scripts/device-jit-test.sh <udid> <bundle-id> [--no-debugger | --assisted]`
