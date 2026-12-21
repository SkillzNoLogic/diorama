# M4: 32-bit Windows programs (WoW64-32bit)

Status file of the WoW64-32bit workstream. Kept current after every finished step; the newest
state is in §0. Started 2026-12-21 (first session 17:58-18:20, second session from 18:22).

## Phone result (main session, 2026-12-21 19:40)

`hello32: PASS (0 failed)` on the iPhone without JIT, after adding `wow64.dll` and `wow64win.dll`
to the staging (see the commands in section 5). Details and the two open points (KUSER reads 0,
low allocations tried first): `docs/m4/device-results.md`.

## 0. State right now (checkpoint 6, 2026-12-21 19:30, second session)

**A 32-bit x86 console program runs on the Mac test bed (an arm64 process with the same 4 GB
page zero as the phone), with all of its memory in a 4 GB window at 0x70_0000_0000 and
wowbox64's interpreter adding the base** (2026-12-21 19:01, §4): `hello32: PASS (0 failed)`,
exit code 0 (prints, KUSER_SHARED_DATA, VirtualAlloc, a second thread, a file round trip).
**Phone runs so far (main session, §5.1): two, both stopped early, both causes found and fixed.**
Run 1: `failed to map the shared user data: c0000018` (my KUSER block, fixed `9daf77b`).
Run 2: the window reserves, KUSER maps, hello32.exe is mapped in the window at
0x7000400000, then `try_map_free_area ... range 0x110000-0x114000` and an assert in
`build_wow64_parameters`: iOS's own code flagged every allocation of a non-ARM64EC process as
native code, and my `map_view()` rebase skipped native code (fixed `56f420d`). `map_view()`
now also asserts with a clear ERR whenever a window process still asks for memory below 4 GB,
on the Mac and the phone; a negative test on the Mac shows it firing. `winios/wow64` is
rebased onto `winios/apps` `3be16cf` (patches 0022-0025, sound) and `build/wine-ios-wow64`
is rebuilt from it (19:24). Re-test commands: §5.2.

| Item | State | Verified how |
|---|---|---|
| iOS Wine with the i386 PE side, `build/wine-ios-wow64` | **builds** (finished 18:47, "ok: build in …", 0 errors). 764 i386 modules, 190 MB stripped (522 MB with debug info); build dir 4.5 GB | `driver.log`, `build.log`; sizes §2.1 |
| Mac host Wine with the i386 side, `build/wine-host-wow64` | **builds and runs** (64-bit `hello-aarch64.exe` prints) | §4 |
| M0: unmodified 32-bit start on the Mac | **fails as predicted**: `map_fixed_area out of memory for 0xd10000-0xd23000`, `mmap() error Cannot allocate memory, range 0x10000-0x24000`, `wine: failed to start …hello32.exe: c0000017` | run, log `build/wine-host-wow64/m0-trace.log` |
| W1-W3 on the Mac (window + rebasing in ntdll, wow64, wowbox64 interpreter) | **hello32.exe passes**: `hello32: PASS (0 failed)`, exit 0 | run, log `build/wine-host-wow64/w1-run12.log` (§4) |
| `wowbox64.dll` for WiniOS (interpreter only, guest window) | `build/box64-ios-wow64/wow64/wowbox64.dll`, 2.5 MB: **runs on the Mac** (it is an aarch64 PE DLL, the same file the phone would load); on iOS compiled only. The interpreter reaches all guest memory through `G2H()` (§3.5 W3) | `llvm-objdump`: 0 x18 operands, 17 `mrs …, TPIDRRO_EL0`, SectionAlignment 0x4000, imports ntdll + wow64 only, exports the 16 `BTCpu*` / `__wine_get_unix_opcode` entry points |
| `wowbox64.dll` stock (upstream config, comparison) | compiled: `build/box64-ios-wow64/wow64-stock/wowbox64.dll`, 16 MB | 27 x18 operands |
| iOS port of W1-W3 (`vendor/wine-wow64` `07d3962..e7191ad`, ntdll.so + wow64.dll rebuilt in `build/wine-ios-wow64`) | **compiled only** | build log; device test in §5 |
| `tests/pe-hello32/hello32.exe` | **compiled and run on the Mac** (i686 llvm-mingw) | `tests/pe-hello32/build.sh` checks: I386, PE32, image base 0x400000 |
| Page zero: kernel source + Mac measurement | **done** (§1) | XNU source read; Mac test program (§1.2) |
| Guest-base design + estimate | **written** (§3) | counts from the code, commands in §3.6 |
| Celeste 32/64-bit question | **answered** (§6) | PE headers of the files read; Everest source read |

### Branches and commits

| Repository / worktree | Branch | Commits of mine |
|---|---|---|
| `vendor/wine-wow64` (Wine, iOS) | `winios/wow64`, **rebased onto `winios/apps` `3be16cf`** (patches/wine/apps up to 0025: .NET, Vulkan/Direct3D, input, sound) | `5e57489` window, `78b8d73` wow64 rebasing, `7099bfa` console fixes, `26d2bc4` thread start, `9ccf8a5` iOS specifics (window reserved before KUSER, which it contains at 0x70_7ffe_0000; native-code images kept out; 64-bit processes give it back), `9daf77b` phone fix 1 (KUSER page not blocked; guest blocked areas in the window), `56f420d` phone fix 2 (guest allocations not native code; missed-path assert; DOS memory). Built 19:24 (`build/wine-ios-wow64`, with Vulkan and the sound driver); not yet on the phone with `56f420d` |
| `vendor/wine-wow64-host` (Wine, Mac test bed) | `winios/wow64-host` (from `winios/prefix-host` `123aaf7`) | `1adfdf2` ntdll: wow64 window (`WINE_WOW64_WINDOW=<hex>`, off by default, W1); `c0d7a48` wow64: rebase guest pointers (`get_ptr`, `ULongToPtr`, W2); `893b50e` fixes from the first runs; `5a70233` thread start; `a76ae2f` 64-bit processes give the window back; `9050947` KUSER at the iOS address 0x70_7ffe_0000 (inside the window, as on the phone) + guest blocked areas; `10a9c42` missed-path assert + DOS memory. **Run: hello32 passes** (last run after `10a9c42`, `w1-run15.log`; 64-bit hello unaffected); negative test of the assert: `w1-negative.log` |
| `build/box64-ios-wow64/src` (Box64 worktree of `vendor/box64`) | `winios/wow64` (from `winios/jit-split` `c914a08` = pinned upstream + `patches/box64/0001-0010`) | `1d67318` WiniOS build (TEB through TPIDRRO_EL0, 16 KB sections, interpreter only); `8d6fdf2` 32-bit guest memory in a window (`BOX64_GUEST_BASE`); `20791ac` stock build fix; `fec557b` FS base on Wine + guest exceptions from the interpreter. **Run on the Mac (hello32 passes)**; the same DLL is the iOS build (aarch64 PE, no Mac-specific code) |

