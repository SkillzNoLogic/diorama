# M5: Steam web helper "crash 2" (EXCEPTION_STACK_OVERFLOW in KiUserExceptionDispatcher), 2026-12-22

Agent: Exception-loop. Mac only (no phone). Follows `docs/m5/steam.md` (section 5, crash 2) and
`docs/m5/misaligned-atomics.md` (section 6, Steam re-run with Wine 0028).

## Verdict

- **Crash 2 is not an exception-dispatch bug.** No exception is raised between the frames that use up
  the stack. It is ordinary x64 recursion inside Chromium (`libcef.dll`): Chromium's Windows system-font
  setup (`SystemParametersInfo(SPI_GETNONCLIENTMETRICS)`, then one `gfx::Font` for each of the 5
  NONCLIENTMETRICS fonts) falls back to the "default font" when GDI has no font for a face. The default
  font is the message font, which is the one being set up, so the setup starts again: 7 x64 frames and
  0x700 bytes of stack per round, until the 1 MB (or 8 MB) main-thread stack runs out.
  `EXCEPTION_STACK_OVERFLOW` at `ntdll+0xb622c` is only where the guard page was hit, and that's why it
  looked like a loop in `KiUserExceptionDispatcher`.
- **Why only on our Mac setup:** every host Wine build (`build/wine-host`, `ma-wine-host`, …) is
  configured `--without-freetype`, and its `fonts/` directory has no `.ttf` files. So GDI has **no
  fonts at all**: `CreateFontIndirect("Tahoma")` + `GetTextMetrics` fails. CrossOver has fonts. The
  phone build (`build/wine-ios`, `--with-freetype=static`, fonts staged by `scripts/stage-fonts.sh`)
  has fonts too, so this crash should **not** happen on the phone.
- **Fix for crash 2 (Mac host build, no source change):** build win32u (and dwrite) with FreeType and give
  the build Wine's own fonts (`build/el-steam/scripts/freetype-host.sh`). With that, plus two prefix
  settings for the next two blockers (section 3), **Steam's login window draws completely under
  ARM64EC Wine + box64ec on the Mac**: "Sign in to Steam", account and password fields, and a live QR
  code from Valve. The window was painted 35.6 s after launch (WINEDEBUG=-all, before 0033). Screenshot:
  `build/el-steam/shots/login-final.png`.
- **A real box64ec bug found on the way, fixed: `patches/box64/0033`.** Once the web helper got this
  far, it kept dying: "Unhandled page fault on read access to 0000007000140000" in `libcef+0922cc1a`.
  That is Chromium's sampling profiler (`StackCopier`) copying the main thread's stack from the `Rsp`
  that `GetThreadContext` returned. The `Rsp` was on box64ec's **emulator stack**, just below the
  thread's real stack. Two box64ec paths run on the emulator stack while
  `ChpeV2CpuAreaInfo->InSimulation` is 0:
  - the helper path of the fast native-call return;
  - the emulated-`syscall` path.

  A `SuspendThread` arriving in either window gets the native SP/PC as the x64 context.
  `tests/pe-exceptions suspend_context` shows it (7 to 12 of 10000 samples wrong before the fix, 0
  after). With 0033 there are no more unhandled faults in Steam runs (0 in 150 s + 200 s). The
  login window painted 9.2 s after launch in one run and 40.4 s in the next (`+seh` logging on). The
  time depends on whether the first web helper survives (next point); CrossOver takes 8 to 9 s.
- Wine patches 0029-0030 and Box64 patches 0034-0039 are unused. The other exception patterns
  (vectored handlers that change the context, guard pages, C++ throw through native `qsort`, nested
  exceptions, `__chkstk` stack growth) all pass on box64ec (section 5).
- Still open: **the web helper still restarts every 30 to 80 s** (7 starts in 200 s). The causes are
  Chromium `CHECK`s (`int3; ud2` at 4 sites in `libcef`) and once a write access violation in V8 code
  (`libcef+032f6544`). Steam starts it again each time and the login window comes back. Not solved
  (section 6).

## 1. Finding the recursion

1. `build/ma-steam/steam2.log` (`+seh,+process`) already showed it. On the web helper's main thread,
   `uisettings2_get_TextScaleFactor` (a Wine fixme, one per call) is logged about 560 times before the
   overflow. The `value` pointer (a local of the caller) is **exactly 0x700 lower each time**
   (`…E030`, `…D930`, `…D230`, …), and there is nothing between the calls: no `+seh` exception and no
   window message (checked with `+msg`, `build/el-steam/logs/msg1.log`). In CrossOver's log
   (`steam-scout/logs/run1.log`) the same fixme appears 4 times.
2. A temporary diagnostic in `windows.ui` (`RtlCaptureStackBackTrace` in that fixme; already
   removed) gave the x64 call stack. Wine's unwinder handles x64 frames under ARM64EC.
   Symbolized with the module ranges from `+module` (`build/el-steam/logs/diag1-backtraces.txt`), the
   cycle is:
   ```
   libcef+158ec89 -> +1a047e2 -> +1a04fd1 -> +1a04dd9 -> +1a059cd -> +158efbf -> +158f1eb -> +158ec89 ...
   ```
   The `TextScaleFactor` call sits under `+158ec29` in each round.
