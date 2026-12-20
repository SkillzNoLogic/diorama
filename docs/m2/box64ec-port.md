# M2: box64ec.dll for WiniOS (W^X JIT, 16 KB pages, TEB without x18)

Status: 2026-12-20. Follows the plan in `docs/m2/translator-port.md` §3 and §4.
Box64 source: `vendor/box64`, branch `winios/jit-split`; patches in `patches/box64/`.

## 1. Rebase decision: moved to upstream `main`

Re-pinned from tag `v0.4.5-2` (`76a690cf`) to upstream `main` at
**`3f6699e5c763aa68bce9b86f81410b4bbd789918`** (2026-12-19). That is 141 commits newer, and about 20 of them are
Box64EC/WoA fixes: thread resumption in the NtContinue stub, early exception handling, native NtContinue,
dynarec fallback, FPCR rounding, segment selectors, page-protection sync for pre-loaded images, and unwinding
of faulting JIT helpers. Also included is `c1e220f` "[DYNAREC] Separated native emission from runtime block
allocation" (#4905), which reshapes exactly the code this port changes (`alloc_block`/`emit_block`/`fill_block_metadata`).
Doing the port on the old tag would have meant redoing it. The stock build at the new base was checked first
(builds, 53 x18 operands, as before).

- `scripts/bootstrap-box64.sh`: `BOX64_COMMIT` is now this SHA. The script does a shallow fetch of that one
  commit and applies `patches/box64/*.patch` with `git am` as branch `winios/jit-split`.
- `scripts/build-box64-ios.sh`: by default it builds `git archive BOX64_COMMIT` + `patches/box64/*.patch`
  (reproducible, unaffected by local commits). `BOX64_FROM_TREE=1` builds the `vendor/box64` working tree
  as is, for development.

## 2. Commits (`patches/box64/`, `git format-patch 3f6699e..winios/jit-split`)

| # | Commit | What |
|---|---|---|
| 0001 | Use sigjmp_buf on Darwin, as on Android | The old 0001 patch minus its printer hunk, which is now upstream. Only for the `ios-core` probe build. |
| 0002 | Read the TEB through TPIDRRO_EL0 instead of x18 | CMake option `WINIOS`, `wine/winios/include/winnt.h` wrapper, `ldr_teb` asm macro, no x18 in the JIT (§5) |
| 0003 | Dual-mapped (W^X) dynarec memory | `jitmem.h` (`JITRW`/`JITRX`), allocator + emission + every patch site, `__wine_winios_jit_alloc` use, host page size query (§3, §4) |
| 0004 | Box64EC: 4 KB guest protections on 16 KB host pages | Notify hooks → `memprot_guest`, per-4 KB host protection, unknown pages queried from Wine (§4) |

Build switch: `WINIOS_DUALMAP=1` (default) → CMake `-DWINIOS=ON` → defines `WINIOS`, `BOX64_JIT_DUALMAP` and
`WINIOS_TEB_TSD_SLOT` (read from `shared/winios_teb.h`, currently **6**; `WINIOS_TEB_TSD_SLOT=n` overrides it)
→ `vendor/box64-build-ios/arm64ec/box64ec.dll`.
`WINIOS_DUALMAP=0` builds the **stock** single-mapping RWX/x18 DLL → `vendor/box64-build-ios/arm64ec-stock/`,
for Windows on Arm or Linux Hangover. Without `-DWINIOS` every change compiles back to upstream behaviour:
`JITRW`/`JITRX` are the identity, and the 16 KB code only runs when `box64_pagesize > 4096`.

## 3. ntdll export contract (for the Wine port)

Declared in `vendor/box64/wine/include/wine/winios.h` and listed in Box64's `wine/ntdll.def`. box64ec
resolves them with `RtlFindExportedRoutineByName` in `ProcessInit`, so it is **not** a hard import: the WiniOS DLL still loads on a
Wine that lacks them, and falls back to RWX chunks (used on macOS Wine for testing).

```c
NTSTATUS WINAPI __wine_winios_jit_alloc(SIZE_T size, void **rx, void **rw);
NTSTATUS WINAPI __wine_winios_jit_free(void *rx);
ULONG    WINAPI __wine_winios_host_page_size(void);   /* 16384 on iOS */
```

