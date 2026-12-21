# M4: 32-bit Windows programs (WoW64-32bit)

Status file of the WoW64-32bit workstream. Kept current after every finished step; the newest
state is in §0. Started 2026-12-21.

## 0. State right now (checkpoint 1, 2026-12-21 evening)

**Nothing 32-bit runs yet. Nothing has been verified on a device or on the Mac yet.** This
checkpoint was written early in the work, on request, because the main session changes hands.

| Item | State |
|---|---|
| Reading (HANDOFF, plan, architecture, M1 results, box64ec port, translator port, build and stage scripts) | done |
| Worktree `vendor/wine-wow64`, branch `winios/wow64` (from `winios/apps` `af60c16`) | created, **no commits yet**, tree unchanged |
| Worktree `vendor/wine-wow64-host`, branch `winios/wow64-host` (from `winios/prefix-host` `123aaf7`) | created, **no commits yet**, tree unchanged. Meant as the Mac test bed (§4) |
| iOS build with the i386 PE side, `build/wine-ios-wow64` | **running** (configure passed with `--enable-archs=i386,aarch64,arm64ec`; make `-j4` in progress, log `build/wine-ios-wow64/build.log`). Result not known yet |
| `wowbox64.dll` (Box64's 32-bit CPU backend) with the iOS patches | not started. No Box64 copy or worktree of mine exists yet |
| 4 GB page zero: source research | done for XNU's loader (§1). Mac measurement and a device check are not prepared yet |
| Guest-base design | first reading of the code done (§3); not written up as a design, not estimated |
| `tests/pe-hello32/` | not created |
| Celeste 64-bit question | one web search done, **no answer yet** (§6) |

### Files changed in the main repository

| File | Shared? | Change |
|---|---|---|
| `scripts/build-wine-ios.sh` | yes (build script) | `--enable-archs` now reads `WINE_ARCHS` (default `aarch64,arm64ec`, so nothing changes for anybody else) + 3 comment lines |
| `docs/m4/wow64.md` | no (mine) | this file |

No commit, push, stash or checkout was done in the main repository.

### How the running build was started

```
WINE_SRC=$PWD/vendor/wine-wow64 WINE_OUT=$PWD/build/wine-ios-wow64 \
  WINE_ARCHS=i386,aarch64,arm64ec scripts/build-wine-ios.sh -j4
```

`WINE_SRC` and `WINE_OUT` must be **absolute** paths: the script changes into the build
directory before it calls `configure`, so the relative form shown in `docs/m4/plan.md` §4
fails with "vendor/wine-wow64/configure: No such file or directory".

### Device test commands

None yet. There is nothing to try on the phone at this checkpoint.

## 1. The 4 GB page zero: what the kernel source says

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
  `enforce_hard_pagezero` starts as `TRUE` and the only place that clears it is under
  `#if __x86_64__` for 32-bit binaries. So for a 64-bit arm64 main executable the kernel
  refuses to load the binary unless the map's minimum offset is at least 4 GB.
- `load_segment()`: a segment at address 0 with no file content and no access rights is the
  page zero; the loader calls `vm_map_raise_min_offset(map, end)` for it. The comment there:
  "User-space should never be able to access that memory, so make it completely off limits by
  raising the VM map's minimum offset."
- The check is in generic arm64 code, not under an iOS-only or macOS-only guard, so it applies
  to arm64 processes on the Mac as well.

What this establishes: linking the app with a smaller `-pagezero_size` cannot work; the kernel
rejects the executable at exec time. This agrees with the device measurement in
`docs/spikes/M1-results.md` (every fixed mapping below 4 GB fails) and with the Mac
measurement in `docs/m2/prefix-template.md` §1 row 3 ("a 16 KB PAGEZERO binary is killed").

Not checked yet: whether anything can lower a map's minimum offset after exec (I have only
read the loader, not `osfmk/vm/vm_map.c`), and Apple's documentation. Confidence that there is
no supported way for a sideloaded app: high, but that part rests on the loader code and the
two measurements above, not on a complete reading of the VM code.

## 2. What 32-bit support consists of (first reading, to be completed)

- **i386 PE side of Wine**: `--enable-archs=i386,aarch64,arm64ec` with llvm-mingw's
  `i686-w64-mingw32-clang` (present in `vendor/llvm-mingw/bin`). Configure accepts it for the
  iOS build; whether it builds through is being found out now.