3. Disassembly of the function at `libcef+158ea80` (`build/el-steam/logs/libcef-sysfonts-init.s`). Its
   entry sets `ecx=4` (the message font) and jumps to a common body. That body:
   - checks the "initialised" flag at `0x18ca2bb7c`;
   - otherwise calls `SystemParametersInfoW(0x29 = SPI_GETNONCLIENTMETRICS, 0x1f8)`, reads the text
     scale factor, `GetDC(0)`, `GetDeviceCaps(LOGPIXELSY)` and divides by 96;
   - calls `0x18158f100(type, …)` for types 0, 1, 2, 4, 3;
   - sets the flag only after all five.

   This is `gfx::win` system-font setup. Font type 0 (caption) leads back to this function with
   type 4 (`GetDefaultSystemFont`) before the flag is set: infinite recursion.
4. Test program check (section 5, `system_fonts`): on `ma-wine-host`, DirectWrite lists 225 families,
   but GDI fails for all 5 NONCLIENTMETRICS fonts ("Tahoma": no text metrics). With FreeType
   (`el-wine-host`) all 5 work.

So the trigger is missing GDI fonts, not CPU emulation. The 27 access violations at `ntdll+0x682e8`
before each overflow in the earlier logs are unrelated (section 6).

## 2. Fix for the host Wine (FreeType)

`build/el-wine-host` is an APFS clone of `build/ma-wine-host` (Wine 0028 included). Its `srcdir` points
at `build/el-host-src`, a worktree on branch `winios/el-host` (= `winios/prefix-host`) with 0028
applied and not committed. `build/el-steam/scripts/freetype-host.sh <build>` then does the following:

- compiles `dlls/win32u/freetype.c` and `dlls/dwrite/freetype.c` with `-DHAVE_FT2BUILD_H
  -DSONAME_LIBFREETYPE="/opt/homebrew/lib/libfreetype.6.dylib" -I/opt/homebrew/include/freetype2`
  (Homebrew FreeType, arm64), then relinks `win32u.so` and `dwrite.so`;
- copies `fonts/*.ttf` from the source tree (Tahoma, Marlett, …) into `<build>/fonts`.

It does not reconfigure. Important: don't edit `include/config.h` in a build directory. `make` reruns
`config.status`, which overwrites the file and makes it newer than every object, so a full rebuild
follows. The script passes the defines on the compile command instead. It was tested on a fresh clone.

GDI is the part that matters. DirectWrite already had fonts, and dwrite's FreeType is only used for
rasterization. The permanent fix is to configure host Wine builds with FreeType (Homebrew, like
CrossOver). That belongs to whoever owns the host build: no `scripts/` file was changed here.

## 3. The next two blockers on the Mac (prefix settings, no code)

| Step | Symptom | Cause | Fix used (in `build/el-steam/prefix-ec` only) |
|---|---|---|---|
| fonts fixed | web helper stays up (no restarts, no overflow), but the page never paints: `webhelper.txt` stops after the `index.html` request (no `FirstPaint`). Steam's own 700×440 loading window keeps spinning (`shots/login2.png`). `cef_log.txt` grows to 170 MB of `gl_factory_win.cc(63) NOTREACHED` / `Failed to create shared context for virtualization` | with `--disable-gpu` Chromium still runs its in-process GPU thread on SwiftShader through ANGLE's Vulkan back end. Wine loads its **builtin** `vulkan-1.dll` in place of CEF's own, and the host Wine has no Vulkan (`--without-vulkan`), so ANGLE gets Vulkan 1.0 and EGL fails ("ANGLE requires a minimum Vulkan instance version of 1.1"). CrossOver has Vulkan (MoltenVK) | `HKCU\Software\Wine\AppDefaults\steamwebhelper_real.exe\DllOverrides` `vulkan-1`=`native`. CEF's loader and `vk_swiftshader.dll` (x64, runs through box64ec) then load. (`WINEDLLOVERRIDES=vulkan-1=n` works too) |
| Vulkan fixed | page paints and loads, then an **"Unexpected Transport Error"** window. `transport_steamui.txt`: `TCP connection request` / `Connection rejected` for every web helper connection | `steam.exe` checks which process owns the loopback connection (`GetExtendedTcpTable`, owner PID). The prefix template sets the `nsiproxy` service to `Start=3` (`docs/m2/prefix-template.md`), so nsiproxy is not running and every NSI call fails with error 2. That is also why `GetAdaptersAddresses returned 2` appears in Steam's logs (`docs/m5/steamcmd.md`) | `HKLM\System\CurrentControlSet\Services\nsiproxy` `Start`=2 |
| all three | **login window complete**, QR code loaded from Valve | – | – |

Earlier changes are kept in later rows: each row is measured with the fixes of the rows above it.

## 4. Results (Mac only; Steam not logged in)

Setup: `build/el-steam/prefix-ec` (an APFS clone of `build/ma-steam/prefix-ec` with the
`steamwebhelper.exe` wrapper from `steam-scout/probe/webwrap.c`, which adds `--single-process
--in-process-gpu --disable-gpu`). For the rows in this table, box64ec is `build/ma-box64-host`
(patches 0001-0032); section 4a has the runs with 0033. Wine is `build/el-wine-host`. Command: `steam.exe -noverifyfiles`.

| Run | Wine | Web helper | Login window | Log |
|---|---|---|---|---|
| msg1 | ma-wine-host (no fonts) | 3 starts in 90 s, each `EXCEPTION_STACK_OVERFLOW` (crash 2) | no | `logs/msg1.log` |
| font2/font3 | el-wine-host (FreeType) | **1 start, stays up**, no overflow | no: page never paints (Vulkan, section 3) | `logs/font2.log` |
| vk1 | + `vulkan-1=n` | page loads | no: "Unexpected Transport Error" | `logs/vk1.log` |
| run4 | + nsiproxy Start=2 | runs | **yes**, painted at +58.5 s (`+seh,+process` logging), QR loaded | `logs/run4.log`, `shots/login-ec.png`, `shots/login-ec-2.png` |
| final | same, vulkan override from the registry, `WINEDEBUG=-all` | runs | **yes, painted at +35.6 s** | `logs/final.log`, `shots/login-final.png` |

