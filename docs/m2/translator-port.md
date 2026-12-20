# M2: Porting the x86-64 → ARM64 translator

Status: 2026-12-20. **Update:** Box64 is now pinned to upstream `main` `3f6699e5` with WiniOS patches 0001–0004;
§3 and §4 are implemented. See `docs/m2/box64ec-port.md`. Original pinned sources (`scripts/bootstrap-box64.sh`):

| Project | Tag | Commit | Notes |
|---|---|---|---|
| Box64 | `v0.4.5-2` (2026-12-03) | `76a690cf67ccdfd45900751873d972954001b12c` | Newest tag. GitHub's "Latest release" is still `v0.4.4` (2026-08-02), and **`v0.4.4` has no ARM64EC DLL** (only `wine/wow64`). |
| FEX | `FEX-2612.1` (2026-12-11) | `89de358992ff7d14a789010f320d067866d9697d` | Kept for reference only, not built. |

Build: `scripts/build-box64-ios.sh [arm64ec|ios-core|all]` → `vendor/box64-build-ios/`.
Patches: `patches/box64/*.patch`, applied to a copy of the tree (`vendor/box64-build-ios/src`).
`vendor/box64` itself is never changed.

---

## TL;DR

1. **Both projects now ship an x86-64 ARM64EC emulator DLL.** FEX has `libarm64ecfex.dll`
   (mature, Hangover's default since 2024). Box64 has had `box64ec.dll` since late 2026
   (skeleton 2026-09-21, interpreter 2026-10-05, dynarec 2026-11-10, Windows-on-ARM port
   2026-12-18). Box64's **WoW64 DLL, `wowbox64.dll`, runs 32-bit x86 only**, so it is useless
   for v1 (and its guest memory has to sit below 4 GB, which iOS doesn't allow).
2. **Recommendation: Box64EC (`box64ec.dll`) is the primary translator, with FEX's ARM64EC
   DLL as a drop-in fallback.** Both implement the same Wine interface (the `xtajit64.dll` slot,
   chosen by the registry value `HKLM\Software\Microsoft\Wow64\amd64`), so switching between
   them is one registry value. Reasons for Box64EC:
   - It **builds today**: `box64ec.dll` (machine `0xA641` ARM64EC, 18 exports) built
     cleanly with our llvm-mingw 20261215 and **no patches** (~25 s at -j4).
   - It's plain C, and its JIT memory goes through one allocator (`AllocDynarecMap` →
     `InternalMmapDynarec`) plus about 10 sites that patch code. That makes the W^X dual-map
     port tractable (§4).
   - It already has logic for 16 KB host pages with 4 KB guest pages (`memprot_guest`,
     `PROT_NEVERCLEAN_MIXED`). The EC build doesn't use it yet, but it's there to turn on (§3).
   - Risk: it is about 3 months old and moving fast (5 Box64EC/WoA commits on `main` in the
     2 weeks after our tag). **Re-pin to a `main` snapshot when integration starts.**
3. **Box64 linked into Wine's Unix side** (the "iOS static lib" option) is *not* recommended.
   Built as a Linux-flavoured core for `arm64-apple-ios27.0`, 245 of 253 objects compile and
   8 fail. The bigger problems are design-level, not compile errors: the Linux register map
   puts guest **R8 in x18**, which Apple reserves. The core also needs Linux signals and
   `ucontext`, and it is tied to the ELF loader (§5).
4. **The 16 KB page problem doesn't sit in either emulator under ARM64EC.** It sits in Wine:
   `dlls/ntdll/unix/virtual.c` emulates 4 KB Windows pages on 16 KB host pages by applying the
   *union* of the four sub-page protections. A write-protect on one 4 KB code page therefore
   **silently doesn't happen** if a neighbouring 4 KB page in the same 16 KB page is writable.
   The emulator then misses self-modifying code (SMC). Box64 has the fallback logic for this; FEX doesn't (§3).

---

## 1. Windows/Wine integration: what each project builds

### Box64 v0.4.5-2

| Unit | Source | Wine role | Guest | Build |
|---|---|---|---|---|
| `wowbox64.dll` | `wine/wow64/` (`wowbox64.c`, 519 lines) | WoW64 CPU backend (`BTCpu*` exports: `BTCpuSimulate`, `BTCpuGetContext`, …) | **x86-32 only** | CMake `-DWOW64=ON`, aarch64 mingw (`wine/toolchain_mingw.cmake`) |
| `box64ec.dll` | `wine/box64ec/` (13 C files + `module.S`, ~3.5k lines) | ARM64EC emulator: Wine's `xtajit64.dll` slot (`ProcessInit`, `ThreadInit`, `BeginSimulation`, `DispatchJump`, `ExitToX64`, `RetToEntryThunk`, `Notify*`, `BTCpu64*`, `ResetToConsistentState`, `UpdateProcessorInformation`) | **x86-64** | CMake `-DARM64EC=ON`, arm64ec mingw (`wine/toolchain_mingw_arm64ec.cmake`) |
| `box64` (Linux ELF) | `src/` | runs x86-64 *Linux* Wine; not usable on iOS | x86-64/x86 | Linux only |

Evidence:
- `CMakeLists.txt:52-53`: `option(WOW64 ...)` and `option(ARM64EC "Set to ON to build Box64EC PE DLL module (no emulation yet)" OFF)`.
  The "(no emulation yet)" text is out of date. `wine/box64ec/CMakeLists.txt` links in the
  interpreter (`INTERPRETER`), the 4 dynarec passes and `arm64_*_ec.S`. `box64ec_runtime.c:run_emu()`
  calls `DynaRun(emu)` or `Run(emu, 0)`.
- `docs/USAGE.md:7`: "WowBox64 for 32-bit x86 programs (WOW64) and Box64EC for x86_64 programs (ARM64EC)".
  `docs/WINE.md:42` ("we plan to support Arm64EC in the future") is out of date.
- Box64EC has its own x18-free register map (`src/dynarec/arm64/arm64_mapping.h`: "x18 is the TEB and x6 is guest R9")
  and its own JIT entry/exit thunks (`arm64_prolog_ec.S`, `arm64_epilog_ec.S`, `arm64_next_ec.S`).
- The dynarec allocates its blocks as EC code: `src/os/os_wine.c:269 InternalMmapDynarec()` →
  `NtAllocateVirtualMemoryEx(..., PAGE_EXECUTE_READWRITE, MEM_EXTENDED_PARAMETER_EC_CODE)`.
- It has no Unix-side library: it only imports `ntdll` (import lib built from `wine/ntdll.def`).
- Upstream history of `wine/box64ec` (42 commits): 2026-09-21 skeleton (#4436) → 2026-10-05
  interpreter (#4480) → 2026-11-05 dynarec emitters (#4666) → 2026-11-10 "Allocate Dynarec memory
  as ARM64EC code", "Handle faults and suspension in JIT code", "Handle writes to protected guest
  code" → 2026-12-14 "Sync page protections for pre-loaded and section-mapped PE images" →
  2026-12-18 "Ported WowBox64 and Box64EC to Windows on Arm to replace Prism" (#4906, after our tag).
- Wine 12.0-rc3 (`dlls/ntdll/signal_arm64ec.c:209-227`) looks up 17 exports. Box64EC lacks
  `FlushInstructionCacheHeavy` and `ProcessTerm`, but both are optional (null-checked at lines 878 and 1006).

### FEX FEX-2612.1

| Unit | Source | Guest |
|---|---|---|
| `libarm64ecfex.dll` | `Source/Windows/ARM64EC/Module.cpp` + `FEXCore` | **x86-64** (ARM64EC) |
| `libwow64fex.dll` | `Source/Windows/WOW64/Module.cpp` + `FEXCore` | x86-32 (WoW64) |
| optional Unix lib | `Source/Windows/UnixLib/FEXUnixLib.cpp` (TSO prctl, madvise, SHM stats, …) | — |

Both share `Source/Windows/Common` (InvalidationTracker, CallRetStack, ImageTracker, CRT) and link
FEXCore statically with libc++ (`-lc++ -lc++abi -lunwind`). The ARM64EC export list
(`libarm64ecfex.def`) is a superset of Box64EC's (it adds `FlushInstructionCacheHeavy` and `ProcessTerm`).

### Answer to "which one gives x86-64 under ARM64EC today?"

**Both.** FEX is the proven one. Box64 has it only from tag `v0.4.5-2` (not in the `v0.4.4`
"Latest release"), and it is new. `wowbox64` is 32-bit only and doesn't count. We pick
Box64EC for portability reasons (C, a single allocator, existing 16K logic, builds cleanly) and keep
FEX as the fallback. The comparison should be repeated with real apps once Wine ARM64EC runs on
the device. See §6 for what switching to FEX would cost.

---

## 2. Where the iOS-specific problems actually are under ARM64EC

In ARM64EC mode the emulator is a **Windows DLL**. It never calls `mmap`/`mprotect`/signals
directly: memory goes through `Nt*VirtualMemory`, and faults arrive as Windows exceptions
that Wine's ntdll forwards (`ResetToConsistentState`, the KiUserExceptionDispatcher path). So:

- **Page size, protections, faults** are handled by Wine's Unix side (`vendor/wine`, owned by
  another agent), but the emulator's correctness depends on them (§3).
- **Executable memory** is the exception. A PE DLL can't get W^X dual-mapped memory out of any
  NT API, so the emulator has to be changed, and Wine needs a new entry point (§4).
- **x18**: the Windows ARM64/ARM64EC ABI keeps the TEB in x18. Apple reserves x18 as well.
  **This is unverified and needs a device test:** a value the app writes into x18 has to survive
  context switches, signals and Mach exceptions on iOS 27. If XNU clears x18, *every* ARM64EC
  emulator (Box64EC and FEX) and Wine's ARM64 PE side are affected. Suggested M2 spike:
  set x18, `sched_yield`/sleep, take a signal, read it back.
- **Debugger interplay**: Box64EC uses hardware faults on purpose. Write faults catch
  self-modifying code (SMC), UDF traps handle CALLRET invalidation, alignment faults patch LRCPC
  instructions (`box64ec_exception.c:178`), and a suspend opcode stops threads. While a debugger is
  attached, every Mach exception goes to it first. So the code cache should be primed eagerly and
  `wi_jit_detach()` called before guest code runs. If that's not possible, a debugger has to
  forward EXC_BAD_ACCESS/EXC_BAD_INSTRUCTION automatically.

## 3. Page size (16 KB host, 4 KB guest)

| | Linux frontend | Windows frontend (ARM64EC) |
|---|---|---|
| **Box64** | Supports host pages > 4 KB. `box64_pagesize = sysconf(...)` and `X86_PAGE_SIZE = 4096`. Guest 4 KB protections are tracked in `memprot_guest`, and code-page protections in `memprot_guest_dyn` (`src/custommem.c:84-88`). `imposeWriteProtection_locked()` (`custommem.c:2320`) only write-protects a host page if no *other* 4 KB guest page inside it needs write access (`hostPageHasExternalWrite_locked`, :2308). Otherwise the blocks are marked `PROT_NEVERCLEAN \| PROT_NEVERCLEAN_MIXED` and checked by hash instead (`applyDBHostPageProtection_locked`, :2373-2405). This is the Asahi/16K support. | `wine/box64ec/box64ec_init.c:19`: **`uintptr_t box64_pagesize = 4096;`** (hard-coded, because Windows reports 4 KB). Every 16K branch in `custommem.c` returns early on `box64_pagesize <= X86_PAGE_SIZE`, so the mixed-page logic is **off**. |
| **FEX** | `FEXCore/include/FEXCore/Utils/TypeDefines.h:6-11`: "FEX assumes an operating page size of 4096" → `constexpr FEX_PAGE_SIZE = 4096`. This is used for mmap emulation, the lookup cache (`LookupCache.cpp:27`, `SIZE_PER_PAGE`) and SMC tracking. On 16K Linux kernels FEX needs a 4K VM (e.g. Asahi's muvm). | `Source/Windows/Common/InvalidationTracker.cpp` protects code at 4 KB granularity through `NtProtectVirtualMemory` (lines 48, 109, 204, 233). It has **no** fallback for mixed host pages. |

**Wine's part (the actual 16K behaviour under ARM64EC):** `vendor/wine/dlls/ntdll/unix/virtual.c:167-172`
uses a runtime `host_page_size` on aarch64 (`sysconf` at :3496). `get_host_page_vprot()` (:853-871)
returns the **union** of the four 4 KB `vprot` bytes, and `mprotect_range()` (:1758-1776) applies
that union per 16 KB host page. Consequences:
- Windows apps see 4 KB pages, and `VirtualProtect` of 4 KB ranges succeeds (no `EINVAL`).
- A **write-protect requested by the emulator on one 4 KB page does not reach the host** if any
  neighbour in the same 16 KB page is writable. Box64EC/FEX then think the page is protected, but
  guest writes don't fault, so stale translations stay in use. Typical cases: JIT-ing guests
  (.NET, JS engines, Unity Mono) and packed executables. Images aligned to 16 KB with section
  alignment of at least 16 KB are mostly fine.

**What to change (Box64EC):** in `ProcessInit`, set `box64_pagesize` to the real host page size
(16384) instead of 4096. That turns on the existing `memprot_guest` mixed-page logic, so pages
that can't be protected fall back to per-block hash checks (`NEVERCLEAN`). Two things need checking:
(a) the `Notify*` hooks have to fill `memprot_guest` with the *guest* 4 KB protections, not only
`memprot`; (b) `box64ec_callret.c:49-176`, which uses `box64_pagesize` as its commit granularity,
stays correct. The host page size has to reach the DLL from Wine. `NtQuerySystemInformation`
reports 4 KB, so use a WiniOS env var (`BOX64_HOST_PAGESIZE`) or a new field. **Effort: 2–4 days
including an SMC test suite.** FEX would need the same fallback written from scratch in
`InvalidationTracker` (~1–2 weeks).

## 4. JIT memory: where it's allocated and written, and the change for the primed region + RW alias

### Where it happens today (Box64, same code for Linux and EC)

- **Allocation:** `src/custommem.c:1720 AllocDynarecMap(x64_addr, size, is_new)` is a
  sub-allocator over chunks of 128 KB (first) or 2 MB (`DYNMMAPSZ0`/`DYNMMAPSZ`, :128-129).
  Chunks come from `InternalMmapDynarec()` (EC, :1778) or `InternalMmap(... PROT_READ|PROT_WRITE|PROT_EXEC ...)`
  (Linux, :1781). **The allocator keeps its own metadata inside the RWX chunk**: the
  `blocklist_t` header at the chunk start, and `blockmark_t` headers between blocks
  (`allocBlock`/`freeBlock`/`getFirstBlock`). The EC build also writes the unwind info
  (`RegisterDynarecUnwind`, `os_wine.c:287`) into the chunk.
  `FreeDynarecMap` and `DelMmaplist` (:1660-1690) release chunks with `InternalMunmap`.
  `rbt_dynmem` maps native ranges to chunks. `FindDynablockFromNativeAddress` (:1693) walks
  the blockmarks from a native PC.
- **Block layout** (`src/dynarec/dynarec_native.c:548-560`), all inside the chunk:
  `[dynablock_t* self][native code][table64][jmpnext: self, stub code, target][instsize][arch][callrets][dynablock_t][relocs]`.
  So **`dynablock_t` itself is in executable memory** and gets mutated at runtime
  (`dirty`, `hash`, `done`, `always_test`, …).
- **Writes into code memory:**
  1. `FillBlock64` (`dynarec_native.c:903-1010`): pass 3 emits through `EMIT()`
     (`arm64/dynarec_arm64_pass3.h:7-13`, `*(uint32_t*)(dyn->block) = op`), and writes table64,
     instsize, arch, callrets, dynablock fields, `*(dynablock_t**)actual_p = block`,
     `CreateJmpNext()` (:1009).
  2. `CreateEmptyBlock` (:526-541) and `updateflags_arm64.c:60-130` use the same pattern.
  3. Runtime patches: callret `ARCH_UDF`/`ARCH_NOP` rewrites in `dynablock.c:116, 309, 603`,
     `dynarec_native.c:1082` and `wine/box64ec/box64ec_exception.c:125`; the in-place LRCPC
     opcode patch in `box64ec_exception.c:178`.
  4. Dynacache relocation (`dynacache_reloc.c:169 ApplyRelocs`, `custommem.c:1583`).
     Off by default in EC; can stay disabled.
  5. `ClearCache()` (`dynarec_native.c:359`, a dc cvau/ic ivau loop) follows each of these.
- **Absolute native addresses stored as data:** `block->block`, `block->jmpnext`,
  `block->actual_block`; jump-table entries (`addJumpTableIfDefault64(x64, block->block|jmpnext)`,
  `dynablock.c:294, 489`); the jmpnext target (`native_next`/`native_epilog`). Branches inside a
  block, ADR and table64 literal loads are PC-relative, so they don't depend on where the code was written.
- **No existing W^X/dual-map support:** no `__APPLE__`, `MAP_JIT`, `pthread_jit_write_protect_np`
  or OpenBSD paths anywhere in `src/` or `wine/`. It assumes RWX.

### The change (design against `App/Runtime/wi_jit.h`)

Rule: **the RX address is canonical** for code, block lookup, the jump table, PCs in exceptions and
unwind tables. Every *store* into the code cache goes through the RW alias. Data structures that
live in the cache (`blocklist_t`, `blockmark_t`, `dynablock_t`) are accessed through RW pointers.

1. **Getting memory: a new Wine entry point.** Box64EC is a PE DLL and can't call `wi_jit_*`.
   Add a WiniOS ntdll export, e.g.
   `NTSTATUS WINAPI __wine_winios_jit_alloc(SIZE_T size, void **rx, void **rw)` and `..._free(rx)`.
   It is implemented in ntdll's Unix side on top of `wi_jit_alloc(size, 16384)` / `wi_jit_free`, and it must:
   (a) register the RX range as a Wine view (reserved, `PAGE_EXECUTE_READ`) so the Windows
   allocator never hands it out and `NtQueryVirtualMemory` works;
   (b) set the PEB **EC code bitmap** bits for RX, as `MEM_EXTENDED_PARAMETER_EC_CODE` does today;
   (c) keep the RW alias out of guest-visible allocations;
   (d) keep everything below 64 GB (StikDebug's 36-bit limit, `wi_jit.h`).
   Add the export to Box64's `wine/ntdll.def` (in our patch) so the import lib has it.
   Prime the cache eagerly (`wi_jit_init(reserve)`; 128–256 MB). Box64 never gives chunks back to the
   OS anyway, and eager priming lets the debugger detach before guest code runs (§2).
2. **`os_wine.c:InternalMmapDynarec(len)` → `InternalMmapDynarecRX(len, &rw)`**, which returns RX and the RW
   alias. Keep a global `jit_delta = rw - rx` when the whole cache is one `vm_remap` alias, which is
   true for `wi_jit_init`'s single region. Otherwise keep a per-chunk delta in `blocklist_t`. Add
   `static inline void* JITRW(void* rx)` (identity on non-WiniOS builds) to `custommem.h`.
3. **`custommem.c` allocator:** work on the RW view throughout. `list->chunks[i]` and
   `blocklist_t.block/first` become RW, and `AllocDynarecMap` returns `RX = rw - jit_delta`.
   `FreeDynarecMap(rx)` converts on entry. Key `rbt_dynmem` on **RX** ranges, so
   `FindDynablockFromNativeAddress(pc)` looks up RX and walks the blockmarks through `JITRW`. Set
   `setProtection_box(...)` for the RX range to `PROT_READ|PROT_EXEC`. `RegisterDynarecUnwind`:
   the function table describes RX, but the data is written through RW. `DelMmaplist` →
   `__wine_winios_jit_free` instead of `munmap`.
4. **`FillBlock64`/`CreateEmptyBlock`/`updateflags`:** `actual_p` = RX from the allocator, `w = JITRW(actual_p)`.
   Set **`helper.block`, `native_start`, `tablestart`, `jmp_next`, `instsize`, `table64`, `callrets` to the RW
   addresses** (every offset computed during the passes is relative, so emitting into RW produces
   correct code for RX). `block` (`dynablock_t*`) = RW pointer. `block->block`, `block->jmpnext`,
   `block->actual_block` = **RX**. `*(dynablock_t**)w = block` (RW pointer, read back as data).
   `CreateJmpNext(JITRW(block->jmpnext), ...)`. `ClearCache` uses the RX range (`wi_jit_flush`
   or `sys_icache_invalidate`). Check `helper.gdbjit_block`/perfmap/dump output, which should print RX.
   `dynarec_arm64_helper.c:367` (`jmp_next - block`) is relative and stays as is.
5. **Runtime patch sites** (the callret UDF/NOP loops, the LRCPC patch, `ApplyRelocs`): write to
   `JITRW(db->block + off)`, then flush the RX address. About 8 sites, listed above.
6. Any code that turns a `dynablock_t*` back into a code address must use the stored RX fields,
   never `(void*)block + k`. Grep for `actual_block`, `->block +`, `(uintptr_t)block` when porting.
7. Under `-DWINIOS`, `ClearCache` can stay as it is (VA-based dc/ic on RX works). The 0.16 µs/rewrite
   measured in M1 means patching costs nothing extra.

Estimated effort: **4–6 days** for items 2–6, plus ~2 days for the Wine export (shared with the
Wine agent's PE-image work, `wi_jit_make_executable_at`). Testable on macOS first: a Mac-side
dual-map with `mach_vm_remap` and an RX-only original reproduces W^X faults exactly.

FEX for comparison: `FEXCore/Source/Interface/Core/CodeCache.cpp:706/715`, `Dispatcher.cpp:41`
(`Allocator::VirtualAlloc(..., true)`), `ARM64EC/Module.cpp:795` (a `VirtualAlloc(PAGE_EXECUTE_READWRITE)`
for `X64ReturnInstr`), plus the C++ emitter (`CodeEmitter`) writing in place. That's more sites, and
they're spread across C++ classes.

## 5. Linux-only dependencies of the CPU core (decoder + interpreter + dynarec)

Only matters for the "Box64 on Wine's Unix side" option. Box64EC already replaces all of them
with `*_wine.c` (`os_wine.c`, `freq_wine.c`, `hostext_wine.c`, `random_wine.c`,
`symbolfuncs_wine.c`, `emit_signal_wine.c`) and its own `module.S`.

| Dependency | Where | Note |
|---|---|---|
| **x18 as guest R8** | `arm64_mapping.h:78` (non-EC map), `arm64_next.S`, `arm64_prolog.S` save/restore x18 | Apple-reserved register. **Blocker.** Would need the EC-style map (x18 unused) for the Darwin build. |
| Signals + `ucontext`/`mcontext` layout | `dynarec/arm64/dynarec_arm64_arch.c:354-410` (`uc_mcontext.pstate`, `__reserved`, `fpsimd_context`, `FPSIMD_MAGIC`); `libtools/signals.c` (not in core, but the dynarec relies on SIGSEGV for SMC, SIGILL for callret, SIGBUS for alignment) | Darwin: `uc_mcontext->__ss/__ns`; handlers must coexist with Wine's own and with the debugger's exception port. |
| `/proc/self/maps` | `custommem.c:2916` (`loadProtectionFromMap`) | Replace with `mach_vm_region` walk. |
| `getauxval`/HWCAP | `os/hostext_linux.c:9` (`linux/auxvec.h`) | → `sysctlbyname("hw.optional.arm.FEAT_*")`. |
| `personality(2)` | `os/os_linux.c:6` | Drop. |
| `brk` syscall | `custommem.c:3159` (`__NR_brk`) | Guest brk emulation, Linux guests only: drop. |
| `cpu_set_t` / affinity | `tools/cpumask.c:72-77` | Darwin has none; stub it. |
| `CLOCK_MONOTONIC_COARSE` | `os/freq_linux.c:141` | → `CLOCK_MONOTONIC_RAW_APPROX`. |
| ELF loader coupling | `include/elfloader.h` (`<elf.h>`), `dynarec/dynarec.c:31,96,185` (`FindElfAddress`), `tools/tbb.c`, `os/perfmap.c`, `os/symbolfuncs_linux.c`, `dynarec_arm64_0f.c:25` | Stubs, like the `*_wine.c` set. |
| `MAP_32BIT`, `MAP_FIXED_NOREPLACE` | `custommem.c:720/862/994/1296` (box32 only), `:3634-3720` (guest `mmap` shim, fallback `#define`s already present) | Not needed for x86-64 only. |
| Linux syscall emulation, wrapped libs, `EmuFork`, bridges | `EmuX64Syscall*`, `GetNativeFnc`, `IsNativeCall`, `RunFunctionHandler`, … (unresolved symbols in the core objects) | Not part of the CPU core; stub them. |
| GNU-as ELF assembly | `arm64_lock.S` (`adrp`/`:lo12:` → Mach-O `@PAGE`/`@PAGEOFF`), `arm64_next.S` (C symbols without `_` prefix), `arm64_prolog/epilog.S` (assemble, but export `arm64_prolog` rather than `_arm64_prolog`, so linking fails) | A macro header (`SYM()`, `PAGE()`/`PAGEOFF()`). |

## 6. Build results

### 6a. `box64ec.dll` (the unit we ship): **builds cleanly**

```
scripts/build-box64-ios.sh arm64ec
→ vendor/box64-build-ios/arm64ec/box64ec.dll  (17 MB RelWithDebInfo, IMAGE_FILE_MACHINE_ARM64EC 0xA641)
```
Toolchain: `vendor/llvm-mingw` 20261215 (`arm64ec-w64-mingw32-clang`), used read-only. The script
configures `wine/box64ec/CMakeLists.txt` directly, passing the `INTERPRETER`/`DYNAREC_PASS` lists it
extracts from Box64's top-level `CMakeLists.txt`. The top level itself can't be configured on macOS:
`cmake/LibcChecks.cmake:102` fails with "Unknown struct obstack layout!" because it checks for glibc.
We have to append `src/dynarec/dynarec_native_pass.c` ourselves, which the parent adds in its
`if(DYNAREC)` block (without it: undefined `native_pass0..3`). No source patches were needed.
Not yet tested: loading it in Wine ARM64EC on macOS/iOS, which needs the Wine agent's ARM64EC build.

### 6b. `libbox64core.a` for `arm64-apple-ios27.0` (alternative option, portability probe)

`scripts/cmake/ios.toolchain.cmake` + `scripts/cmake/box64-ios-core/CMakeLists.txt`
(core sources plus Linux `os/*_linux.c`, defines `ARM64 DYNAREC`, interpreter ×2, passes ×4).
Small helpers so the build gets further: `compat/elf.h` (basic ELF integer types),
`compat/darwin_compat.h` (force-included into C files only), and
`patches/box64/0001-darwin-jmpbuf-and-printer-prototype.patch` (`sigjmp_buf` on Darwin, as on Android;
`arm64_print` prototype `uint64_t`→`uintptr_t`, which is `unsigned long` vs `unsigned long long` on Darwin).

Result: **245/253 objects compile, 8 fail**. The library is not produced, and nothing has been linked yet.

| # | Group (cause) | Files that fail | Fix | Effort |
|---|---|---|---|---|
| 1 | Mach-O assembler syntax | `arm64_lock.S` (`adrp x3, cpuext` + `:lo12:` → "ADR/ADRP relocations must be GOT relative"), `arm64_next.S` ("assembler local symbol 'LinkNext' not defined": no `_` prefix). `arm64_prolog.S`/`epilog.S` assemble but export unprefixed symbols (fails at link time) | Macro header for symbol names/relocations | 0.5 day |
| 2 | Linux `ucontext` layout | `dynarec_arm64_arch.c` (`pstate`, `__reserved`, `fpsimd_context`, `FPSIMD_MAGIC`) | `#ifdef __APPLE__` accessors on `__darwin_mcontext64` | 1 day (+ the signal handler itself: 1–2 weeks, not in core) |
| 3 | Linux OS layer | `os_linux.c` (`sys/personality.h`), `hostext_linux.c` (`linux/auxvec.h`), `cpumask.c` (`cpu_set_t`), `custommem.c` (`__NR_brk`) | New `os_darwin.c`/`hostext_darwin.c`; `#ifdef` out brk/affinity | 2–3 days |
| 4 | ELF loader coupling | `tools/tbb.c` (`elfloader_private.h`: `Elf64_Sym`, `Elf64_Verdef`, …); `dynarec.c`/`perfmap.c`/`symbolfuncs_linux.c` need the `elf.h` shim | Stubs (`*_wine.c` pattern) | 1 day |
| 5 | Not compile errors but blockers | x18 = guest R8 in the Linux register map; RWX allocation; 201 unresolved symbols in the compiled objects (`EmuX64Syscall*`, `GetNativeFnc`, `IsNativeCall`, `FindElfAddress`, `EmuFork`, `my_context` users, …) | EC-style register map for Darwin; dual-map (§4); stubs | 1–2 weeks |

Total to a *linked* iOS core: ~3 weeks, plus signals/exception plumbing. That's why we go with
Box64EC inside Wine ARM64EC, where Wine supplies the OS layer.

## 7. If FEX had to be the translator

FEX's ARM64EC DLL is the only *proven* x86-64 ARM64EC emulator, so it's the fallback if Box64EC
compatibility turns out poor. Costs on iOS:
- **16 KB pages:** under ARM64EC, FEX sees Wine's 4 KB pages, so `FEX_PAGE_SIZE = 4096` is correct
  for the guest view and nothing has to change for it to *run*. What does need work is a
  mixed-host-page fallback in `InvalidationTracker` (hash/verify blocks whose 16 KB host page
  can't be write-protected), plus checks of `LookupCache` and `CallRetStack` guard pages against
  16 KB commit granularity. Roughly **1–2 weeks**. The Linux frontend's 4 KB assumption doesn't matter here.
- **W^X dual map:** CodeBuffer/Dispatcher/CodeCache allocation plus the C++ emitter's writes and
  the patching paths. ~1–2 weeks. Same Wine entry point as §4.
- **Build:** CMake + C++20 with llvm-mingw libc++ for arm64ec; Hangover does this routinely. Not attempted.

## 8. Missing host dependencies

None for what was built. cmake, ninja, python3 and Xcode clang were enough, and llvm-mingw
was already in `vendor/llvm-mingw`. Building FEX would also need nothing beyond these, but it hasn't been attempted.

## 9. Next steps

1. Wine agent: ARM64EC Wine on macOS first (where executable memory is easy), load `box64ec.dll`
   as `xtajit64`, and run a console x64 test exe. That's the first real test of Box64EC.
2. x18 preservation spike on the device (§2).
3. Implement §4 behind `-DWINIOS` as `patches/box64/0002-winios-dual-map-jit.patch`, plus the Wine export.
4. Enable 16K mixed-page handling in EC (§3), and write an SMC test exe (writes to code in the same
   16 KB page as data).
5. Re-pin Box64 to a recent `main` commit before step 1.
