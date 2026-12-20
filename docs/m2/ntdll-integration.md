# M2: ntdll on the iOS memory model (host hooks, executable memory, JIT exports, KUSER)

Status: 2026-12-20. Branch `winios/m2-integrate` in `vendor/wine` (on top of `winios/m2-merge`),
10 commits, exported to `patches/wine/m2-integrate/0001…0010`. Builds for iOS. The first device run
(`first-device-run.md` §5, 64 KB-aligned hello with two local hacks) printed "hello from aarch64";
commits 0007–0010 fix the blockers it found (§6 there: 1, 2, 3, 6). **Those fixes have not run on the
device yet.** The app-side contract is in `ntdll-host-hooks.md` (hook table **version 2**).

## 1. Commits

| # | Commit | What |
|---|---|---|
| 0001 | include: Add the WiniOS host hooks interface for ntdll | `include/wine/winios_host.h`: the table the app passes to `__wine_winios_set_host_hooks()` |
| 0002 | ntdll: Move KUSER_SHARED_DATA to 0x7fffe0000 on iOS | `include/wine/winios.h` (`WINE_USER_SHARED_DATA_ADDRESS`, `WINIOS_USD_*`); ntdll PE+Unix, kernel32, kernelbase, win32u; reserved in `virtual_init()` (address superseded by 0007) |
| 0003 | ntdll: Use the real address space limit on iOS | `get_host_addr_space_limit()` asks `TASK_VM_INFO.max_address` (0x80_0000_0000 on the device) instead of assuming macOS's 128 TB |
| 0004 | ntdll: Add the WiniOS host hooks and primed range tracking | new `dlls/ntdll/unix/winios.c`: hook storage + validation, the sorted list of primed host-page ranges, prime helpers, `winios_log` |
| 0005 | ntdll: Make native code executable through the host hooks on iOS | `virtual.c`: the policy (§2), image fast path (§3), `STATUS_DYNAMIC_CODE_BLOCKED`, W^X fault flip off |
| 0006 | ntdll: Add `__wine_winios_jit_alloc/free/host_page_size` for box64ec | PE exports (`loader.c`, `ntdll.spec`), unix calls, JIT pool views (§5) |
| 0007 | ntdll: Move KUSER_SHARED_DATA to 0x707ffe0000 on iOS | device blocker 1: 0x7_fffe_0000 is inside the dyld shared region (§4) |
| 0008 | ntdll: Take the executable address limit from the host and keep data above it | blocker 6 / architecture: hooks v2 `exec_address_limit`; native code below it, everything else above it (§2.4) |
| 0009 | ntdll: Don't use the server's image ASLR addresses on iOS | blocker 2: no server map addresses (they're outside the iOS map); main EXE may be not-at-base (§3.1) |
| 0010 | ntdll: Keep mixed code/data host pages executable and emulate their stores on iOS | blocker 3: 4 KB-aligned images; persistent aliases, store emulation in the SIGSEGV handler (new `unix/winios_store.c`), `munmap` before replacing primed pages (§2.2) |

Build: `scripts/build-wine-ios.sh` knows the series chain (`ios-build` → `inproc-server` → `m2-integrate`);
`--apply-patches [--series=…]` recreates the branches on a fresh `wine-12.0-rc3` checkout. Verified:
applying the three series to a clean `wine-12.0-rc3` worktree gives a tree identical to the branch
(tree `a3ea13c6`). Every commit compiles `ntdll.so` on its own (0 warnings); the whole tree builds (§7).

## 2. Executable memory

Device rules (M1, `jit-protocol.md` §2.1, `first-device-run.md`): a page runs code only if it was never
touched, was made r-x, and was then written once by the debugger ("primed"); afterwards it is written
through an RW alias. A page that was touched while RW can't be primed in place: it is moved aside,
fresh pages are primed and the contents copied back (move-and-copy, done by `wi_jit_make_executable_at`).
New from the device: **`mmap(MAP_FIXED)` over primed pages fails with `EPERM`**, so primed pages can
never be replaced in place, only unmapped.

### 2.1 Which memory needs host `PROT_EXEC`
Only native code. Per-view flag `VPROT_NATIVE_CODE`:
- images whose machine is ARM64 or that are hybrid (ARM64EC / ARM64X, `pe_image_info.is_hybrid`):
  Wine's own DLLs, box64ec.dll, ARM64 EXEs;
- `NtAllocateVirtualMemory[Ex]` with `MEM_EXTENDED_PARAMETER_EC_CODE`, and every allocation in a
  native ARM64 process (`!is_arm64ec()`);
- the JIT pool blocks (§5).

x86-64 guest memory never gets `PROT_EXEC` on the host (box64ec reads guest code as data); Windows still
sees the protection it asked for. x64 apps with their own JITs therefore need no priming at all.

### 2.2 Per host page (16 KB): the policy
The wanted host protection is the union of the four 4 KB Windows protections (Wine's 4 KB-in-16 KB
bookkeeping is unchanged). The iOS `mprotect_range()`:

| host page | action |
|---|---|
| not primed, union executable (native view) | **prime** (hook; move-and-copy if touched). Also when the union is writable too: **executable wins** |
| primed | **nothing, ever**: it stays r-x. Writable 4 KB pages on it get their stores emulated (below); no-access/guard/read-only aren't enforced on it |
| otherwise | `mprotect` |

The RW alias returned by each prime is **kept** while the pages stay primed. When ntdll unmaps or
replaces pages (`unmap_area`, decommit, placeholders, `map_fixed_area`, file mmaps), primed ones are
`munmap`ed first and their aliases released (`jit_release_alias`), because `MAP_FIXED` over them fails.

**Store emulation (commit 0010).** A store to a primed page faults. `segv_handler` (after
`virtual_handle_fault`) calls `winios_emulate_store()` (`unix/winios_store.c`): it decodes the A64
instruction at PC — STR/STUR/STRB/STRH in every addressing mode (unsigned imm, unscaled, pre/post-index
with writeback, register offset LSL/UXTW/SXTW/SXTX), GPR and FP/SIMD (B…Q), STP/STNP (W/X/S/D/Q),
STLR/STLLR, STXR/STLXR/STXP (status 0), CAS, LSE atomics (LDADD/CLR/EOR/SET/SMAX/SMIN/UMAX/UMIN, SWP)
and DC ZVA — and hands the bytes to `virtual_winios_write()`. That checks that every 4 KB page the store
touches is committed, not guard, and writable in its *Windows* protection, writes through the alias
(parts on ordinary writable pages directly), clears write-watch bits, flushes the icache if a 4 KB page
is executable, and the instruction is skipped. Anything else (a load, an unknown store form, a
read-only 4 KB page) falls through to the normal access violation. All emulated stores are serialized
by one lock, so emulated atomics are atomic among themselves (every store to such a page is emulated).
This covers both Windows code (CRT `.data`, the loader binding the IAT, security cookies, ARM64EC
hybrid metadata) and Wine's Unix-side stores into PE memory.

**Trade-off: persistent alias + emulation vs. a "data shadow".**
- *Alias + emulation (chosen):* exact Windows semantics for every address, no layout change, no
  writes lost, works after the debugger detaches (aliases stay mapped; nothing new needs priming).
  Cost: every store to a writable 4 KB page that shares a 16 KB host page with code is a fault (a few
  µs without debugger; **while a debugger is attached each one is a round trip through it**). Fine for
  IAT binding and CRT bookkeeping (hello: a few dozen faults); bad for a hot `.data` variable in a tiny
  4 KB-aligned EXE (its whole `.data` may sit next to `.text`). Kernel writes (`read()` into such a
  buffer) don't fault but return `EFAULT`, so Unix-side syscalls targeting those pages fail.
- *Data shadow (not chosen):* give the writable 4 KB pages their own fresh RW host page and redirect
  accesses — impossible without moving them to another address (one virtual address can only have one
  mapping), i.e. relocating sections inside an image, which breaks RVAs, `.pdata`, and any code that
  computes addresses. Feasible only as a build-time fix: link with ≥ 16 KB section alignment
  (`-Wl,--section-alignment,0x4000`), as `hello-aarch64-64k.exe` and Wine's own DLLs (64 KB) do.
- Recommendation: keep emulation as the correctness path; ship WiniOS-built native binaries
  (box64ec.dll!) with 16 KB+ section alignment so they never hit it.

**Writable + executable requested explicitly** (native `PAGE_EXECUTE_READWRITE`/`WRITECOPY`
allocation or protection change) is still refused with `STATUS_DYNAMIC_CODE_BLOCKED`: it would work
through emulation, but a JIT writing code that way would fault on every store; failing lets such apps
fall back (Windows' arbitrary-code-guard status).

Also `STATUS_DYNAMIC_CODE_BLOCKED`: native execute request while `jit_available()` is false and the range
isn't already primed, or priming failed (`NtAllocateVirtualMemory` deletes the view again).

**Disabled:** the macOS W^X fault flip (`is_write_exec_fault` → FALSE).

### 2.3 Already-written data made executable (VirtualProtect `PAGE_EXECUTE_READ` on own data)
The "not primed, executable" case: `winios_prime` makes the range readable, the hook moves the touched
pages aside, primes fresh ones and copies the contents back. Contents preserved; needs the debugger.
Making it writable again keeps it r-x; stores are then emulated.

### 2.4 Placement: the exec address limit (commit 0008)

Facts (device, iOS 27.0.1, no extended-VA entitlement; `first-device-run.md` §4 run 4):
the map ends at 0x80_0000_0000; 0x1_8000_0000–0x70_0000_0000 is the dyld shared region plus kernel
reservations; free space is the app's own ~2 GB (0x1_0000_0000–0x1_8000_0000, shared with malloc,
stacks and the wi_jit pool) and 0x70_0000_0000–0x80_0000_0000 (64 GB). StikDebug's `universal.js`
encodes addresses in 36 bits, so **primed memory must be < 64 GB**, i.e. in the app's 2 GB. Our Mac
lldb server has no such limit.

Design:
- Hooks v2 `exec_address_limit`: exclusive upper bound of primeable addresses. 0 / v1 table → 64 GB;
  `(size_t)-1` → no limit. Logged at startup (`host hooks v2: … exec limit 0x…`).
- **Below the limit:** native images (`map_image_view` caps `limit_high`), native executable
  allocations (`allocate_virtual_memory` caps `limit_high`), JIT pool blocks (checked). These use Wine's
  normal reserved-area allocator; `virtual_init`'s `reserve_area` already reserves the free holes below
  8 GB, i.e. the rest of the app's 2 GB, so Wine owns that space for native code.
- **Above the limit:** every other new view (data, heaps, stacks, TEBs, x86-64 images, native-process
  data allocations) when no fixed base is requested: `winios_map_data_area()` does `mmap(hint = limit)`
  and the kernel returns the first fit above it (0x70_…). If that fails (no room, or no limit) the normal
  placement is used. Fixed-base requests (e.g. an EXE's preferred base 0x1_4000_0000) are unchanged.
- With the limit unlimited (Mac lldb), nothing is diverted; native code can go anywhere. (`wi_jit` itself
  also refuses ≥ 64 GB today; the app has to relax that too when it passes `(size_t)-1`.)
- Consequence: native code + the JIT cache must fit into ~1.5 GB with StikDebug. Native-process
  allocations made RW first and executable later (ARM64 JITs) land above the limit and get
  `STATUS_DYNAMIC_CODE_BLOCKED`; EC code via `MEM_EXTENDED_PARAMETER_EC_CODE` and box64ec's pool are fine.
- Widening StikDebug's encoding (9 hex digits / 5-byte JS parsing → 10/… ) would remove the squeeze;
  until then this is the budget.

## 3. PE images

### 3.1 Placement (commit 0009)
The server's image ASLR picks 0x7ff6_0000_0000+ for EXEs and 0x6000_0000_0000+ for DLLs — outside the
iOS map. On iOS ntdll no longer asks for a server map address (`get_image_map_address`); `map_image_view`
tries the preferred base, then any address (native: below the exec limit; others: above it, §2.4).
EXE bases (0x1_4000_0000) are usually free; DLL bases (0x1_8000_0000) are inside the shared region, so
DLLs are relocated. The server reports `STATUS_IMAGE_NOT_AT_BASE` for those; for the main EXE
`virtual_map_main_module` now returns success on iOS (it was treated as "failed to load" → start.exe).

### 3.2 Mapping a native image (fast path)
`map_image_into_view()` for a `VPROT_NATIVE_CODE` view (`winios_prime_image` + `image_writer`):
1. The view is freshly mapped (never `PROT_EXEC`, untouched).
2. The header is `pread` into a buffer; the host-page ranges of all executable sections ("runs") are
   computed, sorted and merged.
3. **Before anything is written**, each run is primed (fresh pages: r-x + prime).
4. The mapping code runs with every write that falls into a run going through the alias: header and
   section data are `pread` through it (sections outside runs are still `mmap`ed from the file); BSS
   clearing, ARM64X fixups, base relocations and the `ImageBase` update use `image_wptr()`.
5. **All relocations happen here** (also for images not at their preferred base); the header
   `ImageBase` is updated, so the PE loader and `virtual_relocate_module` find nothing left to do.
6. Gaps between sections are set read-only first.
7. Runs are flushed; the aliases stay (§2.2) — needed for 4 KB-aligned images, whose IAT/`.data` share
   host pages with code.

If `jit_available()` is false or a prime fails, the load fails with `STATUS_DYNAMIC_CODE_BLOCKED` and an
ERROR log line naming the image. Pure x64 images take the unchanged upstream path.

Test case: `tests/pe-hello/build/hello-aarch64.exe` (4 KB alignment): header, `.text` (0x1000) and
`.rdata` with the IAT (0x2000, IAT at 0x25a8) all sit in host page 0, which is one run; `.data` (0x4000)
is its own host page. IAT binding = emulated stores on page 0.

## 4. KUSER_SHARED_DATA

- **Address: `0x70_7FFE_0000`** (`WINE_USER_SHARED_DATA_ADDRESS` / `WINIOS_USD_ADDRESS` in
  `include/wine/winios.h`) = Windows address + **`WINIOS_USD_GUEST_DELTA` = `0x70_0000_0000`**; same
  low 32 bits, first free 4 GB-aligned slot above the shared region/kernel reservation. Never executable,
  so the 64 GB limit doesn't apply. Non-iOS builds keep `0x7ffe0000`. (0x7_FFFE_0000, the first choice,
  is inside the dyld shared region on iOS 27.)
- Users: ntdll PE (`thread.c` → `time.c`, `exception.c`, `signal_arm64*.c`), ntdll Unix (`virtual.c`),
  kernel32 (`process.c`, `sync.c`), kernelbase (`memory.c`, `sync.c`), win32u (`message.c`). Checked in
  the binaries: kernelbase `GetTickCount64` builds `0x70_7ffe_0320`; ntdll's `user_shared_data` (both
  halves) is `0x707ffe0000`; win32u and kernel32 likewise.