Memory at the login window (final run): web helper (`steamwebhelper_real.exe`) about 1.27 GB RSS,
`steam.exe` 250 MB, wrapper 8 MB. CrossOver/Rosetta paints in about 8 to 9 s. Our time of 35.6 s
includes the first JIT translation of `libcef.dll` (220 MB) by box64.

Exceptions in run4: 68 `DBG_PRINTEXCEPTION_C`, 9 RPC 0x6ba, 4 thread names, 3 AVs at
`ntdll+0x682e8` reading address 0x41 on fresh threads (handled, not identified, section 6), 1
`EXCEPTION_BREAKPOINT` in libcef. There were also 3 AVs at `libcef+0922cc1a`, and those were **not
harmless**: each one is an unhandled fault that kills a web helper (5 web helper starts in run4). The
login window shown is drawn by a restarted web helper. Section 4a covers this fault.

## 4a. Fault while copying the stack: GetThreadContext returns an Rsp on the emulator stack (box64ec, fixed by 0033)

- **Symptom** (`logs/pid1.log`, `+pid`): `wine: Unhandled page fault on read access to
  0000007000140000 at address …(libcef+0922cc1a) (thread 0170)`, then winedbg, then Steam starts a new
  web helper.
- **What the code is:** the function at `libcef+0922cbb0` copies `[rcx, rdx)` to a buffer and moves
  every pointer that points into the range. That is Chromium's
  `StackCopier::CopyStackContentsAndRewritePointers`, used by the sampling profiler: it suspends the
  main thread, `GetThreadContext`, copies from `Rsp` up to the TEB's `StackBase`.
- **The bad Rsp:** in all four crashes `rcx` (the sampled `Rsp`) is `…13f3d0`, 0xc30 **below** the
  main thread's stack `[…140000, …240000)`. The copy reads the readable memory below the stack, then
  faults at the stack's lowest page.
- **Minimal repro:** `tests/pe-exceptions` `suspend_context`. A thread alternates x64 loops, waits and
  native `sprintf`; the main thread does 10000 × `SuspendThread` + `GetThreadContext` + copy. On
  `ma-box64-host`, 7 to 12 samples per run have `Rsp` outside the stack. That memory is a separate
  committed 1 MB region just below the stack: the emulator stack, `EmulatorStackBase`. The `Rip` of
  those samples is in `box64ec!arm64_ec_fast_resume_helpers_stable`, `Box64EC_CaptureLiveMxcsr`, and
  ntdll `LdrpGetX64Information` / `arm64x_check_call`.
- **Cause:** Wine's suspend (`usr1_handler` in `unix/signal_arm64.c`) is cooperative only when
  `InSimulation` or `InSyscallCallback` is set. In that case it sets the doorbell, and the emulator later
  hands over the guest context. Otherwise Wine saves the native ARM64 registers and reports them as the
  x64 context (`Rsp` = native SP). Two box64ec paths break the rule "InSimulation is set whenever SP
  is on the emulator stack":
  1. `arm64_ec_fast_resume`, helper branch (`arm64_next_ec.S`, from patch 0011). It is taken when
     FPCR/FPSR changed during the native call (common: any FP code sets FPSR flags) or cross-process
     work is queued. It does `mov sp, x29` (the JIT frame on the emulator stack), calls
     `Box64EC_CaptureLiveMxcsr` (→ ntdll) and `process_pending_cross_process_work`, and sets
     `InSimulation = 1` only at the end. The fast branch already set it before switching the stack.
  2. `raise_emulation_syscall_kiuser` (`box64ec_dispatch.c`, an x64 `syscall` in an ntdll stub). It
     cleared `InSimulation`, then jumped to `KiUserExceptionDispatcher` with SP on its own
     emulator-stack frame, until Wine's `dispatch_syscall` set `InSimulation = 1` again. The constant
     `…13f3d0` of the Steam crashes is this frame: only fix 1 in place → still 1 crash per run
     (`logs/fix1.log`); both fixes → none (`logs/fix2.log`).
- **Fix, `patches/box64/0033-WINIOS-Box64EC-Keep-InSimulation-set-while-SP-is-on-.patch`:**
  1. In the helper branch, set `InSimulation = 1` before `mov sp, x29`, as the fast branch does.
  2. Leave `InSimulation` set on the emulation-syscall path. Wine's dispatcher sets it to 1 there
     anyway before `BeginSimulation`, so nothing after that point changes.
  3. `EmitInterruption` now clears it only right before `Box64EC_RaiseGuestException`, which clears
     it itself.

  Made in `build/el-box64-src` (branch `winios/el-exception`: `winios/jit-split` + patches 0011-0014
  + this commit). The two files are not touched by 0021-0032, and `patch --dry-run` on the full
  0001-0032 tree applies cleanly. The phone box64ec builds with it: `build/el-box64-ios` (22 patches
  applied).
- **Not changed, same class, smaller windows:** `Box64EC_RaiseGuestException` (`NtRaiseException`),
  `Box64EC_HandleSuspend` (`NtContinue`) and the box64ec exception paths that clear `InSimulation`
  still run on the emulator stack until their syscall. A suspend there is handled inside the syscall,
  where Wine reports the syscall frame's SP, also on the emulator stack. These paths are rare
  (exceptions only), but the same check would apply.

