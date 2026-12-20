# M3: code of Wine's PE modules from signed pages

Agent: Signed-DLLs. Wine branch `winios/m3-signed` (3 commits on `winios/m2-integrate`),
patches in `patches/wine/m3-signed/`.

**Integrated (App-Integrator, 2026-12-20):** the 3 commits are cherry-picked onto the
display branch as `winios/m3` = `winios/m3-display` + this series, and
`patches/wine/m3-signed/` is now exported from there (`git format-patch
winios/m3-display..winios/m3`; same patches, new hashes). `build/wine-ios` is built from
`winios/m3`: `ntdll.dll` and `win32u.dll` have 0 relocations in code. The app has the v3
header and the two hooks (section 7, steps 2 to 4, done), `scripts/stage-all.sh` runs the
staging in the right order, and a launch without a debugger is a supported mode of
`wi_wine.c` (log line `mode: no-jit signed-only`, `BOX64_DYNAREC=0` set by the app). The
device tests of section 8 are steps 5 to 8 of `docs/m3/device-test-plan.md`.

iOS executes two kinds of pages: pages an attached debugger has primed, and pages of a
signed Mach-O of the app. Until now every code page of every Wine PE module (and of
box64ec.dll) was primed, so nothing could load without the debugger. With this work the
code of the modules the app ships is mapped from signed dylibs in the bundle. An image whose
code is all there needs no debugger at any point.

**State: built and tested on the Mac. Nothing here has run on the device** (no device
access for this agent). The device tests are in section 8, the assumptions they have to
confirm in section 6.

## 1. What is where

| Piece | Path |
|---|---|
| Generator (PE files -> code dylibs + index) | `scripts/make-signed-dll-code.py` |
| Staging wrapper (run after `stage-wine-runtime.sh`) | `scripts/stage-signed-dll-code.sh` |
| App side: the two host hooks | `App/Runtime/wi_signed.h`, `App/Runtime/wi_signed.c` |
| Wine patches (hooks v3, ntdll mapping, syscall thunks) | `patches/wine/m3-signed/0001..0003` |
| Host test | `tests/signed-dlls/run.sh` (`test.c`, `ref_loader.c`, `winios_test.c`) |
| Own Wine iOS build dir | `build/wine-ios-signed` |
| Snapshots, generated dylibs (git-ignored) | `build/signed-dlls/` |

## 2. What the loader writes into code pages

Measured over all 750 PE modules of the iOS Wine build (stripped like the staging script
does) plus box64ec.dll. 745 are machine ARM64, 5 AMD64; 635 are hybrid (ARM64X or ARM64EC),
24 have no executable section.

| Possible write to a code page at load | Found |
|---|---|
| Code and data in one 16 KB host page | 0 modules. Section alignment is 64 KB everywhere (box64ec: 16 KB) |
| ARM64X dynamic fixups (applied for x64 processes) in executable sections | 0. They patch header fields (machine, entry point, export/exception/load-config directories) and `.rdata` only |
| Base relocations in executable sections | only `ntdll.dll` (265) and `win32u.dll` (1540) |
| Import thunk patching | none in code: the IAT is in `.rdata` |
| Zero fill of section tails | not needed: lld pads code to the file alignment (64 KB) with `0xCC`, and that padding is in the file |

So a code page is the same for the native view and the EC view of an image, and for every
load address, with one exception: the relocations in ntdll.dll and win32u.dll. All 1805 are
the `.quad __wine_syscall_dispatcher` literal at the end of each native ARM64 syscall thunk
(`__ASM_SYSCALL_FUNC` in `include/wine/asm.h`). Patch 0001 loads the address with
`adrp`/`ldr` from the variable instead (thunk still 32 bytes). After it **no Wine module has
a relocation or fixup in code**, and every image's code is valid at any base.

box64ec.dll (staged as `xtajit64.dll`): 690 relocations, none in code, no ARM64X fixups.
`.text` and `.hexpthk` are on separate host pages. No link flag has to change.