### Files changed in the main repository

| File | Shared? | Change |
|---|---|---|
| `scripts/build-wine-ios.sh` | yes (build script) | first session: `--enable-archs` reads `WINE_ARCHS` (default `aarch64,arm64ec`) + 3 comment lines. Already committed with the hand-over |
| `scripts/build-wine-host-wow64.sh` | no (new) | Mac host Wine with the i386 side |
| `scripts/build-wowbox64-ios.sh` | no (new) | wowbox64.dll from the Box64 worktree (`--stock` for the upstream configuration) |
| `tests/pe-hello32/hello32.c`, `build.sh` | no (new) | 32-bit test program (prints image/stack/TEB/PEB/KUSER addresses, VirtualAlloc, thread, file round trip; exit 0 = PASS) |
| `docs/m4/wow64.md` | no (mine) | this file |

No commit, push, stash or checkout in the main repository. The app (`App/Models/PEInfo.swift`,
`App/Runtime/RunCoordinator.swift`) is unchanged and still refuses 32-bit programs (§5).

### Build commands

`WINE_SRC`/`WINE_OUT` must be absolute: `build-wine-ios.sh` changes directory before configure,
so the relative form in `docs/m4/plan.md` §4 fails ("vendor/wine-wow64/configure: No such file").

```
WINE_SRC=$PWD/vendor/wine-wow64 WINE_OUT=$PWD/build/wine-ios-wow64 \
  WINE_ARCHS=i386,aarch64,arm64ec scripts/build-wine-ios.sh -j4
scripts/build-wine-host-wow64.sh -j4
git -C vendor/box64 worktree add "$PWD/build/box64-ios-wow64/src" -b winios/wow64 winios/jit-split  # once
scripts/build-wowbox64-ios.sh             # WiniOS build -> build/box64-ios-wow64/wow64/
scripts/build-wowbox64-ios.sh --stock     # upstream configuration -> wow64-stock/
tests/pe-hello32/build.sh
```

## 1. The 4 GB page zero

### 1.1 What the kernel source says

Source: XNU `bsd/kern/mach_loader.c`, branch `main` of
<https://github.com/apple-oss-distributions/xnu> (newest tag at the time of reading:
`xnu-12377.121.6`), read on 2026-12-21.

- `load_machfile()`, under `#if __arm64__`:
  ```c
  if (enforce_hard_pagezero && result->is_64bit_addr && (header->cputype == CPU_TYPE_ARM64)) {
      /* 64 bit ARM binary must have "hard page zero" of 4GB to cover the lower 32 bit address space */
      if (vm_map_has_hard_pagezero(map, 0x100000000) == FALSE) {
          imgp->ip_free_map = map;
          return LOAD_BADMACHO;
      }
  }
  ```
  `enforce_hard_pagezero` starts as `TRUE` and is only cleared under `#if __x86_64__` for
  32-bit binaries. So an arm64 main executable is refused at exec unless the map's minimum
  offset is at least 4 GB.
- `load_segment()`: a segment at address 0 with no file content and no access is the page
  zero; the loader calls `vm_map_raise_min_offset(map, end)` for it ("User-space should never
  be able to access that memory, so make it completely off limits by raising the VM map's
  minimum offset").
- The check is generic arm64 code, so it applies on the Mac as well as on iOS.

### 1.2 Mac measurement (2026-12-21, this Mac, macOS arm64)

Test program `pz.c` (in the scratchpad, not kept; it is 20 lines: `mmap(MAP_FIXED)` and
`mach_vm_allocate(VM_FLAGS_FIXED)` of one 16 KB page at 0x10000, 0x400000, 0x7ffe0000,
0xfffe0000, 0x1_0000_0000, 0x70_0000_0000, then a 4 GB `PROT_NONE` reservation at
0x70_0000_0000), linked with different `-Wl,-pagezero_size,<n>`:

| `__PAGEZERO` size | Result |
|---|---|
| default (0x1_0000_0000) | runs. Every fixed mapping below 4 GB fails (`ENOMEM`, `KERN_INVALID_ADDRESS`); 0x1_0000_0000 is taken by the executable; **0x70_0000_0000 maps, and the 4 GB window reservation at 0x70_0000_0000 succeeds** |
| 0x4000, 0x10000, 0x80000000 | **killed at exec, exit status 137 (SIGKILL)**, before `main` |
| 0xfffff000 | runs (rounded up to the 16 KB page = 4 GB); mappings below 4 GB still fail |

This matches the source (§1.1), the device measurement in `docs/spikes/M1-results.md` §2 and
`docs/m2/prefix-template.md` §1 row 3. **Conclusion: no linker setting gives an arm64
process memory below 4 GB; nothing further needs measuring on the phone for this.** What the
design needs from the phone instead is that a 4 GB window at 0x70_0000_0000 can be reserved
there; that range is already known to be free and usable on iOS 27 (Wine maps
KUSER_SHARED_DATA at 0x70_7ffe_0000 on the device, `vendor/wine/include/wine/winios.h`:
"0x70_0000_0000-0x80_0000_0000 is free"), and 4 GB reservations work
(`M1-results.md` §2: 1/4/16/64 GB ok). The first device check of the window comes with the
first Wine change that reserves it (§3.5 step W1, log line given there).

## 2. What 32-bit support consists of

### 2.1 i386 PE side of Wine

`--enable-archs=i386,aarch64,arm64ec` with llvm-mingw's `i686-w64-mingw32-clang`. **The iOS
build goes through with no source change** (`build/wine-ios-wow64`, 2026-12-21 18:47). Sizes,
with `llvm-strip --strip-debug` (what staging does):

| Set | Size |
|---|---|
| all 764 i386 modules | 190 MB (522 MB unstripped) |
| console set: ntdll, kernel32, kernelbase, ucrtbase, msvcrt | 6.0 MB |
| GUI set (+ user32, gdi32, win32u, advapi32, sechost, imm32, version, uxtheme, ole32, combase, rpcrt4, coml2, comctl32) | 13.2 MB |

For comparison: the aarch64/arm64ec modules of the same build are 1.5 GB unstripped. The app
would ship a closure like today's `GUI_DLLS`, i.e. roughly +15-25 MB, not 190 MB.

The i386 DLLs are **x86 code**: in a WoW64 process every 32-bit Wine DLL above the system
call layer (32-bit ntdll, kernel32, kernelbase, user32, gdi32, msvcrt/ucrtbase, comctl32, …)
runs in the translator, exactly like the program's own code. Only `wow64.dll`,
`wow64win.dll`, `wowbox64.dll` and the 64-bit ntdll/win32u below them are native. Compare
x86-64 programs, where Wine's DLLs are ARM64EC native code. Consequences:
- **Speed without a debugger** (interpreter, `docs/perf/results.md`: about 5 % of native):
  a 32-bit program's own code *and* all of Wine's user-mode code it calls run at that speed.
  Heap, string, CRT, message dispatch and drawing code inside user32/gdi32 are all
  interpreted. Expect it to be clearly slower than the same program's x64 build under
  box64ec (where those DLLs are native). With JIT (debugger attached) the dynarec applies
  to the same code.
- **Code signing:** the i386 DLLs never execute natively, so they need neither priming nor the
  signed-code packing (`docs/m3/signed-dlls.md`); to iOS they are data. `wowbox64.dll` is
  native aarch64 code and goes into `aarch64-windows/` like box64ec, where
  `for d in wow64 wow64win; do $S --strip-debug -o $RT/aarch64-windows/$d.dll build/wine-ios-wow64/dlls/$d/aarch64-windows/$d.dll; done   # added by the main session after phone try 3
scripts/stage-signed-dll-code.sh` packs it (hence its 16 KB section alignment).

### 2.2 wow64.dll, wow64win.dll

aarch64 code, already built and staged today. The 32-to-64 system call thunks. Counts in §3.3.

### 2.3 CPU backend: wowbox64.dll

Wine 12.0-rc3 has no i386 backend for ARM64 hosts (`dlls/wow64/syscall.c`
`get_cpu_dll_name()`: reads `HKLM\Software\Microsoft\Wow64\x86` (default value), else
`xtajit.dll` on ARM64). Box64's `wine/wow64/wowbox64.c` (658 lines, plus the shared
interpreter and dynarec) implements the `BTCpu*` interface.