| Run (all with fonts, Vulkan override, nsiproxy) | box64ec | web helper starts / unhandled faults | login painted |
|---|---|---|---|
| run4 | ma-box64-host (0001-0032) | 5 / 3 × `libcef+0922cc1a` | +58.5 s (+seh logging) |
| final | ma-box64-host | (not traced) | +35.6 s (no logging) |
| fix1 | + fix 1 only | 5 / 1 × `libcef+0922cc1a` (the syscall path) | +31.8 s |
| fix2 (150 s) | **+ 0033** | 3 / **0** | +9.2 s (+seh logging), `shots/login-fix2.png` |
| fix3 (200 s) | + 0033 | 7 / **0** (6 `CHECK` breakpoints) | +40.4 s (+seh logging) |

With 0033 the web helper still restarts, now through `CHECK`s and not through this fault (section 6).

## 5. Test program: `tests/pe-exceptions`

`build.sh` (llvm-mingw, like `tests/pe-atomics`) builds `exceptions-x86_64.exe` (x64: runs through
box64ec) and `exceptions-arm64ec.exe` (reference). `exceptions-x86_64.exe [test]` runs all tests or
one; the exit code is the number of failures. Each exception test runs 2000 times and checks that the
stack pointer is unchanged afterwards: a leak per exception would make the stack drift, the pattern the
crash looked like.

| Test | What | ma-wine-host | el-wine-host |
|---|---|---|---|
| `veh_continue` | AV in x64 code; vectored handler edits RAX/RIP/RSP and returns `EXCEPTION_CONTINUE_EXECUTION` | ok | ok |
| `guard_page` | `PAGE_GUARD` touched; `STATUS_GUARD_PAGE_VIOLATION` handled by a vectored handler, then the access is retried | ok | ok |
| `cxx` | C++ throw/catch; throw from an x64 comparator **through Wine's native ARM64EC `qsort`** | ok | ok |
| `nested` | `RaiseException` handled by a vectored handler that throws and catches a C++ exception inside | ok | ok |
| `stack_growth` | fresh threads, 60 × 12 KB frames (`__chkstk` probes through the guard page) | ok | ok |
| `continue_handler` | `AddVectoredContinueHandler` after a handled exception | 0 of 2000 calls (reported, not counted) | same |
| `system_fonts` | the 5 NONCLIENTMETRICS fonts in GDI and DirectWrite | **FAIL**: GDI has no "Tahoma" (×5) | ok |
| `tcp_owner` | owner PID of a loopback connection from `GetExtendedTcpTable` | **FAIL** (error 2) while nsiproxy is `Start=3` | ok after `Start=2` |
| `suspend_context` | 10000 × SuspendThread/GetThreadContext of a busy thread; `Rsp` must be inside its stack | **FAIL**: 7-12 outside (emulator stack) with `ma-box64-host` | ok (0, 3 runs) with `el-box64-host` (0033) |

All tests together take about 3.5 s on the Mac. With 0033: `0 failure(s)`.

- **Vectored continue handlers:** Wine's ntdll stores them (`exception.c`) but never calls them, on
  every architecture. That is a general Wine gap, not an ARM64EC one; Windows calls them after a handler
  returns `EXCEPTION_CONTINUE_EXECUTION`. Nothing in this Steam run needed them.
- **`exceptions-arm64ec.exe` crashes** in the C++ runtime: `ldr x9, [x18, #0x58]` with x18 = 0. The host
  branch (`winios/prefix-host`) no longer keeps the TEB in x18, and llvm-mingw's static ARM64EC C++ runtime reads
  TLS through x18. So the reference build is not usable on this host Wine. (On the phone, patch 0006
  emulates x18 TEB reads; not tried.)

## 6. Open items

- **The web helper still restarts every 30 to 80 s** (`logs/fix2.log`, `logs/fix3.log`; 0033 in place):
  - `EXCEPTION_BREAKPOINT` (`int3; ud2`, Chromium's `IMMEDIATE_CRASH` after a failed `CHECK`, no
    message in an official build) at `libcef+02e28c00` (×3), `+02e2e12f` (×2; also seen once before
    0033), `+02ed8af4` and `+06d9efab`.
  - The `02e28c00` check is a `std::map` lookup by address followed by `CHECK(offset < size)`: an
    address is not inside the region the map says contains it (an allocator or code-range table).
  - Once, a write AV at `libcef+032f6544`, address `0x3d2700000070`: V8 cage base + 0x70, a null-like
    compressed pointer.

  All of these point at wrong results from translated code, or at memory and protection queries that
  differ from Windows (4 KB guest pages on 16 KB host pages, patch 0004), not at the exception path.
  One run with `BOX64_DYNAREC_STRONGMEM=1 BOX64_DYNAREC_FASTROUND=0 BOX64_DYNAREC_SAFEFLAGS=2
  BOX64_DYNAREC_FASTNAN=0` (`logs/safe1.log`, 200 s) still had restarts:
  - 4 web helper starts (7 without the options);
  - 1 `CHECK` at `+02e2e12f`;
  - write AVs in V8 at `libcef+032f62e1` and `+0334a310`;
  - login painted at +9.2 s.

  It was not checked that box64ec picked up the options. So the restarts are not explained by memory
  ordering or flags alone; inconclusive.

  Next steps:
  1. Run with Box64's safety options (`BOX64_DYNAREC_STRONGMEM`, `BOX64_DYNAREC_FASTROUND=0`,
     `BOX64_DYNAREC_SAFEFLAGS`) and see whether the restarts stop.
  2. If they do, bisect by option.
  3. Get the call stack of `02e28c00` with the `windows.ui`-style `RtlCaptureStackBackTrace`
     diagnostic (here: a vectored handler for `0x80000003` in a test DLL, or `+seh` plus Wine's unwind
     of the context) and look at what the map holds.