- `virtual_init()` reserves the 64 KB there before anything else and aborts with a message if it
  can't (the PE side has the address compiled in). Logs `KUSER_SHARED_DATA at 0x707ffe0000`. Risk: the
  app's own large `mmap`s also land at 0x70_0000_0000+ (that's where `mmap(NULL, 64 GB)` went); keep
  big app allocations after `__wine_main` has started, or reserve this slot early.

**What box64ec must do (Box64 change):** x86-64 guest code reads the Windows address directly (Wine's
ARM64EC x64 syscall thunks `EXP+#Nt*` do `testb $1, 0x7ffe0308`; MSVC-inlined `GetTickCount`, Chromium,
games). box64ec must redirect guest data accesses to `[0x7ffe0000, 0x7ffe1000)` by
`+WINIOS_USD_GUEST_DELTA` (`0x70_0000_0000`) — in the interpreter's memory accessors and the dynarec's
address generation, or as a first version in its SIGSEGV path (these reads always fault: nothing can be
mapped below 4 GB). The macro names (`WINIOS_USD_WINDOWS_ADDRESS`, `WINIOS_USD_ADDRESS`,
`WINIOS_USD_GUEST_DELTA`, `WINIOS_USD_SIZE`) are stable.

## 5. JIT pool exports for box64ec

