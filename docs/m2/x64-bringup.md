# M2: x86-64 hello.exe on the device (Wine ARM64EC + box64ec as xtajit64.dll)

Status 2026-12-20: on iPhone 18 Pro (iOS 27.0.1) with the Mac lldb JIT server attached
(`jit_serve --pass-signals`), **`hello-x86_64.exe` prints `hello from x86_64`**, with the interpreter
(`BOX64_DYNAREC=0`) and with the dynarec (default). It runs with Wine `winios/m2-integrate` unchanged and Box64
`winios/jit-split` plus one fix (patch 0007).

## 1. Results

| Program | Mode | Result | `__wine_main` → exit | Log |
|---|---|---|---|---|
| `hello-arm64ec.exe` (native ARM64EC, xtajit64 loaded but not used) | – | ✅ `hello from arm64ec` | 1.1 s (+seh) | – |
| `hello-x86_64.exe` | interpreter `BOX64_DYNAREC=0` | ✅ `hello from x86_64` | 0.68 s | `x64-interp-pass.log` |
| `hello-x86_64.exe` | dynarec, before the fix | ❌ stack overflow in nested exception dispatch | – | `x64-first-run.log` |
| `hello-x86_64.exe` | dynarec, box64 0007 | ✅ `hello from x86_64`, **0 exceptions** reach Wine's dispatcher (+seh) | 0.80–1.1 s | `x64-dynarec-pass.log` |

Timings (app log clock, launch = 0):
- Priming the box64ec code cache (wi_jit pool, 1 byte per 16 KB page through lldb): **32 MB ≈ 2.2–2.5 s**, 8 MB 0.56 s,
  4 MB 0.27 s. hello passes with 4 MB (`-wine-jit-mb=4`). After that the run itself also primes the native
  DLLs on load: ntdll, xtajit64 (4.8 MB, ~0.25 s), kernelbase, kernel32 and ucrtbase, about 0.5 s together.
- Whole run with `-wine-jit-mb=4`, dynarec: launch → exit **1.25 s**. With the default 32 MB pool it is 3.5–3.7 s.
- box64ec's fault-driven paths (SMC write protection, UDF traps) went through the attached debugger with no visible
  cost on hello: none of them fired at all.

## 2. Root cause: `mrs CTR_EL0` traps on iOS (Box64, fixed in patch 0007)

Interpreter mode passed on the first try, so the problem was in the dynarec. With `BOX64_LOG=1` every first block
logged `FillBlock at 0x140001020 triggered a segfault, truncating at 126`, then 125, 124, … down to `canceling`. A new
diagnostic (patch 0008) logs the fault behind that message:

```
[BOX64] FillBlock fault: code c000001d pc 0000000116F58C50 (box64ec+0x18c50) info 0 0 lr 0000000116F58C3C
[BOX64] FillBlock at 0000000140001250 triggered a segfault, truncating at 3(0000000140001260)
[BOX64] FillBlock fault: code c000001d pc 0000000116F5AC4C (box64ec+0x1ac4c) info 0 0 lr 0000000116F53088
```
`llvm-symbolizer` puts both at `ClearCache` (`dynarec_native.c:389`), which is `mrs x9, CTR_EL0`. Linux lets EL0 read
CTR_EL0 (SCTLR_EL1.UCT); **XNU doesn't, so the read raises SIGILL → `STATUS_ILLEGAL_INSTRUCTION`**. The chain of events:
1. `fill_block_metadata` → `ClearCache` traps on the first read of the cache type register.
2. Wine dispatches the fault to box64ec's `ResetToConsistentState`, which sees `fillblock_active` and longjmps back into
   FillBlock as if reading guest code had faulted. FillBlock drops one instruction and retries, until it gives up and
   creates an empty block.
3. Outside FillBlock the next `ClearCache` (empty block / jmpnext) traps again. This time the fault is reported to the
   **guest** as an illegal instruction at `hello.exe+0x1d70`. The CRT's handler at `hello.exe+0x1280` gets translated
   too and (presumably) faults the same way, and so on. Each `nested exception` frame takes ~5 KB of stack, and after ~5 s Wine gives up with
   `virtual_setup_exception stack overflow 1632 bytes` (the report "inside ntdll" was just where the last frame was).