- `ntdll+0x682e8` access violations (address 0x41, RSP close to the top of a fresh thread stack, one
  per web helper start, in the web helper). `+0x682e8` is `RtlUserThreadStart`+8, so this is most
  likely a thread started at a bogus x64 address, or reported with a bogus context. Handled (the
  process lives on), cause not identified.
- The page now paints through SwiftShader running as x64 code under box64ec. That is CPU-heavy, and V8 is
  also translated. With 0033 the first paint takes 9 s on an M-series Mac; expect the phone to be
  slower and measure it there.
- CrossOver-style per-process rules (`steamwebhelper.exe` flags, `vulkan-1` override) are still done
  by the prefix (wrapper, AppDefaults). `docs/m5/steam.md` option 4 needs them as a Wine rule.

## 7. Reproduce (Mac only)

```sh
cd build/el-steam
# crash 2 (no fonts):
WB=$PWD/../ma-wine-host scripts/run.sh $PWD/logs/x.log 90 '+seh,+process'    # c00000fd in the log
# fixed (prefix already has the vulkan-1 AppDefaults override and nsiproxy Start=2):
WB=$PWD/../el-wine-host scripts/run.sh $PWD/logs/y.log 110 -all &
sleep 60; swift scripts/winlist.swift                                          # "Sign in to Steam 700 440"
screencapture -x -o -l <window id> shot.png
# the prefix's system32/box64ec.dll is now build/el-box64-host (0033); for the old behaviour copy
# build/ma-box64-host/arm64ec/box64ec.dll there
# test program:
tests/pe-exceptions/build.sh
cp tests/pe-exceptions/build/exceptions-x86_64.exe build/el-steam/prefix-ec/drive_c/eltest/
WINEPREFIX=$PWD/prefix-ec HOME=$PWD/home-ec ../el-wine-host/wine 'C:\eltest\exceptions-x86_64.exe'
# FreeType for another host build (on an APFS clone):
scripts/freetype-host.sh ../<clone>
```

`scripts/run.sh <log> <seconds> [WINEDEBUG]` starts `steam.exe -noverifyfiles` in this prefix (extra
overrides via `OVR=`), waits, then runs `wineserver -k`. Do not log in.

## 8. Phone test notes (not run, phone unavailable)

- **Box64 0033 matters on the phone too.** The emulator-stack windows are in box64ec itself, and
  `suspend_context` reproduces the bug without Steam. Stage `build/el-box64-ios/arm64ec/box64ec.dll`
  (patches 0001-0033) and run `exceptions-x86_64.exe suspend_context`. Expected: `0 with Rsp
  outside the stack`; with a pre-0033 box64ec, a few per 10000. Any program with a sampling
  profiler, a crash reporter that walks other threads, or a GC that scans thread stacks (.NET!) is
  affected.
- Crash 2 should not occur: `wine-ios` has FreeType (static) and the staged fonts. Check first with
  `exceptions-x86_64.exe system_fonts` (expected: all 5 "found", GDI heights > 0) and run the whole
  program (expected: everything ok except the continue-handler line).
- `tcp_owner` will fail on the phone exactly as on the Mac (template `nsiproxy` Start=3; with no child
  processes there is no `winedevice.exe` for nsiproxy at all). Steam's WebUI transport will reject the
  web helper ("Unexpected Transport Error") until nsiproxy runs. That needs multi-process approach A, or
  nsiproxy loaded in-process.
- Vulkan on the phone is MoltenVK through Wine's builtin `vulkan-1`. ANGLE will see a real Vulkan 1.2+
  device, and `VK_ICD_FILENAMES` (how Chromium selects SwiftShader) is ignored by winevulkan. Either
  ANGLE runs on MoltenVK (possibly fine, possibly not), or the AppDefaults `vulkan-1=native` override is
  used as on the Mac (SwiftShader as x64 code: slow, and it needs JIT).

## 9. Ideas (proposed for docs/IDEAS.md, not added there)

- Configure all host Wine builds `--with-freetype` (Homebrew). Without fonts, host results for any GUI
  program differ from the phone. Chromium/CEF apps (Steam, Electron, Discord, …) can't even start.
- Let the prefix template's `nsiproxy` return to `Start=2` once multi-process works (M5). It is needed for
  `GetAdaptersAddresses`, `GetExtendedTcpTable` and `GetIfTable`, which Chromium, Steam and game
  launchers use.
- Implement vectored continue handlers in Wine's `dispatch_exception` (all architectures). Small, and
  upstreamable.
- Add `tests/pe-exceptions` to the phone test list; it runs in about 3.5 s on the Mac.
- Audit every place box64ec clears `InSimulation` (exception and suspend paths) for the rule "never
  0 while SP is on the emulator stack". An assertion would help: a debug build could check
  `Box64EC_IsEmulatorStackAddress(sp)` whenever it clears the flag.

## 10. Directories (all this agent's own)