`__wine_winios_jit_alloc(size, &rx, &rw)`, `__wine_winios_jit_free(rx)`, `__wine_winios_host_page_size()`:
exported from ntdll.dll (both the native and the ARM64EC export tables), implemented in the Unix side.
Against `box64ec-port.md` §3:

| Contract point | Implementation |
|---|---|
| 1. size rounded to host page; host-page aligned; `rx + size` below the limit | rounded in ntdll; alignment and `exec_address_limit` checked, block returned to the app and `STATUS_NO_MEMORY` otherwise |
| 2. constant `rw - rx` | first block sets the delta; a different delta is refused (`STATUS_NO_MEMORY`, logged) |
| 3. zero-filled, pre-primed | the app's pool is primed (`wi_jit_init`); ntdll `memset`s through rw and flushes rx |
| 4. committed `MEM_PRIVATE` `PAGE_EXECUTE_READ` view, EC bitmap, faults like EC code, growable function tables | view with `VPROT_JIT_POOL\|VPROT_NATIVE_CODE`; in an x64 process `commit_arm64ec_map` + `set_arm64ec_range` |
| 5. rw never handed out via Nt* APIs | rw is never registered; the rx view refuses free/protect/commit; ntdll never unmaps it |
| 6. no Notify callbacks, thread safe | Unix side under `virtual_mutex` |
| 7. status codes, NULL outputs on failure | no hooks / no `jit_alloc` / `WINIOS_JIT_UNAVAILABLE` → `STATUS_DYNAMIC_CODE_BLOCKED` |