What the WiniOS build (`1d67318`) changes, and what it does not:

| iOS patch of box64ec (`patches/box64`) | Applies to wowbox64? | Done |
|---|---|---|
| 0002 TEB through TPIDRRO_EL0 | yes: `wine/winios/include/winnt.h` in front of the mingw headers | **yes** (0 x18 operands) |
| 0002 no x18 in the JIT | the 32-bit dynarec uses the Linux register map (guest R8 in x18, `arm64_mapping.h` `#error`s under WINIOS) and `arm64_epilog.S`/`arm64_next.S` load x18 | dynarec **left out**: interpreter only |
| 0003 dual-mapped JIT memory | the allocator code is under `#ifdef BOX64EC` in `src/os/os_wine.c` | no (no dynarec) |
| 0004 4 KB guest protections on 16 KB pages | `Box64EC_InitHostMemory` is EC-only; only matters for the dynarec's SMC detection | no (no dynarec) |
| 0005 KUSER redirection | for 32-bit code KUSER is solved by the window base instead (§3.2) | not needed |
| 0006 16 KB section alignment | yes | **yes** |
| 0007 no CTR_EL0 | in `dynarec_native.c`, dynarec only | n/a |

Other things in `wowbox64.c` that the window design must change (§3.4): `bopcode`/`unxcode`
are static data in the DLL and must be reachable by 32-bit code (it refuses to start above
4 GB: "box64cpu loaded above 4G, disabling"); syscall arguments are read with
`ULongToPtr(ctx->Esp + 4)`; Unix calls pass the guest `args` pointer straight through.

## 3. The guest-base design

### 3.1 Idea

Reserve a 4 GB window `W = [B, B + 4 GB)` above 4 GB at process start. A 32-bit guest address
`g` lives at host address `B + g`. Everything a 32-bit program can see (its image, the i386
DLLs, its stacks, heaps, TEB32/PEB32, sections it maps, KUSER_SHARED_DATA) is allocated
inside `W`. Three places must apply the base: the translator (every guest memory access and
code fetch), Wine's wow64 layer (every guest pointer the 64-bit side dereferences), and
Wine's virtual memory manager (memory for the 32-bit side comes only from `W`).

### 3.2 Choice of B: 0x70_0000_0000

- **B a multiple of 4 GB** makes `host = B | g` and, the important part, **host→guest is
  plain truncation**: `(ULONG)host == g`. Every place in Wine that hands a pointer to 32-bit
  code already truncates (`PtrToUlong`, 32-bit struct fields). So only guest→host conversions
  need work, and Wine's existing invariant ("anything given to 32-bit code is below 4 GB")
  becomes "inside W" without new code, as long as the allocator honours W.
- **B = 0x70_0000_0000 on iOS puts guest 0x7ffe0000 exactly on the KUSER_SHARED_DATA page
  Wine already maps for 64-bit code** (0x70_7ffe_0000, `include/wine/winios.h`). No second
  mapping, no redirect in the translator.
- The range 0x70_0000_0000-0x80_0000_0000 is free on iOS 27 (same header). W holds no native
  code, so the JIT's 64 GB limit does not apply (translated code lives in the JIT cache below
  64 GB, as for box64ec).
- Mac test bed: the prefix-host branch maps KUSER at 0x7_fffe_0000; the window test there
  either moves it to 0x70_7ffe_0000 too (one constant in 8 files of `winios/wow64-host`) or
  maps it twice. W at 0x70_0000_0000 itself reserves fine on the Mac (§1.2).
- Values that must not be rebased: NULL and anything below 0x10000 (atoms, `MAKEINTRESOURCE`
  ids, small integers in pointer arguments; Windows never maps the first 64 KB), and
  0xffff0000 and above (never mapped; `-1` style sentinels). So
  `g2h(g) = (g < 0x10000 || g >= 0xffff0000) ? g : B | g`.

### 3.3 Where conversions happen (counts from the code, 2026-12-21)

Counted with grep in `vendor/wine-wow64/dlls` (Wine 12.0-rc3 + WiniOS) and
`build/box64-ios-wow64/src` (commands in §3.6).

**Wine, guest→host (the direction that needs `B |`):**

| Code | Lines | `get_ptr` | `ULongToPtr`/`UlongToPtr` | Notes |
|---|---|---|---|---|
| `dlls/wow64` (ntdll thunks) | 8,769 | 542 | 35 | `get_ptr` is one inline in `wow64_private.h` |
| `dlls/wow64win` (win32u thunks, user callbacks, messages) | 8,450 | 365 | 98 | + 11 `(void *)lparam` casts and 11 other `(void *)` casts that dereference guest values without a helper |
| `dlls/ntdll/unix` | 56,363 | 51 | 23 | wow64 code paths: 13 `is_wow64()` in `virtual.c`, 42 TEB32/PEB32/`WowTebOffset` uses |
| `dlls/win32u` | 84,849 | 18 | 7 | |
| Unix libraries with `__wine_unix_call_wow64_funcs` | 203,984 (32 files) | | **6,052** | 3,360 in the generated `winevulkan/vulkan_thunks.c`, 2,002 in the generated `opengl32/unix_thunks.c`, ~690 hand-written in 30 others (ws2_32, dwrite, crypt32, secur32, the audio and display drivers, …) |