| What | Where |
|---|---|
| Steam prefix, scripts, logs, screenshots | `build/el-steam` (`prefix-ec`, `home-ec`, `scripts/run.sh`, `scripts/freetype-host.sh`, `scripts/winlist.swift`, `logs/`, `shots/`) |
| Host Wine with FreeType | `build/el-wine-host` (clone of `ma-wine-host`; win32u/dwrite FreeType; fonts) |
| Host Wine source | `build/el-host-src`, branch `winios/el-host` (= `winios/prefix-host`), 0028 applied uncommitted |
| iOS-side Wine worktree | `build/el-wine-src`, branch `winios/el` = `winios/apps` + 0027 + 0028 (via `git am`), no further change |
| Box64 source | `build/el-box64-src`, branch `winios/el-exception` = `winios/jit-split` + 0011-0014 (`git am`) + the 0033 commit. 0021-0023 don't `git am` onto it, and 0031-0032 fail on whitespace context; neither touches the two files, and the build script's `patch` applies the full series |
| box64ec for the host | `build/el-box64-host/arm64ec/box64ec.dll` (APFS clone of `ma-box64-host`, cmake paths rewritten, `ninja` with llvm-mingw on `PATH`), also copied into `el-steam/prefix-ec/.../system32` |
| box64ec for the phone | `build/el-box64-ios/arm64ec/box64ec.dll` (`BOX64_OUT=build/el-box64-ios scripts/build-box64-ios.sh arm64ec`, 0001-0033), not staged |
| Test program | `tests/pe-exceptions` (`exceptions.cpp`, `build.sh`) |

Note: the first `ninja` in the `el-box64-host` clone (before all paths were rewritten) made cmake
regenerate `build/ma-box64-host/arm64ec/build.ninja` (new timestamp, same content, still its own
paths). Nothing else of another agent's directories was written.

## 11. Restarts (round 2), 01:43-02:20

Setup as in section 4a: fonts, the Vulkan override, nsiproxy, box64ec with 0033, `+pid,+seh,+process`,
200 s per run (fix2 150 s). "Starts" counts `steamwebhelper_real.exe` starts, so restarts = starts − 1.
Per-process Box64 options: `build/el-steam/webwrap/webwrap-env.c`, installed as `steamwebhelper.exe`
(the original wrapper is saved as `webwrap/steamwebhelper-orig.exe`). It is the scout's wrapper plus
`webwrap_env.txt`: `NAME=VALUE` lines, set only in the real web helper's environment.

**Which crash comes first:** every web helper dies of exactly **one** event, and it is always on the
same thread: the one that creates the browser windows and reads `STEAMDISABLEBACKGROUNDTHROTTLING`.
In single-process mode that is the renderer main thread, which runs V8 and Blink. No other exception
comes before it (dynarec runs). The event is one of:
- a failed `CHECK` (`int3; ud2`) at `libcef+02e28c00`, `+02e2e12f`, `+02ed8af4` or `+06d9efab`. The
  `02e28c00` check is a `std::map` lookup by address followed by `CHECK(offset < size)`;
- a V8 heap access through a garbage compressed pointer:
  - writes at `cage+0x70` and `cage+0x731` (read-only roots space);
  - reads at `cage+0x1d37f14`;
  - code at `libcef+032f6544`, `+032f62e1`, `+0334a310`, `+032f6ab8`, `+033e7ad2`;
  - `r14` = cage base; the values 0x69 and 0x725 are read-only roots where a heap object was expected.

Which one appears varies from run to run. The `CHECK`s and the V8 faults look like two symptoms of
one heap corruption.

| Run | web helper Box64 options | starts in 200 s | crashes | log |
|---|---|---|---|---|
| fix3 | none (dynarec) | 7 | 6 `CHECK` | `logs/fix3.log` |
| safe1 | `STRONGMEM=1 FASTROUND=0 SAFEFLAGS=2 FASTNAN=0` (env, **all** processes) | 4 | 1 `CHECK`, 2 V8 | `logs/safe1.log` |
| interp1 | `.box64rc` `[steamwebhelper_real.exe] BOX64_DYNAREC=0` | 3 | 0 `CHECK`, 2 handled faults in JIT code | `logs/interp1.log` |
| **interp2** | **`BOX64_DYNAREC=0`** (wrapper env) | **1 (no restart)** | **none**; login painted at +58 s | `logs/interp2-excerpt.log` |
| callret0 | `BOX64_DYNAREC_CALLRET=0` | 7 | 3 `CHECK`, 3 V8 | `logs/callret0.log` |
| strong3 | `BOX64_DYNAREC_STRONGMEM=3` | 5 | 1 `CHECK`, 1 V8, 2 faults in JIT code | `logs/strong3.log` |
| **interp3** (repeat of interp2) | `BOX64_DYNAREC=0` (wrapper env) | **3** | 2 unhandled **null reads**: `kernel32+0x551cc`, and `ntdll+0xd2d54` in `RtlTryAcquireSRWLockExclusive` (lock pointer 0); login not painted in 200 s | `logs/interp3-excerpt.log` |

- **`.box64rc` does not work for this:** box64ec reads `%USERPROFILE%\.box64rc`, and the
  `[steamwebhelper_real.exe]` section is applied (its `BOX64_LOG=1` shows up). But `BOX64_DYNAREC=0`
  from the rc file has no effect. Checked with `exceptions-x86_64.exe spin` (new, a CPU-bound loop):
  72 ms with the rc section, 72 ms without, 2.8 s with the environment variable. So interp1 actually
  ran the dynarec. The per-process wrapper is the working way.
- **Interpreter for the web helper only: inconclusive.**
  - interp2: no restart, no crash, login painted at +58 s.
  - interp3, the same setup: 2 crashes of a **different** kind (null pointers in Wine code: an SRW
    lock pointer, and `kernel32+0x551cc`).

  So the interpreter does not make the web helper stable. The V8 `CHECK` / garbage-pointer crashes
  are dynarec-only so far, but both modes corrupt data. The common suspect is something both modes
  share, not one dynarec translation:
  - **misaligned `lock` operations crossing 16 bytes**, which Box64 still does not make atomic in
    either mode (`docs/m5/misaligned-atomics.md` section 5, "Not fixed in Box64"). Chromium and V8
    use atomics everywhere, and the web helper runs about 70 threads;
  - box64ec state shared between threads.