- **`wow64.dll`, `wow64win.dll`** (aarch64 code, already built and in `build/wine-ios`):
  the 32-to-64 thunks for ntdll and win32u system calls. About 18,800 lines.
  Pointer conversions counted with grep in `vendor/wine-wow64/dlls/`:

  | | `wow64` | `wow64win` |
  |---|---|---|
  | `get_ptr(` | 543 | 366 |
  | `ULongToPtr` / `UlongToPtr` | 55 | 108 |
  | `PtrToUlong` and similar | 62 | 38 |
  | handle conversions (`get_handle`, `LongToHandle`, …) | 222 | 452 |

  Nearly all of them go through a handful of helpers (`get_ptr`, `ULongToPtr`, `PtrToUlong`
  in `dlls/wow64/wow64_private.h` and `include/basetsd.h`), which is what makes a central
  guest-base conversion thinkable. Not yet examined: conversions that do not use the helpers,
  pointers inside window messages, and the Unix-side thunks of every Unix library
  (`__wine_unix_call_wow64_funcs`).
- **CPU backend**: Wine has no i386 backend for ARM64 in this tree (`dlls/xtajit` does not
  exist here, only `xtajit64`). Box64's `wowbox64.dll` (`vendor/box64/wine/wow64/`, 519 lines
  of front end plus the same interpreter and dynarec as `box64ec`) is the candidate.
  Read so far in `wowbox64.c`:
  - it is linked at image base `0x004c0000` and refuses to start when its `bopcode` /
    `unxcode` pages are above 4 GB ("box64cpu loaded above 4G, disabling"), because the
    32-bit code jumps to them;
  - it converts guest addresses with `ULongToPtr` / plain casts (guest address == host
    address);
  - `scripts/build-box64-ios.sh` only builds `box64ec.dll`; `wowbox64` needs its own build
    step (to be written as a new script, not by changing that one).

## 3. The guest-base idea (not a design yet)

Every 32-bit guest address would be an offset into a 4 GB window reserved above 4 GB:
host = base + guest. Needed in three places: the translator (every memory access and every
code fetch), Wine's wow64 layer (every pointer conversion in both directions), and Wine's
virtual memory manager (32-bit processes get memory only inside the window; PEB32, TEB32,
32-bit images, KUSER_SHARED_DATA at window + 0x7ffe0000).

Observations so far, all from reading, none tested:
- `box64ec` already redirects one guest page (KUSER_SHARED_DATA, `patches/box64/0005`) in
  the interpreter's operand decoding (`GetECommon`) and in the dynarec's `geted()`. A guest
  base would use the same two places, for every address instead of one page.
- If the base is a multiple of 4 GB, base + guest equals base | guest, and values below
  64 KB (atoms, small integers passed in pointer arguments) and NULL can be left unchanged
  by rule, because Windows never maps the first 64 KB.
- Open and probably the largest part: pointers that cross the wow64 layer without a
  conversion helper (window message parameters, hook data, callbacks into 32-bit code).

## 4. Test bed on the Mac (plan, not built)

An arm64 process on the Mac has the same 4 GB page zero (§1). `build/wine-host` (branch
`winios/prefix-host`) is a Wine that runs on this Mac with 16 KB pages and without x18; it has
no i386 side. The plan is a second host build from `vendor/wine-wow64-host` with
`--enable-archs=i386,aarch64,arm64ec` into `build/wine-host-wow64`, to run a 32-bit hello with
`wowbox64` in interpreter mode there before anything goes to the phone.

## 5. Next steps, in order

1. Let the iOS build finish; record whether the i386 side builds and how large it is.
2. Create a Box64 worktree for `wowbox64`, write `scripts/build-wowbox64-ios.sh`, build it
   with the iOS patches (TEB through TPIDRRO_EL0, dual-mapped JIT memory, 16 KB pages, no
   CTR_EL0).
3. Build the Mac host Wine with the i386 side; `tests/pe-hello32/hello.c` with the i686
   compiler; see how far an unmodified 32-bit start gets on the Mac (expected: fails at the
   first allocation below 4 GB) and record the exact failure.
4. Write the guest-base design with counts from the code and an effort estimate; then
   implement it smallest step first (window reservation in ntdll's Unix side, then the
   interpreter, then the wow64 conversions).
5. Mac measurement for §1 (link a test program with a small page zero, record what happens)
   and a device check for the main session.
6. Celeste: find out whether a 64-bit Windows build exists (§6).

## 6. Celeste (owner's test game): open

Asked: is there a 64-bit way to run the Windows version, so that the other workstreams can be
shown without 32-bit support. **Not answered yet.** One search so far; it showed that the
Steam app (id 504230) has branches named for an FNA build and an `opengl` build
(<https://steamdb.info/app/504230/depots>) and that version 1.4.0.0 moved to FNA3D
(<https://maddymakesgamesinc.itch.io/celeste/devlog/237097/v1400-changelog>). Neither page
says whether any Windows executable is 64-bit. Nothing was downloaded.