**Wine, host→guest:** `PtrToUlong` 58 (wow64), 37 (wow64win), 29 (ntdll/unix), 85 (Unix
libraries), plus implicit truncation into 32-bit struct fields. With B a multiple of 4 GB all
of these stay correct unchanged, *provided the memory is inside W*.

**Can it be centralised?** Mostly yes, because B is 4 GB aligned:
1. `get_ptr()` (907 sites) is one inline function: one edit.
2. `ULongToPtr`/`UlongToPtr` are macros from `include/basetsd.h`. In the 64-bit code that deals
   with 32-bit callers (wow64, wow64win, the `wow64_*` thunks of Unix libraries) they can be
   redefined to `g2h()`. They are also used for non-pointers (integer lParams, sizes,
   ids). Because `B | x` keeps the low 32 bits, such values still come back intact when
   passed on to 32-bit code or read with `LOWORD`/`HIWORD`/`(UINT)`; they only break where
   64-bit code uses the full 64-bit value numerically (comparisons, sizes, array indices).
   That is an audit of ~1,000 sites in wow64/wow64win and a grep-guided review of the
   generated thunks (where the generators `make_vulkan`/`make_opengl` know which fields
   are pointers, so the right fix there is in the generator, not in 5,400 lines).
3. The ~22 casts in wow64win that dereference a guest value without a helper (`(void
   *)lparam`, …) and the guest pointers that cross without conversion: **window messages**.
   `wow64_NtUserMessageCall` passes `lparam` through for every message it does not convert
   itself (`message_call_32to64` handles 57 message cases with structures); win32u then
   dereferences it for string/pointer messages (WM_SETTEXT, WM_GETTEXT, …). win32u already
   has the list of pointer messages (`message_pointer_flags`, 63 messages,
   `win32u/message.c:346`): the conversion can be one call `if (is_pointer_message(msg))
   lparam = g2h(lparam)` (+ the few with a pointer `wparam`), centrally in wow64win.
4. **Hooks and callbacks into 32-bit code** (`KiUserCallbackDispatcher`, winproc calls, hook
   procedures, APCs, exceptions): wow64/wow64win copy the parameters onto the 32-bit stack
   (`ULongToPtr(context->Esp)`, `packed_message_64to32`) and pass guest values; they need
   g2h only for the stack pointer itself (helpers again). Pointers handed *to* 32-bit code are
   truncated, which is right because the data is on the 32-bit stack inside W.
5. **COM**: in one process, COM between 32-bit components is pure 32-bit code; it never
   crosses into 64-bit code except through system calls. Nothing extra.
6. **Wine's virtual memory** (`dlls/ntdll/unix/virtual.c`): `user_space_wow_limit`,
   `limit_2g`/`limit_4g`, `get_zero_bits_limit`, `address_space_start` (0x110000 DOS area),
   the TEB block (`virtual_alloc_first_teb`: TEB64 + TEB32 + PEB + PEB32 are allocated
   together below `user_space_wow_limit`), 32-bit image mapping (`virtual_map_image`:
   `limit_high = limit_2g - 1` for 32-bit images, `image_info->base < limit_4g` checks,
   relocation decisions) and the large-address-aware split (0x7fff0000 / 0xfffe0000
   blocked areas). 38 limit/zero-bits sites in `virtual.c`. All "below N" constraints for a
   wow64 process become "inside [B, B + N)". Relocation: an image mapped at
   `B + preferred` has a host delta of B, which is 0 modulo 2^32, so the relocation is a
   no-op; the code must compare guest addresses, not refuse a "too large" delta.

**Translator (Box64), every guest memory access:**

| Access | Where | Count |
|---|---|---|
| ModRM operands (incl. FS segment base) | `GetECommon()` → `GetECommon_32()` in `src/emu/x64run_private.c`; already the KUSER hook point (`winios_usd_redirect`) | 1 function (`GetEA*` = LEA must stay unbased) |
| Code fetch | `F8`/`F16`/`F32` read through `addr` (`src/emu/modrm.h`), `addr = R_RIP` 7×, `R_RIP = …` 24× in `x64run*.c` | ~31 sites; convert at entry/exit of the decode loop and wherever `addr` becomes a guest value (calls push `addr`: 11×) |
| Stack | `Push32`/`Pop32`/`Push16` (`src/include/box64cpu_util.h`) | 3 functions |
| String ops, XLAT, moffs | `R_ESI`/`R_EDI`/`R_RSP` used as pointers in `x64run*.c` | 149 mentions, ~70 dereferences |
| Interpreter total | `src/emu/x64run*.c` | 23,118 lines |
| Dynarec | `geted()` (352 call sites in `dynarec_arm64_*.c`, 39,705 lines), plus direct stack/string emitters | every address computation gains `add xEA, xBASE, wEA, uxtw` (or uses the `[xBASE, wEA, uxtw]` addressing form when there is no displacement): about one instruction per memory access; a reserved register for B. LEA must not add it |
| wowbox64 front end | `ULongToPtr(ctx->Esp + 4)` (syscall args), `Pop32` args of Unix calls, `bopcode`/`unxcode` addresses, `RtlWow64GetCurrentCpuArea` context, exception addresses | ~10 sites in `wowbox64.c` |

x86 segments: 32-bit Windows uses flat segments; only FS has a base (TEB32, a guest address
added in `GetECommon_32`); `host = B | (uint32_t)(fs_base + ea)` keeps 32-bit wrap-around.

**Prior art.** QEMU user mode has exactly this (`guest_base`, `g2h()`/`h2g()`, TCG keeps the
base in a reserved host register; `-B` option). Box64's own 32-bit Linux mode (BOX32,
`src/include/box32.h`) centralises conversions in `from_ptr`/`to_ptr`, but they are the
identity: it maps everything below 4 GB. FEX's 32-bit mode also uses the real low 4 GB
(`vendor/fex/Source/Tools/FEXInterpreter/FEXInterpreter.cpp`: `StealMemoryRegion(0, 0x1'0000'0000)`,
stack hint `0x1'0000'0000 - FULL_STACK_SIZE` in `ELFCodeLoader.h`). No
Wine/Hangover configuration uses a guest base. So this would be new work on both sides.

### 3.4 Cost

- Interpreter: one OR per access on top of ~20 host instructions per guest instruction:
  ~1-3 %, not measurable against the interpreter's own cost.