- `CALLRET=0` (7 starts) and `STRONGMEM=3` (5 starts) change nothing: neither the return-address
  shortcut nor memory ordering explains it.
- **Many handled faults in `RtlIsEcCode` during `RtlWalkFrameChain`** (interp3: 195, at
  `ntdll+0xcc86c`, reading `0x201137d6b0000`). Wine's ARM64EC `RtlIsEcCode` indexes the EC bitmap
  with a garbage frame address without a range check. They are handled (the stack walk guards
  them), but each one is a full exception round trip. A range check in `RtlIsEcCode` (address
  < 128 TB) would remove them: a small Wine patch, not done.
- `CALLRET=0` changes nothing (7 starts).
- **Thread-start fault at `ntdll+0x682e8`: explained, harmless.** `+0x682e8` is ARM64EC
  `RtlUserThreadStart`, and the thread's start argument is `ntdll+0x68320` = `DbgUiRemoteBreakin`. It
  is the break-in thread that `winedbg --auto` creates after an unhandled crash. Counts: run4 3 faults
  / 3 debugger starts, pid1 1/1, fix1 1/1; after 0033 (no unhandled crashes) 0. The break-in thread
  itself faults reading 0x41 (a Wine ARM64EC detail of remote break-in threads, not Steam's problem).

Next steps:
1. Log misaligned `lock` operations crossing 16 bytes in the web helper (a counter in the
   `MARK3`-style misaligned branches, `docs/m5/misaligned-atomics.md` section 9 idea 1). If there are
   any, implement the shared crossing-16 CAS from that idea first.
2. Then bisect the dynarec with options that change translation more than
   CALLRET/STRONGMEM: `BOX64_DYNAREC_BIGBLOCK=0`, `BOX64_DYNAREC_NATIVEFLAGS=0`,
   `BOX64_DYNAREC_FORWARD=0`, `BOX64_DYNAREC_X87DOUBLE=1`, `BOX64_DYNAREC_DF=0`.
3. Then narrow by address: `BOX64_NODYNAREC=<start>-<end>` for V8's builtins (embedded blob in
   `libcef .text`) versus JIT code (outside modules).
4. The WiniOS-only fast native-call paths (patches 0011-0014) can't be switched off by an option, so
   a box64ec build with them disabled (always `arm64_ec_native_exit_direct`) is the other half of the
   bisection.

State left behind:
- `el-steam/prefix-ec` has `webwrap-env.exe` installed as `steamwebhelper.exe`, with an empty
  `webwrap_env.txt` (comment only), so the default is the dynarec;
- no `.box64rc`;
- box64ec with 0033 in `system32`.

`tests/pe-exceptions` gained a `spin` test after the first commit: a CPU-bound loop, used to tell
the interpreter from the dynarec; it is not a check.

The interpreter runs wrote about 1 GB of log each (box64ec output). Only excerpts are kept
(`logs/interp2-excerpt.log`, `logs/interp3-excerpt.log`: exceptions, process starts, unhandled
faults). Don't set `BOX64_LOG` for interpreter runs while disk space is low.

## 12. Restarts: cause found and fixed (Steam-Web-Helper), 2026-12-22 13:00-14:00

Mac only (host Wine, Steam not logged in). Same setup and counting as section 11, 200 s per run.

### Verdict

The V8 `CHECK`s and garbage pointers are **changed guest code that kept running from old translations**
(stale dynarec blocks). V8 rewrites, moves and reuses JIT code pages all the time. Two causes:

1. **box64ec used 4 KB host pages on the Mac** (`patches/box64/0050`). It takes the size from
   `__wine_winios_host_page_size()` and fell back to 4096. The iOS Wine exports it (16384); **no host
   Wine does**. Wine gives a 16 KB host page the union of its four 4 KB protections, so with one writable
   neighbour a "write-protected" code page stayed writable: no fault, blocks not dropped. This part
   existed only on our Mac setup.
2. **A bug in the 16 KB mode itself** (`patches/box64/0051`), so by the code **on the phone too** (not run there). A block that was
   valid but marked for a test was linked as clean although `protectDB` had just found that its page
   can't be write-protected any more, and the block does not check itself (no `autocrc`). After that
   nothing noticed a change.

### Evidence

- `--js-flags=--jitless` (V8 without JIT code): no crash in 2 runs, with the old box64ec.
- The `CHECK`s at `+02e2e12f`, `+02e2e13c`, `+02e2e0fa` are in V8's deoptimizer (the return address is not
  in optimized code), `+02e28c00` is an address-to-allocation lookup in V8's JIT page table: both fit an
  old deopt exit running at an address that now holds other code. There are no symbols: these names come
  from reading the disassembly.
- A diagnostic box64ec that compares linked blocks with a copy of their x64 bytes logged 317 stale-block
  reports in one 200 s run (`det1`), 4 KB pages. All were in a 16 KB page with at least one writable
  4 KB guest page. With 16 KB pages: 2 left, both with the history "protected, store, tested, page not
  protectable, linked anyway" (cause 2). With 0051: none in 200 s (`det4`).
- `tests/pe-smc` (new) reproduces both without Steam, deterministically (below).

### Steam runs

"Starts" = `steamwebhelper_real.exe` starts, so crashes = starts - 1. All except the section 11 row with Wine 0042/0043.