On non-iOS builds the exports exist and return `STATUS_DYNAMIC_CODE_BLOCKED` (no hooks).

## 6. The next device run should exercise

App: hooks v2 (or v1) set before `__wine_main`, `wi_jit_init` before it, debugger attached for the
whole run. `WINEDEBUG=err+all,warn+all,+module,+loaddll` (+`+virtual` for prime/emulation traces).
1. `host hooks v2: … exec limit 0x1000000000` and `KUSER_SHARED_DATA at 0x707ffe0000`.
2. **Stock `hello-aarch64.exe` (4 KB alignment)**: loads at 0x1_4000_0000 (preferred base, no
   relocation), `winios_prime_image … 1 code run(s) primed`, IAT binding via emulated stores
   (`+virtual`: `… mixes code and writable data; writes will be emulated`), prints, exits. No
   `dropping exec` / `can't replace` lines any more.
3. A dynamic-base EXE that can't get its base (e.g. place something at 0x1_4000_0000 first): runs
   instead of falling back to start.exe.
4. Wine DLLs: relocated into 0x1_0000_0000–0x1_8000_0000; heaps/stacks/TEBs at 0x70_…+ (`+virtual`:
   `got mem above the exec limit`). Watch how much of the app's 2 GB is left after startup.
5. x64 hello with box64ec.dll: JIT blocks below 64 GB, constant delta; guest USD reads fault until
   box64ec redirects them (§4).