`__wine_winios_jit_alloc` must:
1. Round `size` up to the host page size. `*rx` and `*rw` are host-page aligned, and `*rx + size <= 0x10_0000_0000`
   (64 GB, StikDebug's address encoding).
2. Return a **constant `rw - rx` for every allocation in the process**: one code-cache region plus one alias, as
   `wi_jit_init`'s cache does. box64ec checks this and refuses a chunk with a different delta.
3. Hand out memory that is zero-filled and already prepared by the debugger: code written through rw runs at rx after an icache flush.
4. Register rx as a committed `MEM_PRIVATE` view with `PAGE_EXECUTE_READ` (so `NtQueryVirtualMemory` reports it), set the
   **PEB EC code bitmap** bits for it (as `MEM_EXTENDED_PARAMETER_EC_CODE` does), and dispatch faults at rx PCs
   like faults in native ARM64EC code. `RtlAddGrowableFunctionTable` on rx ranges must work, because box64ec
   registers an unwind table per chunk.
5. Never hand out rw through `NtAllocateVirtualMemory`/`NtMapViewOfSection`. rw is never EC code and never executable.
6. Make no `Notify*` emulator callbacks for these allocations, and be thread safe.
7. Return `STATUS_SUCCESS`, `STATUS_NO_MEMORY` (cache exhausted or above 64 GB), or `STATUS_DYNAMIC_CODE_BLOCKED`
   (no JIT: no debugger, or detached before priming). On failure `*rx` and `*rw` must be NULL.
   `STATUS_DYNAMIC_CODE_BLOCKED` switches box64ec to the interpreter for good (§6).

`__wine_winios_jit_free(rx)` releases a whole allocation. Box64 practically never frees chunks: only
`DelMmaplist`, which is unused in EC.
On iOS, **Wine must provide the export**. Without it, box64ec uses `NtAllocateVirtualMemoryEx(PAGE_EXECUTE_READWRITE)`,
which iOS cannot honour, so Wine should then fail that call with `STATUS_DYNAMIC_CODE_BLOCKED` rather than return non-executable memory.
Host page size order: env `BOX64_HOST_PAGESIZE`, then `__wine_winios_host_page_size()`, then 4096.

## 4. What changed in Box64

### 4.1 Dual-mapped dynarec memory (`BOX64_JIT_DUALMAP`)
Rules (`src/include/jitmem.h`):
- **RX is canonical** for code and code addresses: `dynablock_t.block/jmpnext/actual_block`, jump-table entries,
  `rbt_dynmem` keys, exception PCs, unwind tables, and `ClearCache` (dc cvau/ic ivau on RX; RX is readable).
- **Every store into a chunk goes through RW** (`JITRW(rx) = rx + box64_jit_rw_delta`). Data that lives in the
  chunks (`blocklist_t`, `blockmark_t`, `dynablock_t`, instsize, arch, callrets, table64, relocs) is referenced
  by RW pointers, so a `dynablock_t*` is an RW pointer. That includes the self pointer stored before the code and
  before jmpnext; reading it through RX is fine.
- Emitted code is position independent (relative branches, ADR, literal loads; checked: no absolute use of
  `dyn->block`/`native_start`/`jmp_next`), so passes 0–3 emit at RW and the result runs at RX.

Converted sites:
- Allocator: `AllocDynarecMap` (runs on RW, returns RX), `FreeDynarecMap`, `FindDynablockFromNativeAddress`
  (RX key → RW walk), `DelMmaplist` (→ `InternalMunmapDynarec`), `RegisterDynarecUnwind` (tables written at RW, RVAs relative to RX).
- Block creation: `CreateEmptyBlock`, `alloc_block`/`emit_block`/`fill_block_metadata`, `create_updateflags`
  (`updateflags_arm64.c`), and every `CreateJmpNext` caller.
- Runtime patches: the CALLRET UDF/NOP loops (`dynablock.c` ×3, `dynarec_native.c`, `box64ec_exception.c`,
  `signals.c`) and the LRCPC in-place patch (`box64ec_exception.c`).
- Debug output: perfmap/gdbjit/dump addresses use RX.
- DynaCache (`MmaplistAddBlock*`) is refused under the switch (it maps files RWX). It is off in EC anyway.
- Relocations (`ApplyRelocs`) only write table64 through the RW `block->table64`, so they needed no change.
- `setProtection_box` records RX as `R|X` and RW as `R|W`.

### 4.2 Host page size and self-modifying code (SMC)
`box64ec_init.c` no longer hard-codes 4096. `Box64EC_InitHostMemory()` is the first call in `ProcessInit`. That turns on
Box64's existing 16 KB logic (`memprot_guest`, `PROT_NEVERCLEAN_MIXED`, `custommem.c` impose/lift/apply), and commit 0004
connects it to Wine:
- The Notify hooks (`set_guest_protection`) record each **4 KB guest protection** in `memprot_guest`, and record the **union** of a host
  page's four guest pages in `memprot`, which is what Wine actually applies (`updateGuestPageProtection`, mirroring `my_mprotect` on Linux).
  Frees forget only whole host pages (`freeGuestPageRange`).
- When Box64 write-protects or unprotects a host page holding guest code, it sets **each 4 KB page to its own guest
  protection** (minus write when protecting) through `NtProtectVirtualMemory` (`dbHostMprotect_locked`). It never sets one value
  over 16 KB, so guard and no-access neighbours keep their Windows protection.
- 4 KB pages box64ec was never told about (mapped before it started, or by Wine) are first looked up in
  Wine with `NtQueryVirtualMemory` (`Box64EC_QueryGuestProtection`).
- `box64ec_callret.c` uses `box64_pagesize` as commit granularity. Its constants (64 KB guards and steps, 2 MB stack)
  are multiples of 16 KB, so it stays correct.

**How SMC detection works afterwards.** When a block is built from guest page P, `protectDB` looks at P's 16 KB host page:
- **No other 4 KB page in it is guest-writable** (code next to read-only data, no-access pages, or other code): the host page is
  write-protected (P loses W, its neighbours keep their own protection). A guest write to P faults,
  `handle_smc_write` sees `PROT_DYNAREC`, calls `unprotectDB` (which marks the page's blocks dirty and restores the guest
  protections), and the write is retried. This is exact SMC detection, as on 4 KB hosts.
- **Some neighbour is guest-writable** (code and data sharing a 16 KB page, as in JITs or packed exes): the host page can't
  be write-protected without faulting legitimate data writes. P is marked `PROT_NEVERCLEAN | PROT_NEVERCLEAN_MIXED`, its
  blocks are rebuilt as `always_test` and **re-hashed against the guest bytes on every entry** (slower but still correct). When the
  neighbour stops being writable, the next `protectDB` returns the page to write protection ("switched to write-protected mode").
- Protection changes from the guest still go through the Notify pre-hooks (`unprotectDB` + forget jump-table targets), and
  `NtFlushInstructionCache` still calls `BTCpu64FlushInstructionCache`, as before.

### 4.3 What is unchanged
The interpreter, the register map, block-building logic, the callret stack and exception handling are unchanged.
Linux/WOA builds are unchanged (the switch is off).

## 5. TEB without x18
- `wine/winios/include/winnt.h` sits in front of llvm-mingw's headers (`-I`, CMake `WINIOS`). It renames mingw's x18-based
  `NtCurrentTeb`/`GetCurrentFiber`/`GetFiberData` while `#include_next <winnt.h>` is parsed, then defines them on top of
  `winios_current_teb()` (`shared/winios_teb.h`, TPIDRRO_EL0 + TSD slot). llvm-mingw itself is not modified. This also covers the
  TEB+0x1788 `ChpeV2CpuAreaInfo` loads, which all go through `NtCurrentTeb()`.
- Assembly: the 16 TEB loads in `wine/box64ec/module.S` and `src/dynarec/arm64/arm64_next_ec.S` use the `ldr_teb xD, off`
  macro (`src/include/box64ec_layout.h`): `mrs xD, tpidrro_el0; and xD, xD, #~7; ldr xD, [xD, #slot*8]; ldr xD, [xD, #off]`.
  Without WINIOS it is still `ldr xD, [x18, #off]`.
- JIT: the Box64EC register map never assigns x18 (guest R8 is x15, R9 is x6). The only emitted x18 use, reloading x18 with
  the TEB before C calls, is compiled out under WINIOS, and `xTEB` is poisoned so new uses fail to compile. WINIOS also
  `#error`s if the Linux map (R8 in x18) is ever selected.
- **Verified:** `llvm-objdump -d box64ec.dll | cut -f3- | grep -cE '(^|[^0-9a-zA-Z_])[xw]18([^0-9]|$)'` → **0** for the WiniOS
  DLL (58 `mrs …, TPIDRRO_EL0` sequences in 40 functions), **53** for the stock DLL. No deliberate x18 uses remain.

## 6. Interpreter-only mode (no debugger needed for dynarec memory)
- **Force it:** `BOX64_DYNAREC=0` (environment, or a `[process.exe]` entry in the box64 rc file). `run_emu` then calls `Run()`
  and never `DynaRun()`, so **no `AllocDynarecMap` and no `__wine_winios_jit_alloc` call ever happens**. `create_updateflags` is
  only reached from block emission, and `Box64EC_FastCallback` is off as well.
- **Automatic fallback:** if `__wine_winios_jit_alloc` returns `STATUS_DYNAMIC_CODE_BLOCKED`, box64ec sets
  `Box64EC_DynamicCodeBlocked`, and `DynaRun` (`dynarec.c:278`) runs the interpreter from then on.
- With box64ec's own static code shipped as signed pages (`docs/spikes/M2-signed-code-results.md`), the interpreter path needs no
  JIT pool at all. The page-size and TEB changes apply to it too. Protection tracking only matters for the dynarec,
  so the interpreter is unaffected by 16 KB pages.
- Footprint: Box64 never gives chunks back (blocks are sub-allocated inside them). Idle pool memory that was never handed out can be
  `MADV_FREE_REUSABLE`d by the Wine side. A "discard rx range" hint from box64ec for long-free sub-ranges would be a later addition.

## 7. Verification

| What | Result |
|---|---|
| `scripts/build-box64-ios.sh arm64ec` (pinned base + 4 patches, WiniOS) | ✅ `box64ec.dll` 17.8 MB, machine ARM64EC; `__wine_winios_*` resolved at runtime, not imported |
| `WINIOS_DUALMAP=0` (stock) | ✅ builds, 53 x18 operands, as upstream |
| x18 operands in the WiniOS DLL | **0** |
| Host test `tests/box64-jitmem/run.sh` (macOS arm64, real 16 KB pages) | ✅ all checks pass (below) |
| Loaded by Wine ARM64EC / translating real x64 code | ❌ not yet: needs the Wine port's ARM64EC build and the export |

`tests/box64-jitmem/run.sh` compiles Box64's **real** `src/custommem.c` (`-DBOX64EC -DBOX64_JIT_DUALMAP`), `rbtree.c` and
`CreateJmpNext` for macOS, with stubs for the rest:
- **A. Dual map:** a stand-in for `__wine_winios_jit_alloc` maps a 64 MB pool r-x with max protection r-x (it can never become writable) and
  an rw-/max-rw- alias via `mach_vm_remap`. Results: 6000 blocks laid out like `dynarec_native.c` (3 chunks, unwind tables registered at the right views);
  every block and jmpnext stub executed at RX; 2000 runtime patches through `JITRW` + flush; PC→dynablock lookups through
  `FindDynablockFromNativeAddress`; free/reallocate 3000 blocks with coalescing through the RW marks and no new chunk; a 3 MB
  oversized block. Negative control: a store to RX and a jump into RW both kill a child process, so a missed
  conversion would crash the test.
- **B. 16 KB SMC:** a fake Wine keeps 4 KB protections and applies their union to the Mac's real 16 KB pages, and a SIGBUS handler does
  what `handle_smc_write` does. Results: code page next to read-only and no-access pages → write-protected, a guest write faults and invalidates
  the block, the no-access neighbour stays no-access; neighbour becomes writable → `NEVERCLEAN|MIXED`, no faults on data or code
  writes; neighbour read-only again → write protection is back and SMC is caught; a second host page is independent.

Not tractable here: translating and running x86-64 on the Mac. That needs the whole Linux-flavoured core linked
(`translator-port.md` §6b, ~3 weeks). The dynarec passes themselves are untouched, apart from emitting at RW.

## 8. Remaining work before "x64 hello.exe on device"
1. **Wine side:** implement the three exports (§3) on `wi_jit` (EC bitmap, view registration, constant delta, zero fill,
   `STATUS_DYNAMIC_CODE_BLOCKED`), store the TEB in TSD slot 6 for every thread, and build Wine ARM64EC with the same TEB scheme.
2. **First run on macOS Wine ARM64EC** (RWX fallback, or the exports with a `mach_vm_remap` pool): load `box64ec.dll` as
   `xtajit64`, run a console x64 hello. `BOX64_HOST_PAGESIZE=16384` exercises the 16 KB path on the Mac (Apple Silicon pages are 16 KB).
   Try `BOX64_DYNAREC=0` first.
3. **On device:** prime the pool before guest code runs and detach the debugger (box64ec relies on write faults, UDF traps and
   alignment faults, which go through the debugger while attached; `translator-port.md` §2). Check that faults at rx PCs reach
   `ResetToConsistentState`/`KiUserExceptionDispatcher` and that `RtlVirtualUnwind` finds the chunk tables.
4. An SMC test exe (code and data sharing a 16 KB page, code next to a guard page, `VirtualProtect` toggling) under real Wine, since
   test B only fakes Wine's union rule.
5. Wine's union rule means a guest-read-only 4 KB page next to a guest-writable one is writable on the host. That is Wine's behaviour
   and only matters for guest-visible protection, not for SMC detection.
6. Follow upstream: rebase `winios/jit-split` onto newer `main` periodically (§1). Patch 0003 touches `dynarec_native.c`, which is
   still moving.
