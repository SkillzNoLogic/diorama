# M2: ntdll on the iOS memory model (host hooks, executable memory, JIT exports, KUSER)

Status: 2026-12-20. Branch `winios/m2-integrate` in `vendor/wine` (on top of `winios/m2-merge`),
6 commits, exported to `patches/wine/m2-integrate/0001…0006`. Builds for iOS; **not yet run on the
device**. The app-side contract is in `ntdll-host-hooks.md` (read that first if you implement the
hooks).

## 1. Commits

| # | Commit | What |
|---|---|---|
| 0001 | include: Add the WiniOS host hooks interface for ntdll | `include/wine/winios_host.h`: the table the app passes to `__wine_winios_set_host_hooks()` |
| 0002 | ntdll: Move KUSER_SHARED_DATA to 0x7fffe0000 on iOS | `include/wine/winios.h` (`WINE_USER_SHARED_DATA_ADDRESS`, `WINIOS_USD_*`); ntdll PE+Unix, kernel32, kernelbase, win32u; reserved in `virtual_init()` (§4) |
| 0003 | ntdll: Use the real address space limit on iOS | `get_host_addr_space_limit()` asks `TASK_VM_INFO.max_address` instead of assuming macOS's 128 TB (top-down allocations, e.g. the ARM64EC code map, failed outright) |
| 0004 | ntdll: Add the WiniOS host hooks and primed range tracking | new `dlls/ntdll/unix/winios.c`: hook storage + validation, the sorted list of primed host-page ranges, `winios_prime/_done/unprime`, `winios_log` |
| 0005 | ntdll: Make native code executable through the host hooks on iOS | `virtual.c`: the policy (§2), image loading fast path (§3), `STATUS_DYNAMIC_CODE_BLOCKED`, W^X fault flip off |
| 0006 | ntdll: Add `__wine_winios_jit_alloc/free/host_page_size` for box64ec | PE exports (`loader.c`, `ntdll.spec`), unix calls (`unixlib.h`, `unix/loader.c`), JIT pool views (§5) |

Build: `scripts/build-wine-ios.sh` now knows the series chain (`ios-build` → `inproc-server` → `m2-integrate`);
`--apply-patches [--series=…]` recreates the branches from `patches/wine/*` on a fresh `wine-12.0-rc3`
checkout. Verified: applying the three series to a clean `wine-12.0-rc3` worktree gives a tree identical
to the branch (tree `81652d1a`). Every commit compiles `ntdll.so` on its own (0 warnings); the whole
tree builds (§7).

## 2. Executable memory: the model

Device rules (M1, `jit-protocol.md` §2.1): a page runs code only if it was never touched, was made
r-x, and was then written once by the debugger ("primed"). After that it is written through an RW
alias. A page that was ever touched while RW can't be primed in place — it has to be replaced by
fresh pages and its contents copied back (move-and-copy, which `wi_jit_make_executable_at` does).

**Which memory needs host `PROT_EXEC`.** Only native code. New per-view flag `VPROT_NATIVE_CODE`:
- images whose machine is ARM64 or that are hybrid (ARM64EC / ARM64X: `pe_image_info.is_hybrid`) —
  i.e. all of Wine's own DLLs, box64ec.dll, ARM64 exes;
- `NtAllocateVirtualMemory[Ex]` with `MEM_EXTENDED_PARAMETER_EC_CODE`, and every allocation in a
  native ARM64 process (`!is_arm64ec()`);
- the JIT pool blocks (§5).

Everything else is x86-64 guest memory: box64ec reads guest code as data, so a guest
`PAGE_EXECUTE_*` page simply never gets `PROT_EXEC` on the host (Windows still sees the protection it
asked for). This is what makes the common case — x64 apps with their own JITs — cheap: no priming,
no debugger involvement.

**Per host page (16 KB)** the wanted host protection is still the union of the four 4 KB Windows
protections (Wine's existing 4 KB-in-16 KB bookkeeping is unchanged: `pages_vprot` stays per 4 KB,
`get_host_page_vprot()` makes the union). `mprotect_range()` has an iOS version that applies it:

| wanted (native view) | page not primed | page primed |
|---|---|---|
| r-x | **prime** (hook; move-and-copy if touched) | nothing |
| rw- / rwx | `mprotect` (X dropped: writable wins) | **unprime**: copy out, fresh RW pages, copy back; no longer executable |
| r-- / --- | `mprotect` | stays r-x (readable; un-priming would cost a re-prime) |

Primed ranges are tracked in `winios.c` (sorted, merged) and forgotten whenever ntdll unmaps or
replaces the pages (`unmap_area`, decommit, placeholders, `map_fixed_area`, file mmaps). JIT pool
views and `VPROT_SYSTEM` views are never touched by `mprotect_range`.

**Writable wins** on a host page that mixes native code and writable data: such a page can't run code
while it is writable. When the data goes back to read-only, the page is primed again (move-and-copy),
which works while the debugger is attached. Wine's own DLLs (64 KB section alignment) never mix.
box64ec.dll (4 KB alignment) does: its `.hexpthk` code shares a host page with the start of `.rdata`
(IAT, hybrid metadata), so the loader's IAT binding and `arm64ec_update_hybrid_metadata` cost one
unprime + re-prime of that page each. Recommendation for the Box64 build: link with
`-Wl,--section-alignment=0x4000` (or 0x10000) so code never shares a host page with data.