What can still not be signed:

| Case | Why | What happens |
|---|---|---|
| PE files with 4 KB sections (`hello-aarch64.exe`, `hello-arm64ec.exe`, `msgbox-aarch64.exe`, `wingui-aarch64.exe`) | code shares 16 KB pages with headers or data | skipped by the generator, primed as before. Link test programs with `-Wl,--section-alignment,0x10000` (as `hello-aarch64-64k.exe`) to run them without a debugger |
| Any ARM64 / ARM64EC program the user brings | not in the bundle | primed; needs the debugger. x86-64 programs are data for box64ec and need no executable pages of their own |
| A module that changed after the index was built | identified by content hash | primed (silently; `WINIOS_SIGNED_LOG=1` shows the miss) |

## 3. Design

### 3.1 Generator and file formats

`make-signed-dll-code.py` models Wine's image mapping (section layout, ARM64X fixups, base
relocations) and decides per 16 KB host page whether it is pure, final code: every byte
belongs to an executable, non-writable section, and no fixup or relocation touches it. For
images with relocations in code it can still pre-apply them for one fixed base
(`--fixed-base=arena`, default) or leave those pages to priming (`--fixed-base=skip`). With
patch 0001 neither is needed for Wine's own modules; the arena is the generic fallback.

Output, written next to `ntdll.so` so that the existing "Bundle Wine runtime" build phase
copies and signs it unchanged:

| File | Contents |
|---|---|
| `wine/lib/wine/aarch64-unix/winedllcode-<n>.so` | Mach-O dylib, `__TEXT,__widllcode` holds the pages (`.incbin`, 16 KB aligned). Symbols `wi_signed_code`, `wi_signed_code_size`, `wi_signed_build_id`. At most 64 MB each (`--max-dylib-mb`), core modules first |
| `wine/lib/wine/aarch64-unix/winedllcode.idx` | binary index: PE file (size + SHA-256) -> dylib, page ranges |
| `wine/lib/wine/aarch64-unix/winedllcode.txt` | the same for humans, plus every skipped file and page with the reason |

An image is identified by **file size and SHA-256 of the whole file**, never by name. That
handles the placeholder DLLs in the prefix's `system32` (other size: not even hashed), the
real file loaded from the bundle, and box64ec being `xtajit64.dll` in the bundle but
`box64ec.dll` in the prefix (same bytes: found). PE timestamps are link times and the
checksum is 0, so nothing in the header is a usable identity.

Each image has up to 8 ranges. A range is `data_size` bytes of pages in the dylib followed
by fill up to `map_size`: the tail of a section up to the 64 KB section alignment is one
repeated byte, and is mapped from a shared 64 KB fill block instead of being stored. Ranges
that hold only x64 code (`.hexpthk`, the x64 tail of `.text`) or fill are flagged
`NO_NATIVE` (see section 9). Identical ranges of different images are stored once.

Index layout (little endian; structs in `wi_signed.c`):

| Record | Size | Fields |
|---|---|---|
| header | 64 | magic `WIDLLCOD`, version 1, page size 0x4000, fill size 0x10000, counts and record sizes |
| dylib | 96 | file name, build id (first 16 bytes of the SHA-256 of the code), code size |
| entry | 72 | sha256, file size, base (0 = any), image size, flags (view native / view EC / all-code), dylib, first range, range count, name. Sorted by file size |
| range | 32 | rva, data size, map size, flags, offset in the dylib's code, fill offset |

### 3.2 App side (`wi_signed.c`)

- `wi_signed_init(NULL)` maps the index, checks it, `dlopen`s the dylibs and compares
  their build ids with the index (a stale pair is refused as a whole). No index: returns 0
  and the hooks never find anything.
- `wi_signed_find` (hook): `fstat`, binary search by file size, hash only when the size
  matches (16-entry cache by dev/inode/size/mtime), fill in ranges, base and flags.