- Dynarec: +1 instruction per memory access and one register less: estimate 5-15 % on
  memory-heavy code (QEMU's experience with a non-zero guest base is in that range).
- Wine: one OR per converted pointer: negligible.

### 3.5 Implementation plan, smallest step first: status

| Step | What | Status (2026-12-21) | Remaining effort |
|---|---|---|---|
| M0 | Mac: unmodified 32-bit start | **done**: fails with STATUS_NO_MEMORY mapping the image (§4.1) | - |
| W1 | `virtual.c`: window reserved at start (`WINE_WOW64_WINDOW=<hex>`), every request below 4 GB moved into it by `map_view()`, 32-bit images at window + base count as not relocated, DOS area and KUSER in the window, window given back by 64-bit processes; `ULongToPtr` rebased in the Unix side | **done, runs on the Mac**; ported to the iOS tree (`vendor/wine-wow64`, reserved before KUSER, native code kept out), **compiled only** for iOS | make it automatic for I386 main images instead of the environment variable: hours |
| W2 | wow64.dll: `get_ptr`/`ULongToPtr` rebased, `NtQueryVirtualMemory` limit check, `NtCreateThreadEx` start unrebased; wowbox64: bop/unix-call page in the window, syscall/Unix-call args rebased | **done, runs on the Mac**; iOS compiled only | audit of the remaining ~1,000 helper sites for non-pointer uses: days |
| W3 | wowbox64 interpreter: `G2H()` on code fetch, ModRM, moffs, string ops, stack; FS base fix; guest exceptions from the interpreter | **done: `hello32.exe` passes on the Mac** | x87/SSE/AVX paths that take pointers from registers, if any are missed: found by testing |
| W4 | `wow64win.dll`: helpers + pointer messages (`message_pointer_flags`) + the ~22 unconverted casts | not started | 1-2 weeks |
| W5 | Unix-library thunks present on iOS: ws2_32, dwrite, crypt32/secur32, winevulkan + opengl generators, audio and display drivers. The `ULongToPtr` redefinition of W1 must be repeated per Unix library (each has its own build; a shared header in `include/wine/` would do it) | not started | 1-2 weeks |
| W6 | 32-bit dynarec on iOS: register map without x18, dual-mapped JIT memory, 16 KB SMC, guest base in `geted()` and the stack/string emitters | not started | 2-4 weeks |
| W7 | App: stage `i386-windows/ntdll.dll` and the CPU DLL (as `aarch64-windows/xtajit.dll`), syswow64 in the prefix template (host wineboot with the window and the CPU DLL), `PEInfo`/`RunCoordinator` accept I386, set the window | not started (exact changes in §5) | 2-3 days |

**Honest estimate after the Mac result:** the hard question (does the window approach work
at all, with Wine's WoW64 and Box64 unchanged in structure?) is answered yes for console
programs: W1-W3 took about one afternoon instead of the two weeks estimated before, because
the conversions really are concentrated in a few helpers and in `map_view()`. What is left
is breadth, not a new idea: **GUI programs (W4) about 2 weeks, the Unix libraries a game needs
(W5) 1-2 weeks, JIT speed for 32-bit code (W6) 2-4 weeks, app integration (W7) days. About
6-9 weeks to "32-bit games run with JIT", 3-4 weeks to "32-bit GUI programs run in the
interpreter"**, plus per-program fixes. Speed without a debugger is the interpreter's
(about 5 % of native) for the program *and* for all of Wine's 32-bit DLLs (§2.1).

### 3.6 Alternatives considered

| Alternative | Verdict |
|---|---|
| Smaller `__PAGEZERO` | impossible: SIGKILL at exec (§1.2), kernel check (§1.1) |
| Lower the map minimum after exec | no interface found; `vm_map_raise_min_offset` only raises it. Not fully proven (VM code not read end to end), but all mappings below 4 GB fail in a running process (§1.2, M1) |
| Translator-only base (no Wine change) | not enough: wow64.dll and wow64win.dll dereference guest pointers natively |
| Run 32-bit x86 Windows code in a 32-bit-mode Box64 with 64-bit Wine DLLs wrapped (BOX32-style "thunk every API") | far larger: every Win32 API and structure would need wrapping; Wine's WoW64 thunk layer is exactly that work, already done at the syscall level |
| Recompile/convert the program to 64-bit | only possible for programs without native 32-bit code; for .NET IL-only programs this is a header flag (§6) |
| Second process / helper | iOS: one process, no `posix_spawn` (M1) |

Commands used for the counts (from `vendor/wine-wow64/dlls`):
```
for d in wow64 wow64win ntdll/unix win32u; do cat $d/*.c | wc -l; grep -ho 'U[Ll]ongToPtr\b' $d/*.c | wc -l; grep -ho 'PtrToUlong\b' $d/*.c | wc -l; grep -ho 'get_ptr\b' $d/*.c | wc -l; done
grep -rl __wine_unix_call_wow64_funcs . | grep '\.c$' | xargs cat | grep -o 'U[Ll]ongToPtr' | wc -l
```

## 4. Mac test bed: results

An arm64 process on the Mac has the same 4 GB page zero (§1). `build/wine-host-wow64` is the
prefix-host Wine (16 KB pages, TEB in TSD slot 6, KUSER for 64-bit code at 0x7_fffe_0000) plus
the i386 PE side, from `vendor/wine-wow64-host`.

### 4.1 M0: unmodified (no window)

`wine hello32.exe` → `err:virtual:map_fixed_area out of memory for 0xd10000-0xd23000`,
`err:virtual:try_map_free_area mmap() error Cannot allocate memory, range 0x10000-0x24000`,
`wine: failed to start L"\??\Z:\…\hello32.exe": c0000017` (STATUS_NO_MEMORY): the
32-bit main image cannot be mapped anywhere below 2 GB. `wineboot --init` in a fresh prefix
also hits it: its 32-bit `rundll32` dies with `Assertion failed: (!status), function
virtual_alloc_first_teb` (the TEB block below 2 GB). 64-bit programs are unaffected.

### 4.2 With the window (W1-W3)

Final run, 2026-12-21 19:01 (`w1-run12.log`), after the thread fix (§4.3 last row):
```
hello32: 32-bit x86 process, sizeof(void*)=4
hello32: image 00130000 stack 0028FEF8 teb 0018A000 peb 0018D000
hello32: kuser NtMajorVersion=10 tick=257586544
hello32: module Z:\Users\…\tests\pe-hello32\build\hello32.exe
hello32: VirtualAlloc 007F0000
hello32: thread exit 7 flag 32323232
hello32: file round trip 'wow64'
hello32: PASS (0 failed)
```
Earlier run, 18:59, before the thread fix:

```
hello32: 32-bit x86 process, sizeof(void*)=4
hello32: image 00E00000 stack 0025FEF8 teb 0014A000 peb 0014D000
hello32: kuser NtMajorVersion=10 tick=257506220
hello32: module Z:\Users\…\tests\pe-hello32\build\hello32.exe
hello32: VirtualAlloc 007D0000
hello32: thread exit 259 flag 00000000
hello32: file round trip 'wow64'
hello32: FAIL (1 failed)
```

What this proves: the 32-bit image, the i386 ntdll/kernelbase/kernel32/ucrtbase (guest
0x7ADF0000, 0x7A840000, …), TEB32/PEB32, stack and heap live at host 0x70_xxxx_xxxx while the
guest sees ordinary 32-bit addresses; system calls with pointer arguments (file open/write/read,
NtAllocateVirtualMemory, NtQueryVirtualMemory) and Unix calls (`wine_server_call`, debug
output) cross the wow64 layer correctly; guest KUSER reads work through the shared page at
window + 0x7ffe0000; guest exceptions from the interpreter are delivered to 32-bit SEH
(`RtlImageNtHeader(NULL)` inside `__TRY` during loader start-up recovered normally).
The second thread failed in that earlier run (exit code 259): the 64-bit loader decides
"32-bit thread" by `start address < 4 GB` (`dlls/ntdll/loader.c`, `loader_init`), and wow64
had rebased the start routine; fixed in `5a70233`. Not tried yet: GUI, the dynarec, the phone.

How it was run (prefix of its own; 64-bit processes in it run normally, the window is only
used by 32-bit processes):
```
W=$PWD/build/wine-host-wow64; export WINEPREFIX=$W/test-prefix HOME=$W/test-home WINEDLLOVERRIDES="mscoree,mshtml="
WINE_WOW64_WINDOW=7000000000 $W/wine wineboot --init; $W/server/wineserver -w
cp build/box64-ios-wow64/wow64/wowbox64.dll $WINEPREFIX/drive_c/windows/system32/xtajit.dll   # default x86 CPU DLL name on ARM64
echo disable > $WINEPREFIX/.update-timestamp
mkdir -p $WINEPREFIX/drive_c/windows/syswow64
for m in kernel32 kernelbase ucrtbase msvcrt; do vendor/llvm-mingw/bin/llvm-strip --strip-debug \
  -o $WINEPREFIX/drive_c/windows/syswow64/$m.dll $W/dlls/$m/i386-windows/$m.dll; done
WINE_WOW64_WINDOW=7000000000 WINEDEBUG=err+all,+loaddll $W/wine tests/pe-hello32/build/hello32.exe
```
Two prefix problems on the way, both because `wineboot --init` first ran without the window
or without the CPU DLL: syswow64 was never populated (its 32-bit `rundll32 … Wow64Install`
needs the x86 CPU DLL, and the registry value `Wow64\x86` does not exist before wineboot), so
the four DLLs were copied by hand. For the app, the prefix template build has to do this
properly (W7).

### 4.3 Fixes the run needed (all committed)

| Where | Fix | Commit |
|---|---|---|
| ntdll `virtual.c` | window reservation after the memory-area table exists (first try crashed in `set_mem_area_state`); KUSER block with allocation granularity (assert); window only for 32-bit main images | `893b50e` |
| ntdll Unix side | `ULongToPtr` rebased in `unix_private.h`: the wow64 Unix calls (`wow64_wine_server_call`, `wow64_wine_dbg_write`) read 32-bit pointers | `893b50e` |
| wow64 `virtual.c` | `NtQueryVirtualMemory` compared the host address with the 32-bit limit (`highest_user_address`) and returned STATUS_INVALID_PARAMETER, so the 32-bit loader saw a NULL module base | `893b50e` |
| Box64 `GetSegmentBaseEmu` | upstream only handles FS for WoA; on Wine it called the `GetSegmentBase` stub ("GetSegmentBase does not apply to Wine dlls") and lost the FS base: an **upstream bug** for any Wine WoW64 use of wowbox64 | `fec557b` |
| wowbox64 (interpreter) | a guest fault now saves the guest context (EIP = `old_ip`) and continues from the BTCpuSimulate entry context, so wow64 dispatches it to 32-bit code (upstream only does this for dynarec blocks) | `fec557b` |
| wow64 `NtCreateThreadEx` | start routine and parameter passed unrebased (guest values); the 64-bit loader runs `init_wow64` only for entries below 4 GB | `5a70233` |

## 5. Device test commands (for the main session; not run by me)

Everything below uses the `-wine-hello -wine-app=` diagnostics path of `App/WiniOSApp.swift`,
which runs any exe from a Documents folder **without the app's runnability check**, so **no
app change is needed for the first device test**. The 32-bit program loads its 32-bit DLLs
from its own folder (verified on the Mac: `build/wine-host-wow64/w1-appdir.log`, kernel32,
kernelbase and ucrtbase loaded from the program folder, PASS), so the bottle needs no
syswow64. The CPU DLL is staged under the default ARM64 name `xtajit.dll`, so no registry
value is needed. Staging is done by hand after the normal stage script (I did not change the
shared stage scripts).

### 5.1 First phone run (main session, iPhone 18 Pro, iOS 27.0.1, app from main `f1ca0ed`)

Steps of §5.2 exactly, runtime from `build/wine-ios-wow64` before the fix (signed code: 174
images including xtajit.dll), `--no-debugger`. Log `build/w64-run.log`:
```
[winios   0.070s] ntdll[2]: host hooks v4: jit_alloc yes, jit_available no now, exec limit 0x1000000000, signed code yes
wine: wow64 window at 0x7000000000-0x7100000000
[winios   0.070s] ntdll[2]: wow64 window at 0x7000000000-0x7100000000
[winios   0.070s] ntdll[2]: KUSER_SHARED_DATA at 0x707ffe0000
err:virtual:virtual_alloc_first_thread_data wine: failed to map the shared user data: c0000018
[winios   0.071s] exit() called: ...
```
What it shows: the 4 GB window at 0x70_0000_0000 **can be reserved on the phone** (first
device fact for this design). The failure was mine: `280d537` marked the KUSER granule
(0x70_7ffe_0000, inside the window) AREA_BLOCKED, and `virtual_alloc_first_thread_data()`
maps KUSER through `map_view()`, which returns STATUS_CONFLICTING_ADDRESSES for blocked
areas. Fixed in `4e166e7`: the page stays AREA_RESERVED and the KUSER view keeps other
allocations out. The Mac had not shown it because its KUSER was at 0x7_fffe_0000, outside
the window; `9050947` moves the test bed's KUSER to 0x70_7ffe_0000, and hello32 passes there.
What the Mac still does not reproduce: iOS's own early KUSER reservation block in
`virtual_init` (iOS-only code; with the window present it is skipped) and iOS's placement of
64-bit data from 0x70_0000_0000 upward (macOS Wine allocates elsewhere).

Is 0x70_0000_0000-0x71_0000_0000 free for a 64-bit+32-bit process on iOS? In 64-bit runs
Wine places signed code and data "above the exec limit" with an `mmap` hint
(`winios_map_data_area()`), and the kernel then hands out the first free range above
0x10_0000_0000, which on iOS 27 is 0x70_0000_0000 (e.g. `signed code: ntdll.dll at
0x7000550000` in `build/au-dsound.log`). Those are not fixed addresses: with the window
reserved first (in `virtual_init`, before any PE module is mapped) the kernel places them
above 0x71_0000_0000. The only fixed addresses in that range are KUSER (inside the window by
design) and the signed-code arena for relocated images, which starts at 0x78_0000_0000
(`scripts/make-signed-dll-code.py --arena-base`). The phone log confirms the reservation
succeeds at that point. Unverified until the next phone run: that nothing later insists on an
address inside the window.

Second phone run (build of `4e166e7`, same commands, no JIT; log `build/w64-run2.log`):
```
wine: wow64 window at 0x7000000000-0x7100000000
0024:trace:module:map_image_into_view_impl mapping PE file L"\\??\\C:\\app\\hello32.exe" at 0x7000400000-0x7000413000
0024:err:virtual:try_map_free_area mmap() error Cannot allocate memory, range 0x110000-0x114000, unix_prot 0x3.
0024:err:virtual:allocate_virtual_memory out of memory for allocation, base 0x0 size 00002000
Assertion failed: (!status), function build_wow64_parameters, file env.c, line 1843.
```
Shows: fix 1 works (KUSER maps), the 32-bit image goes into the window on the phone.
Cause of the stop: `allocate_virtual_memory()` on iOS sets `native = EC code || !is_arm64ec()`,
i.e. *every* allocation of an i386 process counted as native ARM64 code (VPROT_NATIVE_CODE),
and `9ccf8a5` had made `map_view()` keep native code out of the window, so the 2 GB-limited
allocation for the 32-bit process parameters was searched at 0x110000. iOS-only code, so the
Mac could not show it. Fix `56f420d`: in a window process only EC-code allocations are
native (guest memory is read by the emulator, it is never native code); `map_view()` keeps
only native *executable* views (the CPU DLL's image) out of the window.

Audit of every path a 32-bit process allocates through (`dlls/ntdll/unix/virtual.c`):

| Path | How it reaches the window |
|---|---|
| `NtAllocateVirtualMemory[Ex]` (zero_bits, `MEM_ADDRESS_REQUIREMENTS` limits from wow64, explicit base) → `allocate_virtual_memory` → `map_view` | limit or base below 4 GB rebased in `map_view`; explicit bases arrive rebased from wow64 (`get_ptr`) |
| `allocate_dos_memory` (base 1, size 0x110000) | used `map_fixed_area(0x10000)` directly: now `map_view` with a 2 GB limit when the window is on |
| TEB blocks (`virtual_alloc_first_teb`, `virtual_alloc_teb`), PEB32, thread stacks (`virtual_alloc_thread_stack`, limit from zero_bits), process parameters (`build_wow64_parameters`) | `map_view` / `NtAllocateVirtualMemory` with `user_space_wow_limit` or a zero_bits limit |
| Images (`map_image_view`: fixed base, then `limit_4g`/wow limit, then anywhere) | base or limit rebased in `map_view`; i386 images are never native code |
| Sections (`virtual_map_section`, zero_bits limit) | `map_view` |
| DOS area and blocked areas in `set_large_address_space` | rebased explicitly |
| KUSER | inside the window on iOS; second mapping at window + 0x7ffe0000 on other layouts |
| Free-area / reserved-area search, `map_fixed_area` | only reached through the above |

Safety net: after the rebase, `map_view()` ERRs `wow64 window: <range> below 4 GB was not
moved into the window` and asserts when a window process still asks for a fixed address or a
limit below 4 GB (native executable images excepted on iOS: the CPU DLL's preferred base
0x4c0000 is tried and fails normally). Negative test on the Mac (rebase disabled for limits
by a temporary change, then reverted): the first 32-bit allocation stops with
`err:virtual:map_view wow64 window: 0x7fff0000-0x80003000 below 4 GB was not moved into the
window` / `Assertion failed: (!"wow64 window: unrebased low address")`.

### 5.2 Re-test commands

Use `build/wine-ios-wow64` as rebuilt at 19:24 from `winios/wow64` `56f420d` (= `winios/apps`
`3be16cf` + the seven window commits). The app can be built from current main. A line
`failed to map the shared user data` again would mean the fix is not in the staged
ntdll.so (`strings build/wine-runtime/wine/lib/wine/aarch64-unix/ntdll.so | grep -c "wow64 window"` must be non-zero).

```sh
U=<udid>; B=<bundle id>; T=<team>
S=vendor/llvm-mingw/bin/llvm-strip; RT=build/wine-runtime/wine/lib/wine
# 1. runtime from the wow64 build (winios/wow64 = winios/apps + the window commits) + the 32-bit pieces
WINE_BUILD=build/wine-ios-wow64 scripts/stage-all.sh --x64 --apps
mkdir -p $RT/i386-windows
$S --strip-debug -o $RT/i386-windows/ntdll.dll build/wine-ios-wow64/dlls/ntdll/i386-windows/ntdll.dll
cp build/box64-ios-wow64/wow64/wowbox64.dll $RT/aarch64-windows/xtajit.dll
scripts/stage-signed-dll-code.sh          # packs xtajit.dll as signed code too (16 KB sections)
scripts/device-build.sh $U $T
# 2. the program folder: hello32.exe and the 32-bit DLLs it needs
H=build/wine-ios-wow64/hello32-app; mkdir -p $H; tests/pe-hello32/build.sh
cp tests/pe-hello32/build/hello32.exe $H/
for m in kernel32 kernelbase ucrtbase msvcrt; do $S --strip-debug -o $H/$m.dll build/wine-ios-wow64/dlls/$m/i386-windows/$m.dll; done
xcrun devicectl device copy to --device $U --domain-type appDataContainer --domain-identifier $B \
  --source $H --destination Documents/hello32
# 3. run, interpreter only (wowbox64 has no dynarec yet, so a debugger is not needed)
scripts/device-jit-test.sh $U $B --no-debugger -wine-hello -wine-fresh -wine-app=hello32 -wine-exe=hello32.exe \
  -wine-env=WINE_WOW64_WINDOW=7000000000 -wine-env=BOX64_LOG=1 -wine-timeout=180
```

Expected in the log (`Documents/wine.log` / the script's output), in this order:
```
wow64 window at 0x7000000000-0x7100000000                 (winios_log, and "wine: wow64 window at ..." on stderr)
KUSER_SHARED_DATA at 0x707ffe0000
[BOX64] wowbox64: guest base 0000007000000000, bop code at 00000070xxxxxxxx (guest 0x00xxxxxx)
hello32: 32-bit x86 process, sizeof(void*)=4
hello32: kuser NtMajorVersion=10 tick=...
hello32: thread exit 7 flag 32323232
hello32: file round trip 'wow64'
hello32: PASS (0 failed)
```
What a failure would most likely look like, and what it means:
- `wow64 window: <range> below 4 GB was not moved into the window` + assert: another
  allocation path skips the rebase; the backtrace in the crash log names it.
- `cannot reserve the wow64 window at 0x7000000000: ...`: the range is not free on this
  iOS version (Wine's own header says it is on iOS 27); try another multiple of 4 GB in
  0x70-0x7f_0000_0000 (on iOS the KUSER page is then *not* inside the window, and the
  Mac-style second KUSER mapping in `virtual_map_user_shared_data` is used).
- `can't load ...xtajit.dll: native code needs JIT`: the signed-code packing skipped the CPU
  DLL; run with the debugger instead (drop `--no-debugger`).
- `wine: could not load kernel32.dll, status c0000135`: the DLLs are not in Documents/hello32.

Regression check for 64-bit programs with this build (expected: unchanged; the window code is
inert without the environment variable): the usual set from `HANDOFF.md` step 4 after step 1
above.

**App change for real use (W7, not made; described as asked):**
- `App/Models/PEInfo.swift`, `runnability(...)`, `case .x86`: return
  `.warning("32-bit program: experimental, runs in the Box64 interpreter (slow).")` when the
  runtime has 32-bit support (a new `Runtime.has32Bit`: `wine/lib/wine/i386-windows/ntdll.dll`
  and `aarch64-windows/xtajit.dll` exist), else keep today's `.blocked`. The .NET cases
  `.x86Only`/`.prefers32Bit` the same way once Wine Mono's 32-bit side is staged (DotNet-Mono).
- `App/Runtime/RunCoordinator.swift` (or `WineSession`): `setenv("WINE_WOW64_WINDOW",
  "7000000000", 1)` before Wine starts for an I386 program (better: make it the Wine default
  for I386 main images, W1 remaining work).
- `scripts/stage-wine-runtime.sh` (shared): stage `i386-windows/` (ntdll + a 32-bit closure
  like `GUI_DLLS`) and the CPU DLL as `xtajit.dll`; the prefix template gets syswow64 from a
  host wineboot run with the i386 side and the window.

## 6. Celeste (owner's test game)

Question: is there a 64-bit way to run the Windows version?

**The copy on this Mac** (`~/Downloads/Celeste`; the path given in the task,
`~/Downloads/Celeste-SteamRIP.com/Celeste`, does not exist; read only, nothing copied), PE
headers read with a 40-line Python reader:

| File | Machine | Kind |
|---|---|---|
| `Celeste.exe` | I386, PE32 | .NET IL-only, CLR flags 0x3 = `ILONLY | 32BITREQUIRED`, runtime v4.0.30319; `Celeste.exe.config`: .NET Framework 4.5; references `Microsoft.Xna.Framework*` (XNA 4.0 build) |
| `Steamworks.NET.dll` | I386, PE32 | .NET IL-only, `32BITREQUIRED` |
| `fmod.dll`, `fmodstudio.dll`, `CSteamworks.dll`, `steam_api.dll` | I386, PE32 | native 32-bit |

So the shipped Windows build is 32-bit only: the exe forces a 32-bit CLR, XNA 4.0 is 32-bit
only, and the native FMOD and Steam libraries are 32-bit.

**64-bit ways that exist:**
1. **Everest "core" (the community mod loader, MIT licence)**: since Everest 4465 the
   installed game runs on .NET Core and FNA, and "core-branch Windows installs run as 64-bit
   instead of 32-bit processes" (Everest FAQ,
   <https://github.com/EverestAPI/Resources/wiki/FAQ>). Its installer copies 64-bit native
   libraries from `lib64-win-x64` (including a 64-bit FMOD Studio, mapped
   `fmodstudio64.dll` → `fmodstudio.dll`) and binds a 64-bit apphost
   (`MiniInstaller/LibAndDepHandling.cs`, `SetupNativeLibs()`, Everest `dev` at `95efb4a`,
   <https://github.com/EverestAPI/Everest>). Caveat: it picks x64 only when
   `Environment.Is64BitOperatingSystem`, and the install has to be done once (on a PC or the
   Mac host Wine) before the files go to the phone. Under WiniOS this is an x86-64 .NET
   (CoreCLR) program with a JIT: that is the DotNet-Mono workstream's territory plus FNA3D
   graphics (Graphics-Vulkan).
2. **The Steam `opengl` beta branch** is the FNA build of the game for Windows (SteamDB lists
   branch `opengl`, build 6458970, March 2021: <https://steamdb.info/app/504230/depots>;
   the Everest FAQ says Steam users get the FNA version through the "opengl" beta). FNA
   itself supports 64-bit (<https://fna-xna.github.io/docs/4:-FNA-and-Windows-API>), but I
   could not confirm from public sources whether that branch's `Celeste.exe` is AnyCPU or
   still `32BITREQUIRED`, or whether it ships 64-bit FMOD; the owner can check after
   downloading it (`corflags`-style check: the CLR flags, as in the table above).
3. **Vanilla XNA build as 64-bit under Wine Mono, by clearing `32BITREQUIRED`** (untested
   idea): Wine runs an IL-only PE32 exe without that flag as a 64-bit process
   (`server/mapping.c` sets `ComPlusNativeReady`, `dlls/ntdll/loader.c` `convert_to_pe64`),
   and Wine Mono 11.3.0 ships an XNA implementation on FNA with 64-bit natives
   (`vendor/wine-mono-11.3.0/lib/x86_64/FNA3D.dll`, `FAudio.dll`, GAC
   `Microsoft.Xna.Framework*`). Missing pieces: 64-bit `fmod.dll`/`fmodstudio.dll` of a
   compatible FMOD version and 64-bit Steamworks libraries (or Steam disabled). This modifies
   the game's files; Everest (1.) does the same job maintained by others.

Not used: `HANDOFF.md` asks not to use this local copy for game tests (it carries a
replaced `steam_api.dll`); for a real test the owner downloads the Windows files with their
own Steam login.

## 7. Next steps, in order

1. Main session: the re-test of §5.2 (no app change needed). Record the result in §5.1.
2. W1 remaining: turn the window on automatically for I386 main images (no environment
   variable), in both trees.
3. W4: `wow64win.dll` pointer messages and structures; a 32-bit MessageBox on the phone
   (there is no display on the Mac test bed: `build/wine-host-wow64` has no window driver).
4. W5 for the Unix libraries a game needs (ws2_32, dwrite, the audio driver, winevulkan).
5. W6: the 32-bit dynarec (the largest piece; needs the x18-free register map first).
6. W7: app integration (§5).
7. Report the `GetSegmentBaseEmu` FS bug (§4.3) upstream to Box64 (any Wine WoW64 use of
   wowbox64's interpreter path is affected).