**Failure = `STATUS_DYNAMIC_CODE_BLOCKED`** (Windows' arbitrary-code-guard status; apps handle it):
- native `PAGE_EXECUTE_READWRITE`/`EXECUTE_WRITECOPY` (allocation or protection change);
- native execute request while `jit_available()` is false and the range isn't already primed;
- priming failed (hook returned NULL). `NtAllocateVirtualMemory` deletes the view again in that case
  instead of returning non-executable memory.

**Placement.** Native images and native executable allocations are limited to < 64 GB (the JIT
protocol's address encoding).

**Disabled:** the macOS W^X "fault flip" (`is_write_exec_fault` → FALSE). Flipping a page between rw-
and r-x on faults can't work on iOS. A write fault on a primed page / exec fault on an unprimed native
page is an ordinary access violation.

### Already-written data made executable (VirtualProtect `PAGE_EXECUTE_READ` on own data)
Implemented: this is the "prime, touched" cell above. `winios_prime` first makes the range readable,
then the hook moves the touched pages aside, maps fresh ones, makes them r-x, has the debugger prime
them and copies the contents back through the alias (one memcpy). Contents are preserved. Needs the
debugger attached. Making it writable again unprimes it (copy), and so on: each RW→RX round trip
costs one prime (~1 ms per 16 KB page over USB). Only native processes / EC-code allocations do this;
x64 apps never reach it.

## 3. PE images (fast path)

`map_image_into_view()` for a `VPROT_NATIVE_CODE` view (`winios_prime_image` + `image_writer`):
1. The view is freshly mapped (`map_view` never gives `PROT_EXEC` and the pages are untouched).
2. The header is `pread` into a temporary buffer; the host-page ranges of all executable sections
   (shared-writable sections excluded) are computed, sorted and merged ("runs").
3. **Before anything is written**, each run goes through `jit_make_executable_at` (fresh pages: just
   r-x + prime). The returned RW aliases are kept in the writer.
4. The normal mapping code runs, but every write that falls into a run goes through the alias:
   header and section data are `pread` through the alias instead of `mmap`/`read` into the target
   (`image_pread`/`image_memset`, split at run boundaries); BSS clearing, ARM64X fixups
   (`apply_arm64x_relocations`), base relocations (`process_relocation_block`) and the `ImageBase`
   header update use `image_wptr()`. Sections outside runs are still `mmap`ed from the file.
5. **All relocations happen here**: not only the server's dynamic base, but also any image that didn't
   land at its preferred base (Wine's DLLs all have base 0x180000000, so most are relocated). The header
   `ImageBase` is updated, so the PE loader's `perform_relocations` / `virtual_relocate_module` see
   nothing left to do and never need to write code pages.
6. Gaps between sections are set read-only first (they'd otherwise keep the view's initial RWX
   protection and make a code host page "writable").
7. Runs are flushed (`jit_flush`) and the aliases released (`jit_release_alias`). The final
   `set_vprot` calls find the code pages already primed and leave them alone.

If `jit_available()` is false or a prime fails, the load fails with `STATUS_DYNAMIC_CODE_BLOCKED` and
an ERROR log line naming the image. Pure x64 images take the unchanged upstream path (no priming).

## 4. KUSER_SHARED_DATA

- **Address: `0x7_FFFE_0000`** (`WINE_USER_SHARED_DATA_ADDRESS` in `include/wine/winios.h`, also
  `WINIOS_USD_ADDRESS`). That is the Windows address + `WINIOS_USD_GUEST_DELTA` = `0x7_8000_0000`:
  same low 32 bits, 64 KB aligned, ≈ 32 GB, below the 64 GB JIT limit and away from the dyld shared
  region and PE bases. Non-iOS builds keep `0x7ffe0000`.
- Users switched to the constant: ntdll PE (`thread.c`, which feeds `time.c`, `exception.c`,
  `signal_arm64*.c`), ntdll Unix (`virtual.c`), kernel32 (`process.c`, `sync.c`), kernelbase
  (`memory.c`, `sync.c`), win32u (`message.c`). Checked in the binaries: `GetTickCount64` in
  kernelbase loads from `0x7fffe0320`; ntdll's `user_shared_data` initialiser is `0x7fffe0000`.
- `virtual_init()` reserves the 64 KB at that address before any other allocation and aborts with a
  message if it can't (the PE side has the address compiled in). It logs
  `KUSER_SHARED_DATA at 0x7fffe0000` through the log hook. The rest is unchanged: the view is created in
  `virtual_alloc_first_thread_data()` and the server's USD section mapped over it in
  `virtual_map_user_shared_data()`.
- Not changed (not built for iOS or not executed natively): `ntoskrnl.exe/instr.c` (x86-64 only),
  `signal_x86_64.c`/`signal_i386.c`, `winternl.h INTERNAL_TS_ACTIVE_CONSOLE_ID` (unused).

**What box64ec must do (Box64 change, not done here):** x86-64 guest code reads the Windows address
directly. Wine's own example: the ARM64EC ntdll's x64 syscall thunks (`EXP+#Nt*`, `include/wine/asm.h`
`__arm64ec_x64__`) do `testb $1, 0x7ffe0308`; the byte pattern is fixed because Chromium checks it.
Inlined `GetTickCount`/`QueryInterruptTime` in MSVC CRTs, games and Chromium do the same. box64ec has
to redirect guest data accesses to `[0x7ffe0000, 0x7ffe1000)` by `+0x780000000` (`WINIOS_USD_GUEST_DELTA`)
in its address translation (interpreter memory accessors and the dynarec's address generation for
absolute/`disp32` operands — a fault-and-fixup in the SIGSEGV path is the cheap first version, since
these reads fault: nothing can be mapped below 4 GB). Box64's copy of `winios.h`
(`vendor/box64/wine/include/wine/winios.h`) should get the `WINIOS_USD_*` constants from Wine's
`include/wine/winios.h`. Native third-party ARM64 code reading 0x7ffe0000 stays unsupported (it needs
x18 anyway).

## 5. JIT pool exports for box64ec

`__wine_winios_jit_alloc(size, &rx, &rw)`, `__wine_winios_jit_free(rx)`, `__wine_winios_host_page_size()`
are exported from ntdll.dll (`-arch=win64`, so both the aarch64 and the arm64ec halves of the ARM64X
DLL) and call the Unix side through ntdll's unix-call table. Against `box64ec-port.md` §3:

| Contract point | Implementation |
|---|---|
| 1. size rounded to host page; host-page aligned; `rx + size <= 64 GB` | rounded in ntdll; alignment and limit checked, block returned to the app and `STATUS_NO_MEMORY` otherwise |
| 2. constant `rw - rx` | first block sets the delta; a block with a different delta is refused (`STATUS_NO_MEMORY`, logged) |
| 3. zero-filled, pre-primed | the app's pool is primed (`wi_jit_init`); ntdll `memset`s through rw and flushes rx |
| 4. committed `MEM_PRIVATE` `PAGE_EXECUTE_READ` view, EC bitmap, faults like EC code, growable function tables | view with `VPROT_JIT_POOL\|VPROT_NATIVE_CODE`; in an x64 process `commit_arm64ec_map` + `set_arm64ec_range`; so `NtQueryVirtualMemory`, the dispatcher (`is_emulated_code`) and `RtlAddGrowableFunctionTable` treat it as ARM64EC code |
| 5. rw never handed out via Nt* APIs | rw is never registered; the rx view refuses `NtFreeVirtualMemory`, `NtProtectVirtualMemory` and commits; ntdll never unmaps its memory |
| 6. no Notify callbacks, thread safe | done in the Unix side under `virtual_mutex`, no emulator callbacks |
| 7. `STATUS_SUCCESS` / `STATUS_NO_MEMORY` / `STATUS_DYNAMIC_CODE_BLOCKED`, NULL outputs on failure | no hooks / no `jit_alloc` hook / `WINIOS_JIT_UNAVAILABLE` → `STATUS_DYNAMIC_CODE_BLOCKED` |
| `__wine_winios_host_page_size` | ntdll's host page size (sysconf, checked against the hook): 16384 on iOS |

On non-iOS builds the exports exist too and return `STATUS_DYNAMIC_CODE_BLOCKED` (no hooks), so
box64ec falls back to its interpreter there; the previous plan of an RWX fallback on macOS Wine needs
box64ec to treat "export present but blocked" as "try RWX" if wanted.

## 6. The first device run should exercise

App side (`ntdll-host-hooks.md`): hooks set before `__wine_main`, `wi_jit_init` before it, **debugger
attached for the whole run** (no `wi_jit_detach`). Suggested `WINEDEBUG=err+all,warn+virtual,+module`
for the first run (`+virtual` too if it fails; it logs every prime/unprime).

1. Log lines from ntdll's hooks: `host hooks v1: jit_alloc yes, jit_available yes` and
   `KUSER_SHARED_DATA at 0x7fffe0000`. If the latter aborts, something else took 32 GB: check
   `vmmap`.
2. ntdll.dll / kernel32 / kernelbase / ucrtbase load: `+module` shows `relocating … dynamic base` for
   each (all are based at 0x180000000), `+virtual` shows `primed …(image)` runs. Count `jit_make_executable_at`
   calls and the priming time (expected ~1 ms per 16 KB page over USB; ntdll's code is a few MB).
3. **ARM64 `hello.exe`** (native ARM64 process): prints. This exercises the image fast path only.
4. An x64 `hello.exe` with box64ec.dll as `xtajit64`: box64ec.dll itself is primed as an ARM64EC image
   (watch for the `write+exec requested for native code` warning on its `.hexpthk` page during import
   binding, followed by a re-prime); `__wine_winios_jit_alloc` returns blocks with a constant delta
   (`+virtual` traces them); with `BOX64_DYNAREC=0` no JIT alloc happens at all. Expect the guest USD
   read in the x64 syscall thunk to fault until box64ec redirects it (§4).
5. Error paths: run once without the hooks (expect `no host hooks set` and a clean
   `STATUS_DYNAMIC_CODE_BLOCKED` load failure for ntdll.dll, not a crash), and once after
   `wi_jit_detach` (same, for every DLL loaded afterwards).
6. Measure: total priming time and resident memory after startup (primed pages are resident).

## 7. Verification on the Mac

| What | Result |
|---|---|
| `scripts/build-wine-ios.sh -j6` (whole tree, iOS) | ✅ "Wine build complete.", 0 errors (incremental: 1 min 42 s; every DLL relinks against the new `libntdll.a`) |
| `make dlls/ntdll/ntdll.so` at each of the 6 commits | ✅ builds, 0 warnings |
| exports | `ntdll.so`: `___wine_winios_set_host_hooks`. `ntdll.dll` (ARM64X): `__wine_winios_jit_alloc/free/host_page_size` in both the native and the hybrid (ARM64EC) export tables (`llvm-readobj --coff-exports`) |
| KUSER address in binaries | ✅ kernelbase `GetTickCount64`: `mov x8, #0x7fffe0000`; ntdll `user_shared_data` = `0x7fffe0000` |
| patch chain → branch tree | ✅ identical (`81652d1a`) |
| `tests/ntdll-winios/run.sh` (host, macOS arm64) | ✅ 25 checks: hook table validation (bad size/version/missing hooks, too late), 20,000 random add/remove ops on the primed-range list against a bitmap model, prime of touched pages with contents preserved + code written through the alias runs, unprime keeps contents and makes the page writable, re-prime of written data, failure path (hook refuses → logged, not recorded). Uses a Mac stand-in for `wi_jit_make_executable_at` (move-and-copy + `vm_remap` alias). |
| `virtual.c` policy on a real device | ❌ not run (needs the App side and the phone) |

## 8. Known gaps / open issues

1. **Detaching ends native loading.** After `wi_jit_detach`, every native DLL load and every native
   `VirtualProtect(PAGE_EXECUTE_*)` fails (`STATUS_DYNAMIC_CODE_BLOCKED`). Fixes, later: a pre-primed
   image arena (load relocatable DLLs into primed pool pages, swap data pages for fresh RW pages), or
   signed-code remapping of Wine's DLL code (`M2-signed-code-results.md`), which needs no debugger.
2. **Mixed host pages** (native code + writable data in one 16 KB page): writable wins, so such code
   can't run while the data is writable. Fine for Wine's DLLs; costs re-primes for box64ec.dll (fix:
   16 KB section alignment, §2); third-party 4 KB-aligned ARM64EC images with `.text` next to `.data`
   would break.
3. **Native RWX** is refused (`STATUS_DYNAMIC_CODE_BLOCKED`). Native ARM64/ARM64EC JITs in Windows
   apps (rare; x64 JITs are fine) don't work. Hotpatching native images with
   `PAGE_EXECUTE_READWRITE` is refused; `PAGE_READWRITE` + restore works (re-prime) while attached.
4. **Protection not enforced on primed pages:** `PAGE_NOACCESS`/`PAGE_GUARD`/`PAGE_READONLY` on a primed
   page leaves it r-x on the host (keeping it executable is worth more than the fault). Guard pages
   inside native code are unusual.
5. Native file mappings with execute (non-image `SEC_COMMIT` sections mapped executable in a native
   process) are not primed (exec dropped). Shared writable image sections next to code: warning, code
   on that page won't run.
6. Each prime/unprime runs with `virtual_mutex` held and may take a second or more (lazy priming,
   big images): other threads' page faults wait. Acceptable at startup; watch for stalls.
7. Primed memory is resident (one dirty byte per page plus the code itself); images' code is no longer
   file-backed. Memory budget: ~6 GB.
8. box64ec still has to redirect guest KUSER accesses (§4) and update its copy of `winios.h`.
9. `TASK_VM_INFO.max_address` is assumed to reflect the iOS map size (it does on macOS: 0x7ffffe000000);
   not yet checked on the device. Fallback is 64 GB. The ARM64EC code map reserves 4 GB of address
   space top-down (upstream behaviour), which is fine in a ≥ 64 GB map.
10. Untested on device: everything in §2–§5 beyond what the host test covers (the range list and the
    prime/unprime helpers). `virtual.c`'s policy has only been compiled.