The other suspects (debugger catching EXC_BAD_ACCESS/BRK, TEB/x18, KUSER, JIT alloc export, 16 KB protections, store
emulation) were not involved: once the trap was gone no exception reached Wine at all.

**Fix** (`vendor/box64` `winios/jit-split` 5a466a8, `patches/box64/0007`): under `WINIOS`, `ClearCache` doesn't read the
register and uses a constant CTR_EL0 instead: 64-byte D and I lines (Apple A-series lines are 64 bytes, M-series 128; a
smaller stride is still correct), IDC = DIC = 0, so it always does `dc cvau` + `ic ivau` (both allowed at EL0 on iOS).
Other `mrs` in Box64: only `cntvct_el0`/`cntfrq_el0` (`freq_wine.c`), which iOS allows, plus FPCR/FPSR/NZCV/TPIDRRO.
No other ID registers are read. Interpreter-only builds were never affected: they never call `ClearCache`.

Why the Mac didn't catch it: the earlier box64ec tests on the Mac were host tests (`tests/box64-jitmem`, `box64-usd`), which don't
run `ClearCache` from the PE DLL. Whether macOS also traps CTR_EL0 hasn't been checked.

## 3. Tooling added

- `scripts/stage-wine-runtime.sh --x64`: stages `vendor/box64-build-ios/arm64ec/box64ec.dll` (or `$BOX64EC`) as
  `wine/lib/wine/aarch64-windows/xtajit64.dll` (unstripped, for symbolized backtraces), plus `tests/hello-x86_64.exe` and
  `tests/hello-arm64ec.exe`. `--no-prefix-template` leaves out `build/prefix-template` (used here to keep the runs independent
  of the prefix template work). `wi_wine_prepare_prefix` copies every bundled DLL into `system32`, xtajit64 included.
- App: `-wine-env=K=V` (repeatable) sets environment variables before Wine starts. The Windows process inherits them, so
  that is how BOX64_* settings reach box64ec: `-wine-env=BOX64_DYNAREC=0 -wine-env=BOX64_LOG=1`.
- `App/Runtime/winios_host.h` synced with Wine's v2 header (the app now registers hooks version 2: `exec limit 0x1000000000`).
- Box64 patch 0008: the `FillBlock fault:` log line above (LOG_INFO, only when a FillBlock is cancelled).

Run recipe:
```
scripts/build-box64-ios.sh arm64ec
scripts/stage-wine-runtime.sh --x64 --no-prefix-template
scripts/device-build.sh 00008160-001529522180000A 46656N78RW
scripts/device-jit-test.sh 00008160-001529522180000A dev.winios.app.46656N78RW -wine-hello -wine-fresh \
    -wine-exe=hello-x86_64.exe -wine-jit-mb=8 -winedebug=err+all -wine-env=BOX64_LOG=1
```
Check `jit attached` in the output. One run in ten came up with `jit none`, because lldb attached after the app's ping. Wine then
still loads box64ec, but the PE images can't be primed and the run exits at once. Just retry.

## 4. Remaining / next

1. **Detached / StikDebug runs.** Every run so far kept the Mac debugger attached. Each native DLL is primed when it loads
   (ntdll-host-hooks.md "Detaching"), so a detach before hello's DLLs are loaded isn't possible yet. Also, box64ec's fault
   paths (SMC, UDF suspend, alignment, KUSER fallback) have not fired on device at all with hello. They need a test that triggers them, under both lldb
   `--pass-signals` and StikDebug.
2. Test exes from box64ec-port.md §8.4 (SMC on a mixed 16 KB page) and §9.6.3 (KUSER through a register, LODS, write
   under `__try`), to exercise those paths on the device.
3. Pool size: 32 MB priming dominates startup (2.3 s). Size it per app or prime lazily. The constant `rw - rx` delta rule
   rules out growing the pool later unless a second alias region can be placed at the same delta.
4. The FillBlock recovery logic should not trust that a fault in Box64's own C code (outside guest-memory reads) is a guest
   code fault. Here it hid the real trap behind 120 "truncating" messages. Low priority now that the cause is fixed.
5. `wineboot` still can't start (in-process server). Unrelated to x64.
