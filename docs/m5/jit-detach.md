# Prepare N MB, then let the debugger go

2026-12-23. **Status: Mac only and compiled for iOS. Never run on the phone.** Off by default.
Code: `wi_jit_prepare_pool`, `wi_jit_detach`, `wi_jit_reattach` (`App/Runtime/wi_jit.c`), `App/Runtime/wi_jit_plan.c`
(which program, how much), `setup_jit` (`App/Runtime/wi_wine.c`).

## 1. Use

| Switch | Effect |
|---|---|
| `-wine-jit=pool` | prepare the pool, detach, then start Wine |
| `-wine-jit-pool-mb=<n>` | pool size instead of the automatic one |
| `-wine-jit-reclaim` | also marks the pool's unused pages reusable (section 5; untested on the phone) |
| `wi_wine_set_jit_pool(on, bytes)` | the same for a setting in the app: launches that ask for `ATTACHED` become `POOL`. `-wine-jit=` wins |

`attached`, `detach` (Box64 interprets) and `none` are unchanged.

| Program | Pool | Debugger |
|---|---|---|
| x86-64, .NET | 128 MB | leaves |
| `steam.exe`, anything below `\steamapps\` | 512 MB | leaves |
| Wine's own (`C:\windows\...`, in the app) | 128 MB | leaves |
| imported ARM64, ARM64EC, ARM64X | none | **stays** for the whole run |
| file can't be read, or no signed code in the app | none | stays |

An automatic size is at most a quarter of the memory the app may still take, and at least 16 MB. The range is 640 MB
or the pool, whichever is larger. All slots share the pool; ntdll gives a process's blocks back when it ends.

## 2. Protocol for the debugger side (StikDebug, lldb, the built-in helper)

`brk #0xf00d`, command in x16, arguments in x0 and x1, result in x0. Full description: `docs/m2/jit-protocol.md`.

| Step | App | Debugger |
|---|---|---|
| 1 | x16 = `0x57490000`, ping | ours replies `0x57494E494F53`; others leave x0 as it is |
| 2 | x16 = 1, x0 = address, x1 = length; several times: up to 16 MB, then up to 64 MB each | writes into every 16 KB page, x0 = address, continues |
| 3 | x16 = 0, detach | sets pc past the `brk` **first**, leaves x0 alone, then sends `D` and ends its script |
| 4 | runs on because it was detached; polls `P_TRACED` (`sysctl KERN_PROC_PID`) every 2 ms, up to 2 s | nothing. There is no reply |

- **Confirmation is `P_TRACED` going clear.** `CS_DEBUGGED` stays set, and prepared pages stay executable.
- pc must be past the `brk` before `D`. Otherwise the app hits it again with nobody there and dies with SIGTRAP.
- `D` must let the app run. Do not kill it, and do not leave it stopped.
- An unknown x16 must be skipped with x0 unchanged. The app relies on it for the ping.
- Every stop that is not this `brk` goes back to the app with its signal (`vCont;S<sig>`). In attached mode Wine needs that all the time.
- The app never traps again after step 3, even if the debugger is still there after 2 s (it logs that).
- **The helper must not assume that a detach comes.** With an imported ARM64 program it has to serve until the app ends.
- Attaching again later is fine, between two programs only. The app looks at the start of the next program, pings again,
  tops the pool up and detaches again. While Wine runs, a new debugger is not asked for anything.

lldb: `scripts/lldb_wait_attach.py` detaches and prints `process state: detached`; `scripts/device-jit-test.sh` then waits
for the app to end (`WAIT`, now 300 s). lldb reports success even when the debugserver answers `D` with an error, so the
app's own `P_TRACED` check is the one to trust.

For the UI: after the detach `wi_jit_debugger_attached()` is false, so `JITStatusView` says "JIT not enabled" although x64
programs still get JIT. Use `wi_wine_jit_pool_ready()` as well. `App/Views` was not changed here.

## 3. What needs the debugger after the start

From the code, not from a phone run.

| What | Today, attached | After the detach |
|---|---|---|
| Code cache growth | prepared on demand | only what is prepared. Then section 4 |
| Loading imported ARM64/ARM64EC code, also DLLs and child processes | pages prepared at load | **refused**, `STATUS_DYNAMIC_CODE_BLOCKED`, ntdll logs why. An x64 program that starts an ARM64 one loses that child |
| Native executable memory in ARM64 processes | prepared | refused |
| Making Wine's signed code writable (inline hooks on Wine DLLs, some overlays and anti-cheat) | replaced by a prepared copy | refused, logged |
| x18/TEB faults, KUSER accesses, stores to code pages | caught at the fault port | not needed: no port is made, the same emulation runs in the SIGSEGV handler |
| `brk` from our code | served | never executed: each one checks first |
| `brk` from a Windows program (`DebugBreak`) | StikDebug's script loops on it | plain SIGTRAP, becomes a Windows exception |
| Suspend and other signals | through the debugger, about 8 ms each with StikDebug | delivered directly |
| Processes started later in other slots (x64) | same pool | same pool, no debugger needed |

So the pool mode should also remove the debugger's cost per signal. That gain is expected, not measured.

## 4. When the pool runs out

`wi_jit_alloc` fails, Box64 gets "no memory" and interprets that block. Code that is already translated goes on at full
speed. Box64 tries again each time, so freed blocks are used, but the failed translation is paid again too. Log line at
the 1st, 2nd, 4th, 8th... refusal:

    jit: code cache exhausted (only 128 MB was prepared before detaching): 130900 KB in use, request 2048 KB refused (1 so far); ...