- `wi_signed_map` (hook): `vm_remap(FIXED|OVERWRITE)` of the data pages, then the fill
  block in 64 KB steps, shared (not copied). Checks that the result is `r-x`.
- Fixed-base images: their address ranges are held with `PROT_NONE` from init on and
  released when ntdll asks for the image, so that nothing else settles there.
- Environment: `WINIOS_SIGNED=0` turns it off, `WINIOS_SIGNED_LAZY=1` loads a dylib at its
  first use, `WINIOS_SIGNED_COPY=1` remaps with copy semantics, `WINIOS_SIGNED_LOG=1` logs
  every lookup.

### 3.3 ntdll side

Host hook table **version 3** adds two hooks at the end (both NULL or both set). Version 1
and 2 tables are accepted as before; for them only the fields of their version are read.

```c
int (*signed_image_find)( struct winios_signed_image *image );            /* before placement */
int (*signed_image_map)( const struct winios_signed_image *image, void *base );  /* fresh view */
```

| Step | Behaviour |
|---|---|
| `virtual_map_image` | for native images (ARM64, ARM64X, ARM64EC) asks the host under the VM lock; the EC-view decision is the same condition that applies the ARM64X fixups |
| Placement (`map_image_view`) | all code signed and valid anywhere: placed above the debugger's exec limit, like data. Fixed base: tried there first. Otherwise as before (below the limit) |
| `winios_prime_image` | validates each range (inside one executable run, not on a header, data or writable-code host page), has the host map it, splits the runs into signed and unsigned. Only unsigned runs are primed |
| Loading | signed runs have no alias: `image_wptr` returns NULL, so file reads, zero fills, ARM64X fixups and relocation blocks skip them |
| Fallback | signed code unusable (base taken, bad ranges, host failure, rest can't be primed where the image was placed): the view is deleted and the image is mapped again the m2 way. A failed `signed_image_map` leaves fresh anonymous memory |
| Bookkeeping | signed ranges are in the executable range list (count as primed: never mprotected) and in a second list. 4 KB vprot bytes are kept as for any image |
| `VirtualProtect` to writable | with JIT: the host pages are replaced by a primed copy (`winios_unsign`), then it is the m2 store-emulation path. Without JIT: `STATUS_DYNAMIC_CODE_BLOCKED`, logged, protections unchanged |
| Unmap | as for primed pages: `munmap`, removed from both lists |

## 4. Base assignment

| Kind | Base | Used for |
|---|---|---|
| Any base | chosen by ntdll, above the exec limit when all code is signed | every Wine module once patch 0001 is in the PE build, and box64ec |
| Fixed base | arena from `0x78_0000_0000` (`--arena-base`), slots of image size rounded to 1 MB plus 1 MB gap | only images with relocations in code: today unpatched `ntdll.dll` (`0x7800000000`) and `win32u.dll` (`0x7800300000`) |

Placing signed images above the 64 GB exec limit keeps the scarce space below it for
primed code and the JIT pool. If the fixed base is taken, the image falls back to priming.

## 5. Sizes

| Set | Modules with code | Code in dylibs | Dylib files | Primed today (64 KB rounded) |
|---|---|---|---|---|
| Staged runtime today (16 modules + 11 test programs) | 18 | 12.6 MB | 1 (13.2 MB) | 13.6 MB |
| GUI-minimal import closure (72 modules) | 72 | about 29 MB | 1 | - |
| Everything Wine builds + box64ec | 726 | 141.2 MB | 3 (63.4 / 63.9 / 20.7 MB) | 193.6 MB |

Largest: icu.dll 5.6 MB, xtajit64.dll (box64ec) 4.7, wined3d.dll 4.2, msxml3.dll 3.1.
Index: 3 KB for the staged set, 112 KB for everything. Generator run time: 1.6 s for all.
The code is in the bundle twice (PE file and dylib); see section 9.

## 6. Verified and assumed

Verified on the Mac (macOS arm64, 16 KB pages), `tests/signed-dlls/run.sh`:

| Check | Result |
|---|---|
| All 750 modules: lookup by content, remap at the assigned base or at two bases, every signed page compared with Wine's loader output for that base and view (reference loader uses `apply_arm64x_relocations`, `update_arm64x_mapping`, `process_relocation_block` extracted from `virtual.c`) | 726 images, 1345 image views, 2686 mappings, 747 MB compared, 187,442 checks, 0 failures |
| Same with `--fixed-base=skip` (ntdll/win32u partly signed) | passes |
| Staged set, with unpatched and with patched ntdll/win32u | passes (10,738 and 11,162 checks) |
| The comparison notices a wrong base (index patched to shift ntdll by 64 KB) | fails at the first relocated literal, as it should |
| Rest of the view untouched, signed pages `r-x`, a store into them faults | passes |
| Real ntdll.dll code run from the remapped pages (`RtlLengthRequiredSid`, `RtlComputeCrc32` with its `.rdata` table, `strlen`) | correct results |
| Identity: renamed copy found, one flipped byte not found, other size not hashed, stale dylib refused | passes |
| `winios.c`: v1/v2/v3 tables, validation of host answers, range tracking, failed map recovery, `winios_unsign` with and without JIT (stand-in hooks) | 60 checks, 0 failures |
| Patch 0001: rebuilt ntdll.dll / win32u.dll have 0 relocations in code | yes |
| iOS build: `ntdll.so`, PE ntdll.dll and win32u.dll build with 0 warnings; `wi_signed.c` compiles for iOS against the app's current v2 `winios_host.h`; iOS dylibs link and take an ad-hoc signature | yes |
| `winios/m3-signed` merges with `winios/m3-display` and `winios/m3-fonts` | no conflicts (`git merge-tree`) |
| Speed on the Mac | 0.005 ms per image to map; hashing the staged set (42 MB) 20 ms |

Not verified:

| Assumption | Basis | Shown by |
|---|---|---|
| **The `virtual.c` changes work at run time.** They compile for iOS but have never executed: there is no Mac build of Wine in WiniOS mode, and no device run | review only | device test A |
| `vm_remap` from a **dylib's** `__TEXT` gives executable pages with no debugger | the M2 spike proved it for the main executable's `__TEXT` | test B |
| That works at `0x70_0000_0000` and above, over fresh anonymous memory in Wine's views | spike used other addresses | tests A, B |
| `munmap` of remapped signed pages and a later anonymous `MAP_FIXED` there behave as for primed pages | m2 does this for primed pages; works on macOS (host test) | a program that calls `FreeLibrary`; the hello tests don't |
| Nothing in Wine or box64ec makes these code pages writable during a normal start | no such write found in the loader analysis | a `refused to make signed code` line in the log would show it |
| Signed pages are clean file-backed memory and don't count as dirty footprint | how `__TEXT` normally behaves | footprint in the `vm` log lines |
| `dlopen` of a 64 MB code dylib is cheap on the device | 2 ms for 141 MB on the Mac | the `signed: ... loaded in` line |
| The arena at `0x78_0000_0000` is free on iOS | M1 address map. On macOS it is not (malloc zones land there at random), which is why the host test uses another arena | only matters for unpatched ntdll/win32u |

## 7. Integration steps

1. **Wine**: `git am patches/wine/m3-signed/*.patch` on the integration branch. Rebuild
   `ntdll.so` and the PE side; from patch 0001 only `ntdll.dll` and `win32u.dll` change.
2. **Header**: copy the new `include/wine/winios_host.h` over `App/Runtime/winios_host.h`
   (keep its two-line "copy of" comment). `wi_signed.h` works with either version.
3. **`App/Runtime/wi_wine.c`**, in `setup_host_hooks`:

   ```c
   #include "wi_signed.h"
   ...
   wi_signed_init(NULL);            /* before the table is installed; 0 or -1: no signed code */
   static const struct winios_host_hooks hooks = {
       ...
       .signed_image_find = wi_signed_find, .signed_image_map = wi_signed_map,
   };
   ```

   `WINIOS_HOST_HOOKS_VERSION` becomes 3 with the header. The hooks are safe to install
   when there is no index. A version 3 table needs the m3-signed `ntdll.so`: an older
   ntdll refuses it.
4. **Staging**: run `scripts/stage-signed-dll-code.sh` after `scripts/stage-wine-runtime.sh`
   and `scripts/stage-fonts.sh --into` (every time a staged PE file changes).
   `scripts/stage-all.sh [--x64]` does all three in that order; use it. It packs
   `build/wine-runtime/wine/lib/wine/aarch64-windows` and `build/wine-runtime/tests`.
5. **`project.yml`**: no change. `App/Runtime` sources are globbed and the bundle phase
   already copies `wine/` and signs every `*.so` in it.

## 8. Device tests

Logs: `build/wine.log`. Lines to look for: `signed: <n> images, ... loaded in`,
`host hooks v3 ... signed code yes`, one `signed code: <dll> at 0x7...` per module.

| Test | Command | Expect |
|---|---|---|
| A. Debugger attached (regression, and first run of the new ntdll code) | `scripts/device-jit-test.sh <udid> <bundle> -wine-hello -wine-fresh -wine-exe=hello-aarch64-64k.exe` | hello output as before; a `signed code:` line for each staged module and no priming of them |
| A2. Same, signed code off | add `-wine-env=WINIOS_SIGNED=0` | the m2 behaviour; compare start-up time and footprint with A |
| B. **No debugger, native ARM64** | `scripts/device-jit-test.sh <udid> <bundle> --no-debugger -wine-hello -wine-fresh -wine-exe=hello-aarch64-64k.exe` | hello runs with no JIT at all |
| C. No debugger, x86-64 through the interpreter | `... --no-debugger -wine-hello -wine-fresh -wine-exe=hello-x86_64.exe` (the app sets `BOX64_DYNAREC=0` itself when no debugger is attached) | runs if box64ec needs no executable memory with the dynarec off (not checked) |

Failure signatures: `can't load <dll>: native code needs JIT` (the file is not in the
index: rerun step 4, or the program has 4 KB sections); `vm_remap ... failed` (the kernel
refuses: assumption 2 or 3 is wrong); a crash on the first instruction of ntdll.dll (the
pages are not executable); `refused to make signed code at ... writable` (something patches
code). Add `-wine-env=WINIOS_SIGNED_LOG=1` to see every lookup.

## 9. What remains before a debugger-free launch

| Item | State |
|---|---|
| Box64 interpreter-only mode | done in the app: without a debugger (or without a code cache) `wi_wine.c` sets `BOX64_DYNAREC=0` (box64ec-port.md section 6). To do: confirm on the device that box64ec allocates no executable memory in that mode (test C) |
| JIT pool | done: without a debugger `wi_wine.c` never calls `wi_jit_init`; ntdll answers executable allocations with `STATUS_DYNAMIC_CODE_BLOCKED` then. Programs that generate code can't run |
| Detach (`-wine-jit=detach`) | modules in the index can now be loaded after the detach, which was impossible before. Pages that need priming, and swapping signed pages for writable ones, still fail after it |
| All modules a session needs | today's staged set is covered. Any other Wine module the prefix loads must be staged and packed; everything costs 141 MB |
| x64 API hooks | programs that patch the x64 entry thunks of Wine DLLs fail without JIT. Those ranges are flagged `NO_NATIVE` in the index: they are never executed natively and could be mapped as ordinary writable data instead. Not implemented |
| Code shipped twice | the PE files still contain the code. Shipping PE files without section contents for code would save the 12.6 to 141 MB. Not implemented |
| User-supplied ARM64 / ARM64EC programs | can never be signed; they need the debugger |