| Build | Mode | Starts per run | Crashes per run |
|---|---|---|---|
| section 11, 0001-0033 | dynarec | 7 | 6 |
| 0001-0034 (`a-dyn1..3`) | dynarec | 4, 3, 4 | 3, 2, 3 |
| 0001-0041 (`b-dyn1..2`) | dynarec | 7, 4 | 6, 3 |
| 16 KB pages, without 0051 (`a-16k1`, `b-16k1..2`, `det16k`, `det3`, `c-dyn1..2`) | dynarec | 1, 1, 4, 1, 1, 1, 3 | 0, 0, 3, 0, 0, 0, 2 |
| **+ 0050 + 0051 + Wine 0070** (`e-dyn1..5`) | dynarec | **1, 1, 1, 1, 1** | **0** |
| the same, detector build (`det4`) | dynarec | 1 | 0 |
| the same, 600 s (`e-long`) | dynarec | **1** | **0** |
| 0001-0034 (`a-int1..2`) | interpreter | 1, 2 | 0, 1 |
| 0001-0041 + 0050 + Wine 0070 (`c-int1..2`) | interpreter | 1, 1 | 0, 0 |

Login window painted after 10.4 to 12.1 s in `e-dyn1..5` (10.0 to 11.9 s in `a-dyn1..3`), 71 and 73 s in the
interpreter.

`b-16k2` and `c-dyn2` show that 0050 alone is not enough. (ntdll was relinked in the same Wine build 27 s
before the end of `b-16k2`, after its last crash.) The interpreter runs did not have 0051, which only
changes dynarec code. `b-dyn1..2` ran on `sw-wine-diag`.
Up to three runs were going at the same time, on a machine that other
agents were using as well.

Ruled out, one factor at a time, 0001-0034 or 0001-0041, 4 KB pages:

| Changed | starts | Meaning |
|---|---|---|
| misaligned `lock` operations (0034 + Wine 0043) | 4, 3, 4 | fixed for real, but not the cause |
| `SuspendThread` always fails (diagnostic kernelbase) | 5, 3 | not the sampling profiler or suspension |
| 0040 + 0041 | 7, 4 | same |
| V8 `--single-threaded` | 6 | not a race between V8 threads |
| `BOX64_DYNAREC_DIRTY=1`, `=2` | 3, 5 | |
| `BOX64_DYNAREC_NOHOTPAGE=1` | 6 | |
| `BOX64_DYNAREC_CALLRET=0` | 2 | still the same `CHECK` |

Not run, no longer needed: `BIGBLOCK`, `NATIVEFLAGS`, `FORWARD`, `X87DOUBLE`, `DF`, address ranges, a build
without the fast paths 0011-0014.

The ntdll export of 0043 is really used: `atomics-x86_64.exe mixed` (x86 and Wine code on one variable)
passes 18 of 18 on the new Wine and fails 2 with the same box64ec on `el-wine-host`, which lacks it.

### Interpreter

`a-int2` crashed once, 1.6 s after the start (`RtlTryAcquireSRWLockExclusive` area, as interp3). The
interpreter has no translations, so that is something else. Suspension at an ARM64EC address
(`docs/m5/suspend-context.md`, fixed by 0040) fits, but was not proven for this crash. No crash in 2 runs with 0040.

### `tests/pe-smc`

x64 functions changed with plain stores after they were translated; checks that the new code runs.

| Test | 0001-0041 | + 0050 | + 0051 |
|---|---|---|---|
| `neighbours_rwx` | **897 of 1200 stale** | 0 | 0 |
| `neighbours_data` | **299 of 300** | 0 | 0 |
| `all_pages_code` | 0 | 0 | 0 |
| `revalidated` | **300 of 600** | **300 of 600** | 0 |
| `crossing` | **299 of 300** | 0 | 0 |
| `write_xor_exec` | 0 | 0 | 0 |
| `recommit` | 0 | 0 | 0 |
| `other_thread` | **299 of 300** | 0 | 0 |

The interpreter passes all of them. Regressions with 0050 + 0051, dynarec and interpreter: `pe-atomics`
328 of 328; `pe-exceptions` everything ok except `tcp_owner` (nsiproxy off in the template, as before).

### Wine `patches/wine/apps/0070`: range check in `RtlIsEcCode`

Addresses of 2^47 and above return FALSE. Tested with a small program: `RtlIsEcCode(0x201137d6b0000)`
killed the process before, returns 0 after, no fault. The Steam logs here are filtered and don't show
these faults before or after, so the effect on Steam was not measured.

### Consequences

- **Older Mac results with changing code** (.NET, V8, any JIT) ran with 4 KB pages: a crash there may be
  cause 1, and the phone's 16 KB code path was not tested by them. `BOX64_HOST_PAGESIZE=16384` gives an
  older box64ec the right mode.
- 0051 is worth a phone test for .NET and Mono games as well.

### Phone test (2026-12-22, passed)

With 0001-0051 and Wine 0070: `smc-x86_64.exe` 8 of 8 with the dynarec and without JIT. `perf-x86_64` is not
slower (geometric mean 103 % with JIT, native `memcpy_1M` 104 %), 0 mismatches. The build before 0051 was
not run with this test on the phone, so that the phone had the bug is still only read from the code.

### Open

- Steam itself has not run on the phone. On the Mac it was only tested up to the login window, 200 s per run.
- Linux Box64 with 16 KB pages has the same code (`signals.c`, `dynablock.c`): worth reporting upstream.

### Directories

`build/sw-steam` (`scripts/run.sh`, `count.py`, `logs/`), `sw-wine-host` + `sw-host-src` (lo-wine-host +
FreeType + 0070), `sw-wine-diag` + `sw-diag-src` (suspend switch), `sw-box64-a` (0001-0034), `-b` (+ 0040,
0041), `-c` (+ 0050), `-e` (+ 0051), `-d` (stale-block detector), `sw-box64-ios`, `sw-prefix0`.