The final `jit: final:` line has the peak and the refused total. Fix: a larger `-wine-jit-pool-mb=`. Remembering the
failure in Box64 for a while would save the repeated translation; that needs a Box64 patch and is not done.

A later program in the same app run uses the same pool. If it wants more (Steam after a small program), the log says so;
enabling JIT again before the start tops it up.

## 5. Cost

Prepared pages are dirty at once, touched by Box64 or not: preparing writes to each one. 64 MB took the footprint from 17
to 81 MB (`docs/spikes/M2-signed-code-results.md`). So a pool costs its full size from the start.

| Pool | Memory | StikDebug (about 470 MB/s, from 8 MB in 0.017 s) | lldb over USB (0.70 ms per page) |
|---|---|---|---|
| 128 MB | 128 MB | 0.3 s | 6 s |
| 512 MB | 512 MB | 1.1 s | 23 s |

The times are extrapolated. `-wine-jit-reclaim` marks unused pages `MADV_FREE_REUSABLE`; the footprint went back to 17 MB
in the earlier test and the pages stayed executable. The kernel really taking such pages under memory pressure was never
seen, and nobody can prepare them again after a detach, so it stays opt-in.

Sizes: Doom peaks at 4.1 MB, the highest single program in our logs at 56 MB, Steam with a Unity game at 399 MB (256 MB was too small).

## 6. Tests on the Mac

| Test | Result |
|---|---|
| `tests/jit-pool/run.sh plain`, `asan`, `tsan` | 21 tests each. New: 6 slots with 3 threads each on one pool, too small a pool, second program and re-attach, a debugger that leaves late or never, reclaim |
| `tests/jit-pool/run.sh plan` | 11 programs and the sizes |
| `tests/jit-pool/run.sh lldb` | real lldb against a fake debugserver, now also the detach |
| `tests/mp-app/run.sh 3` | 74 checks with real Wine and Box64. New: pool, re-attach for ARM64, 22 processes on one pool, a 3 MB pool |

`perf-x86_64.exe` on the Mac ran at about the same speed from the detached pool as in attached mode (crc32 312 against 318 MB/s,
interpreter 41). On the Mac the debugger is a stand-in and making memory executable needs none, so this shows the
bookkeeping, not that iOS plays along.

## 7. On the phone, in this order

    U=<udid>; B=<bundle id>
    J() { scripts/device-jit-test.sh $U $B "$@"; }
    # 1 small: does it detach, and does JIT work afterwards?
    J -wine-hello -wine-exe=hello-x86_64.exe -wine-jit=pool -wine-jit-pool-mb=16
    # 2 speed, attached against pool
    J -wine-hello -wine-exe=perf-x86_64.exe -wine-jit=attached
    J -wine-hello -wine-exe=perf-x86_64.exe -wine-jit=pool
    # 3 many processes; then a pool that is too small
    J -run-bottle=tools -import-from-documents=multiproc-x86_64.exe -run-args=console -wine-jit=pool
    J -run-bottle=tools -import-from-documents=multiproc-x86_64.exe -run-args=console -wine-jit=pool -wine-jit-pool-mb=3
    # 4 an ARM64 program must stay attached
    J -wine-hello -wine-exe=hello-aarch64.exe -wine-jit=pool
    # 5 StikDebug instead of lldb
    J --stikdebug -wine-hello -wine-exe=perf-x86_64.exe -wine-jit=pool

Step 3 needs `multiproc-x86_64.exe` in the app's Documents. Good: `jit: debugger has left (... ms ...)`, then
`mode: jit pool (...)`, and no "refused" in `jit: final:`. After that a game, and Steam last (lldb needs about 23 s before
Wine starts).

## Phone results, 2026-12-23 (iPhone 18 Pro, lldb asked to leave, `-wine-jit=pool`)

| Test | Result |
|---|---|
| `hello-x86_64`, 16 MB | runs; debugger gone 25 ms after it was asked |
| `perf-x86_64`, 39 tests | 99 % of the attached speed (geometric mean, lowest 95 %) |
| Doom timed demo, `-noblit` | 961 fps, as attached |
| `hello-aarch64` | stays attached by itself |
| `multiproc` stress (20 programs) | pass |
| Steam and Deepest Sword, 512 MB | 2 of 2 starts run at 60 fps. **The game's window comes 19 s after Wine's start, attached 54 s** |
| Memory | +111 MB for the 128 MB pool, +496 MB for 512 MB |
| Preparing over USB with lldb | 128 MB 4.6 to 5.8 s, 512 MB 16.7 s |

`STRONGMEM=1` on the phone (Doom, `-noblit`): off 961 fps, barriers 586, LRCPC2 459 with the debugger attached and 530 without
(the other two are the same either way). So LRCPC2 is slower than barriers on this chip, the opposite of the Mac (M2 Pro: 125, 325, 504).

**The setting "Let the debugger go"** (run with `-jitPool YES`, which is how the app reads the switch; the switch itself wasn't
tapped): Doom 58 fps on and off. Steam to Deepest Sword's window, from the launch: 28 to 29 s on (3 of 3 starts), 48 to 57 s off
(6 starts). About 20 s of the 28 are lldb preparing 512 MB over USB.

Not run yet: StikDebug and the built-in helper with a pool, long sessions, a pool that runs out.