6. Error paths: no hooks / after `wi_jit_detach` → clean `STATUS_DYNAMIC_CODE_BLOCKED` for native loads.
7. Unloading a native DLL (FreeLibrary) and loading it again: exercises munmap-before-replace (§2.2).

## 7. Verification on the Mac

| What | Result |
|---|---|
| `scripts/build-wine-ios.sh -j6` (whole tree, iOS) | ✅ "Wine build complete.", 0 errors |
| `make dlls/ntdll/ntdll.so` at each of the 10 commits | ✅ builds, 0 warnings |
| exports | `ntdll.so`: `___wine_winios_set_host_hooks`. `ntdll.dll` (ARM64X): the three `__wine_winios_*` in both export tables |
| KUSER address in binaries | ✅ `0x70_7ffe_0000` in ntdll (both halves), kernel32, kernelbase, win32u |
| patch chain → branch tree | ✅ identical (`a3ea13c6`) |
| `tests/ntdll-winios/run.sh` → `test` (winios.c) | ✅ 30 checks: hook table v1/v2 validation, exec limit, 20,000 random ops on the primed-range list vs a bitmap model, prime of touched pages (contents kept, code via alias runs), alias kept and looked up, forget unmaps + releases aliases, prime of written data, failure path |
| `tests/ntdll-winios/run.sh` → `store_test` (winios_store.c) | ✅ 21 checks, **64 real faulting stores** on an r-x page emulated through a `vm_remap` alias: STR/STRB/STRH/STR w, STUR, pre/post-index writeback, register offset LSL/SXTW, STP x/w/q, STR q/d/s, STNP, LDXR/STXR loop, STLR, LDADD, SWP, CAS hit/miss, DC ZVA, compiler-generated memset/memcpy/struct copy |
| `virtual.c` policy on a real device | ❌ not yet with commits 0007–0010 |

## 8. Known gaps / open issues

1. **Detaching ends native loading.** After `wi_jit_detach`, new native DLLs and native
   `VirtualProtect(PAGE_EXECUTE_*)` fail (`STATUS_DYNAMIC_CODE_BLOCKED`). Already-loaded images keep
   working, including emulated stores (aliases stay mapped). Later: pre-primed image arena or signed-code
   remapping (`M2-signed-code-results.md`).
2. **The 64 GB squeeze** (§2.4): with StikDebug, all native code + the JIT cache share the app's ~2 GB.
3. **Store emulation cost** on mixed pages (§2.2), especially while the debugger is attached; kernel
   writes into such pages return `EFAULT`. SIMD multi-structure stores (ST1–ST4), STGP/MTE and CASP are
   not emulated (→ access violation).
4. **Protection not enforced on primed pages** (no-access, guard, read-only).
5. Native RWX is refused; native ARM64/ARM64EC JITs in apps don't work (x64 JITs are fine).
6. Native file mappings with execute (non-image sections) aren't primed. Shared writable image sections
   next to code: warning, the code on that page won't run.
7. Priming runs with `virtual_mutex` held and can take a second or more.
8. Primed memory is resident; image code is no longer file-backed.
9. box64ec: guest KUSER redirect (§4); link box64ec.dll with ≥ 16 KB section alignment (its `.hexpthk`
   shares a host page with the IAT — works now, but every IAT store is an emulated fault).
10. `munmap` of primed pages (instead of `MAP_FIXED` over them) is the assumption behind unloading and
    re-mapping; the EPERM was observed for `MAP_FIXED`, `munmap` itself is untested on the device.
11. Unix-side `try_map_free_area … 0x100000000` (first-device-run blocker 5) not investigated.
