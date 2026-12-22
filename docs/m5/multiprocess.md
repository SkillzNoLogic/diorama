# M5: several Windows processes inside one iOS process (design)

Author: Multi-process-design, night of 2026-12-21. Companion: `docs/m5/steam.md` (Steam-scout, what
Steam needs). Nothing here ran on the phone (the phone was off limits tonight).

Labels used below:
- **Mac only**: measured tonight on the Mac (macOS 27.3, arm64, 16 KB pages), not on iOS.
- **Reasoning**: read from the code or from other projects, not tested.
- **Device fact**: measured on the iPhone earlier (cited doc).

---

## 0. Summary

| Approach | What it is | Helps Steam? | Isolation | Testable on the Mac | Effort | Verdict |
|---|---|---|---|---|---|---|
| **A. One copy of the unix libraries per Windows process** | `ntdll.so`, `win32u.so`, drivers copied N times in the bundle under per-copy install names; each copy is one Windows process; all share one in-process wineserver and one address space | yes (steam.exe + webhelper + game as real Windows processes), if the shared address space and memory fit (§4.1, §4.7) | none against memory corruption; Windows-level crashes are isolated | **yes: prototype works (Mac only, §6)** | first useful step about 1.5 weeks; launcher + game on the phone about 4 weeks; Steam at least 6 to 9 weeks, depending on `steam.md` (§7) | **recommended** |
| B. Make ntdll multi-instance | one `ntdll.so`, all of its globals moved into a per-process context struct | yes | same as A | yes | XL: about 640 writable globals in the unix libraries (§2.1) plus every access to them; permanent rebase pain against upstream | rejected: A gives the same result with almost no Wine changes |
| C. "Exec-style" CreateProcess | end the parent Windows process, start the child in its place | **no**: steam.exe, the web helper and the game run at the same time | n/a | yes | S, but only on top of A's teardown work (MP-1) | not a separate path: falls out of A (a launcher that exits just frees its slot) |
| D1. Child as threads with a fake process identity | the child's code runs inside the parent's ntdll | no | none | yes | this is B in disguise | rejected |
| D2. iOS app extension processes | real extra iOS processes launched by the app (`NSExtension` private API, as LiveContainer does) | maybe: own address space, own memory limit, real isolation | real | **no** (phone only) | spike S (1 to 2 days on the phone); full path L to XL (display, files, JIT, server without task ports) | **spike it early** (D0 in §7) as the fallback if A's shared address space or memory is too small for Chromium |
| D3. BrowserEngineKit processes | Apple's API to spawn web content / GPU / network processes, with JIT | yes | real | no | n/a | rejected: restricted entitlement (EU browser apps), not available to sideloaded free-team apps |
| D4. Run helper programs in-process | `rundll32`, `regsvr32`, `cmd /c start`, `start.exe` handled as calls in the parent | no | n/a | yes | S each | small add-on for installers, not a mechanism |

**Recommended path:** A, in the phases of §7. The smallest useful step is **MP-1: a Windows process can
end without ending the app, and a new one can start in the same app run** (no restart between runs).
Then **MP-2/MP-3: CreateProcess starts the child in the next slot** (launchers, installers, services).
In parallel, one phone day for **D0** (can the app start its own extension processes with JIT?),
because Chromium-based processes (Steam's web helper) may need more address space than A can give.

Tonight's proof (Mac only, `tests/mp-dyld/run.sh`, `tests/mp-proto/run.sh`): in **one Unix process**
with the in-process wineserver, `mp_parent.exe` starts `mp_child.exe` with `CreateProcess`; the child runs
in a second copy of `ntdll.so`; a named event, a named shared section, `ReadProcessMemory`, the child's
exit code and the parent outliving the child all work. A normal session start
(`hello.exe` → `wineboot.exe` → `services.exe` → `winedevice.exe`, drivers with their own unix
libraries) runs as four Windows processes in one Unix process. Per-copy signal routing is required and
was shown to be: without it a handled fault in the parent hangs it; with it the parent's vectored handler
sees the fault. A slot can be reused: three children one after the other ran in the same slot, its
`ntdll.so` unloaded with `dlclose` and loaded fresh each time (the ended processes' memory is not yet
unmapped). GUI processes work too: `SendMessage`, `PostMessage` and `WM_COPYDATA` between two processes,
with `explorer.exe` as a third. The prototype's ntdll diff is 80 lines.

---

## 1. What has to work

- **Steam** (64-bit since Dec 2025): at least `steam.exe`, `steamwebhelper.exe` (Chromium/CEF: browser,
  GPU, renderer, utility processes unless it is run single-process) and the game, running at the same
  time and talking through pipes, shared memory, events and window messages. Details: `docs/m5/steam.md`.
- **Launchers** that start the game and exit, or stay and wait for it.
- **Installers**: setup.exe starting msiexec, a self-extractor starting the real setup, `rundll32`,
  `regsvr32`, services (rpcss, services.exe, msiserver).
- **Wine's own helpers**: `wineboot`, `services.exe`, `winedevice.exe`, `rpcss.exe`, `explorer.exe` (today
  replaced by an in-process desktop thread on iOS), `conhost.exe` for console programs started from a
  console.

Today (`docs/m2/inproc-server.md` §4): `NtCreateUserProcess` returns `STATUS_NOT_SUPPORTED`, and the
program's `exit()` ends the app (since patch 0007 the app catches it and shows an end screen, but it
has to be restarted for the next run).

---

## 2. What is process-global

### 2.1 Unix side: writable globals (census of the iOS build)

Counted with `nm -m` on the iOS objects in `build/wine-ios` (symbols in `__DATA,__data`, `__bss`,
`__common`; local and global; `ltmp` section labels excluded). Function-local statics are included
(`_func.var`). Debug channels (`__wine_dbch_*`) are listed apart because they only hold flags.

| Unix library | Objects | Writable globals | of which debug channels | Others |
|---|---|---|---|---|
| ntdll.so | 25 | 243 | 28 | **215** |
| win32u.so | 46 | 383 | 52 | **331** |
| wineuikit.so (display) | 4 | 24 | 4 | 20 |
| winecoreaudio.so | 5 | 41 | 1 | 40 |
| opengl32.so | 2 | 19 | 2 | 17 |
| winevulkan.so | 2 | 6 | 2 | 4 |
| ws2_32, crypt32, dwrite, dnsapi, winspool | 1 each | 12 | 6 | 6 |
| wined3d, netapi32, secur32 | 1 each | 0 | 0 | 0 |
| **Total** | | **728** | 95 | **633** |

ntdll per file (globals incl. debug channels): virtual 48, loader 34, system 26, file 25, env 24,
server 21, winios 16, winios_store 14, sync 12, thread 10, loadorder 10, debug 10, syscall 8,
signal_arm64 7, process 6, others ≤ 2.

The ones that **define a Windows process** (each must exist once per process):

| Global (file) | What |
|---|---|
| `peb`, `wow_peb`, `main_argc/argv/wargv`, `pid`, `session_id`, locale ids (env.c) | the PEB and process start data |
| `main_image_info`, `main_module`, `pLdrInitializeThunk`, `pKiUserExceptionDispatcher` and the other `pKi*` (loader.c) | the process's main image and the entry points into **its** PE `ntdll.dll` |
| `views_tree`, `view_block_*`, `pages_vprot`, `mem_areas`, `arm64ec_view`, `teb_block`, `teb_list`, `next_free_teb`, `builtin_modules`, `virtual_mutex`, `address_space_start`, `user_space_*` (virtual.c) | the process's whole virtual memory map and TEB allocation |
| `fd_socket`, `fd_cache`, `server_pipe`, `wineserver_port`, `message_port`, `process_exiting` (server.c) | the connection to the wineserver and the handle→fd cache |
| `nb_threads` (thread.c), `keyed_event`, `inproc_sync_cache` (sync.c) | thread count, sync cache |
| `KeServiceDescriptorTable`, `syscall_names` (syscall.c), syscall dispatcher stack pointers (signal_arm64.c) | the syscall tables (win32u adds its own) |
| `exec_ranges`, `signed_ranges`, `alias_ranges`, `host_hooks` (winios.c), `fault_port`, `fault_threads` (winios_store.c) | WiniOS: primed/signed code ranges, store emulation, fault port |
| win32u: `user_driver`, `class_list`, `winproc_array`, `objects` (GDI handle table), `gdi_shared`, `dce_list`, `window_surfaces`, font lists, `thread_data_list`, display caches | user/GDI state of the process |
| wineuikit: `desktop_hwnd`, `event_pipe`, `screen_bits`, `win_data_list`, `zorder` | the display driver; today it also owns the compositor (§4.8) |

Most of the rest are caches, once-flags and configuration that would be the same in every process.

### 2.2 Unix side: state that belongs to the Unix process whatever we do

Found by grepping `dlls/ntdll/unix` (counts are call sites). With several Windows processes in one Unix
process these are shared even with separate copies of the libraries:

| What | Where | Problem | Fix |
|---|---|---|---|
| **Signal handlers** (`sigaction` for SIGINT, SIGFPE, SIGABRT, SIGQUIT, SIGUSR1, SIGUSR2, SIGTRAP, SIGBUS, SIGSEGV, SIGILL) | signal_arm64.c `signal_init_process` | the last copy to start owns every fault of every process. **Shown (Mac only, §6.3): a handled fault in the parent then runs in the child's ntdll and the parent hangs** | host-side router: each copy registers its handlers with the host; one master handler picks the copy by the current thread (prototype: 24 lines in ntdll, 40 in the launcher, works) |
| **Environment** (`getenv`/`setenv`/`unsetenv`/`putenv`) | server.c (`WINESERVERSOCKET`, `WINESERVERMACHPORT`), loader.c, process.c | **shown (Mac only): a child (wineboot) started while the parent was still initialising read and unset `WINESERVERMACHPORT`; the parent then stopped with "WINESERVERMACHPORT is not set" and took the app down** | pass the server fd and port as arguments of a new entry point (`__wine_main_inproc`), never through the environment; the Windows environment is per process already (PEB) |
| **Current directory** (`fchdir`/`chdir`) | file.c `NtQueryDirectoryFile` does `fchdir(dir)` … `fchdir(cwd)` under its own `dir_mutex`; server.c `chdir` at init | two copies have two `dir_mutex`es: a directory listing in one process can run with the other's cwd | one host-wide lock (hook), or `openat`/`fdopendir` instead of `fchdir`; init `chdir` serialized |
| **Process exit** (`exit`/`_exit`, ~20 sites; `process_exit_wrapper`, `abort_process`) | server.c, thread.c, loader.c, virtual.c, signal_*.c | any of them ends every process | `process_exit_wrapper`/`abort_process` → host hook, then end the calling thread (prototype); fatal init errors → fail only that process |
| `setlocale` | env.c (4) | changes the C locale of all threads | call once at app start; copies skip it |
| `dup2` of fd 0/1 | process.c (fork child only) | not reached in-process | std handles stay Windows handles |
| `umask` read/restore | file.c | racy read; same value everywhere | harmless |
| `setrlimit` | loader.c | same values | harmless |
| `pthread_key_create` | virtual.c (`thread_data_key`) | one key per copy, PTHREAD_KEYS_MAX is 512 | fine for tens of copies |
| Mach thread exception ports | winios_store.c | per thread | fine; one fault-port thread per copy |
| KUSER_SHARED_DATA at a fixed address (iOS `0x70_7FFE_0000`, Mac prototype `0x7_FFFE_0000`) | virtual.c | each copy reserves/maps it: the second copy fails with `STATUS_CONFLICTING_ADDRESSES` and `exit(1)` | it is one shared server section with the same contents for every process (as on Windows): map it once, later copies only register the view (prototype: take the range over, it is remapped from the same section) |
| `reserve_area` of "all free holes below 8 GB" | virtual.c `virtual_init` | the first copy reserves the app's whole primeable 2 GB (`ntdll-integration.md` §2.4) | per-copy share of that window, given by the host (§4.1) |

### 2.3 PE side

Every Windows process maps **its own** copy of every PE DLL (its own `.data`, `.bss`, heaps, loader
lists, TLS slots in its PEB, `KiUserExceptionDispatcher`, vectored handler list in its `ntdll.dll`), so
the PE side is per process by construction. Code pages can be shared: WiniOS's signed code is valid at
any base and is `vm_remap`ed from the bundle (`docs/m3/signed-dlls.md`: 0 relocations in code), so a
second copy costs no code memory. What remains shared or address-bound:

| Item | Status |
|---|---|
| TEB | per thread, via TSD slot 6 (`shared/winios_teb.h`): fine |
| PEB, `NtCurrentProcess()` (pseudo-handle −1), process id | per process (server and PEB): fine |
| KUSER_SHARED_DATA | one page for all processes, as on Windows: fine (see §2.2) |
| ARM64EC code bitmap (`peb->EcCodeBitMap`) | one per process, covering the whole address space; each process marks only its own code: fine (16 MB of reservation per process on iOS — reasoning: 512 GB limit / 4 KB / 8; on the Mac **≈ 3.8 GB more reserved address space per extra process was measured**, consistent with a 4 GB bitmap for the Mac's 128 TB limit; Mac only) |
| System DLLs at the same address in every process | **not true any more** (§4.2): code that passes `GetProcAddress(kernel32, "LoadLibraryA")` from one process to `CreateRemoteThread` in another breaks |

### 2.4 The wineserver

Already multi-process: `docs/m2/inproc-server.md` §3 (device fact) runs two Windows processes against
the in-process server, and `terminate_process` signals only the target's thread. Handles, DuplicateHandle,
named objects, the registry, window ownership and message queues are server state and need nothing
new. `read/write_process_memory` use `mach_task_self()`, which in one address space reads the right
memory (shown, Mac only: `ReadProcessMemory` of a string in the child's `.data`).

---

## 3. The approaches in detail

### 3.1 A: one copy of the unix libraries per Windows process ("slots")

**How the iOS app links them today:** the unix side is dylibs with install names `@rpath/<name>.so`,
loaded with `dlopen` from `wine/lib/wine/aarch64-unix/` in the bundle (`App/Runtime/wi_wine.c`);
`win32u.so`, `wineuikit.so`, `winevulkan.so` etc. depend on `@rpath/ntdll.so` (and `@rpath/win32u.so`);
ntdll finds the others through its own path (`init_paths` → `dladdr`). Total 7.7 MB for the 14 unix
libraries staged today, plus the signed PE code (`winedllcode-*.so`, 73 MB) which is shared and not copied.

**dyld facts (Mac only, `tests/mp-dyld/run.sh`):**
1. Two verbatim copies in two directories load as two images with separate globals, **but the second
   copy's `win32u.so` binds all its 81 imports to the first copy's `ntdll.so`**: dyld resolves a
   dependency to an already loaded image with the same install name. Plain copies are wrong.
2. With a per-copy install name (`@rpath/p1/ntdll.so`, dependents changed to match) each copy binds to
   its own ntdll: separate globals, correct wiring.
3. `dlclose` of a copy unloads it, and `dlopen` again gives fresh globals (initial values): **a slot can
   be reused** after its process ended. (Nothing in the unix libs blocks unloading: no ObjC, no `__thread`
   sections; checked with `otool`. Still needed: no thread may be left in the copy and no callback may
   point into it.)
4. `install_name_tool` cannot lengthen the names in our libraries (no header padding: "larger updated
   load commands do not fit"). The prototype uses names of the same length (`@rpath/L<lib>_<slot>.so`)
   and changes the rpath to the slot root. For the real build: link the unix libs with
   `-headerpad_max_install_names`, or give each slot's copy its name at link time.

**On iOS (reasoning):** every copy is a separate signed Mach-O in the bundle; Sideloadly and Xcode sign
all of them (they already sign `ntdll.so` where it lives). dyld on iOS is the same dyld4 as on the Mac.
Cost per slot: ~7.7 MB in the app (less in the compressed IPA). 8 slots: ~62 MB. Unverified on the device:
whether iOS's library validation or launch-time page-in of many dylibs has a cost; to be checked in MP-2.

**What the host (app) does per Windows process:** pick a free slot, `dlopen` its `ntdll.so`, start a
thread that calls `__wine_main` with the server fd that ntdll's `NtCreateUserProcess` created. The
wineserver needs nothing new (the child connects with the socket the parent passed to `new_process`, as
with fork/exec). Prototype: `tests/mp-proto/mp_launch.c`.

**Pros:** Wine stays almost unchanged (80 lines in the prototype, mostly hooks); every Windows-level
concept (handles, sections, waits, exit codes, `ReadProcessMemory`, window messages) already works; one
debugger, one JIT pool, one display, one audio session; Mac-testable.
**Cons:** one address space (§4.1), one memory budget (§4.7), no protection between processes (§4.6), the
same-DLL-address assumption breaks (§4.2).

### 3.2 B: one multi-instance ntdll

Move the ~215 ntdll and ~331 win32u process globals (plus drivers) into a context reached from the TEB.
Every function that touches them changes; function-local statics and caches need review; upstream
rebases conflict everywhere. All of A's cross-cutting problems (signals, address space, exit, display)
remain. Effort XL (months). A gets the same result by letting dyld duplicate the globals. Rejected.

### 3.3 C: exec-style CreateProcess

"Stop the parent, start the child in the same Unix process." It needs exactly A's teardown work (MP-1)
and then is a few days. It only helps launchers that start something and exit at once. It does **not**
help Steam (steam.exe stays, starts the web helper and later the game), launchers that wait for the
game, or installers that wait for msiexec. Ordering is fragile: the parent's `CreateProcess` must return
success before the parent dies; if the parent then waits on the child handle the run deadlocks. With A,
a launcher that exits simply frees its slot, so C needs no separate implementation.

### 3.4 D2: iOS app extension processes (research, phone only)

LiveContainer (sideloaded, works with free accounts through SideStore/AltStore) runs guest apps in a
separate process called LiveProcess
([source](https://github.com/LiveContainer/LiveContainer/blob/main/LiveContainerSwiftUI/MultitaskSupport/AppSceneViewController.m)):
- LiveProcess is an **app extension inside the app** (`NSExtensionPointIdentifier` `com.apple.ar.viewer`,
  activation rule `FALSEPREDICATE`) whose Info.plist adds `XPCService` `_MultipleInstances = true`,
  `_ProcessType = App`.
- The app starts an instance with the private API `[NSExtension extensionWithIdentifier:]` +
  `beginExtensionRequestWithInputItems:completion:` and gets its pid with `pidForRequestIdentifier:`;
  it can kill it (`_kill:`). One instance per guest app, several at once.
- Its entitlements include `get-task-allow` and `com.apple.developer.kernel.increased-memory-limit`;
  LiveContainer's README says JIT for these processes needs a JIT enabler that attaches **by pid**
  (StikDebug).
- It even has a "custom payload" mode: `dlopen` a dylib from the request and call an entry point.
- Guest UI is shown in the host app through private FrontBoard scene hosting.

What this would give WiniOS: real processes, each with its own address space (the full ~66 GB map, its
own fixed bases, same-address system DLLs possible), its own jetsam limit (unknown how large for this
process type), crash isolation, and **an unchanged single-process ntdll** in each. What it would cost:
- the wineserver stays in the app; each extension process connects with a socket passed in (fd over
  XPC, or a socket in a shared container: free-team App Groups are uncertain);
- the server cannot use the client's task port (immovable, `inproc-server.md` commit 7) or its thread
  ports: thread signals (suspend, APCs, terminate) and `read/write_process_memory` need an agent thread in
  each client that does them on the server's behalf (Wine already has system APCs for remote virtual
  memory operations; memory read/write would become two more);
- files: the extension has its own sandbox; the bottle must be reachable (security-scoped bookmarks, as
  LiveContainer passes them, or an App Group container);
- display: a Windows process in an extension must get its window surfaces to the app's compositor
  (shared memory for GDI surfaces; for Vulkan/Metal an IOSurface or remote layer, or the private scene
  hosting); **GPU use from a process without a foreground scene may be refused** by iOS;
- JIT: each new pid needs a debugger attach (StikDebug by pid; our Mac lldb flow can attach by pid);
  without JIT the interpreter works there as in the app;
- free accounts: each extension uses one more App ID (10 per 7 days) and, per AltStore's documentation,
  counts toward the 3-active-apps limit (not checked by us);
- it depends on private API that Apple can change.

Effort: spike D0 = 1 to 2 days on the phone (§7). Full path L to XL, mostly display and server
plumbing. Keep as the fallback for heavy processes (Chromium) if D0 is positive.

### 3.5 D3/D4

- **BrowserEngineKit** (iOS 17.4+) is Apple's sanctioned way to spawn web-content, GPU and networking
  processes with JIT. It needs `com.apple.developer.web-browser-engine.*` entitlements that Apple grants
  only to approved browser apps in the EU. Not usable.
- **Helper programs in-process:** `rundll32 x.dll,Entry`, `regsvr32 x.dll`, `cmd /c start …` can be
  done as calls in the parent (load the DLL, call the export) or by starting the target directly. Small
  win for installers; not a general mechanism.

---

## 4. Cross-cutting issues (for A unless stated)

### 4.1 Address space

Device fact (`docs/m2/first-device-run.md` §4): the app has **0x1_0000_0000–0x1_8000_0000 (2 GB,
shared with malloc, stacks, the JIT pool; the only range StikDebug can prime)** and
**0x70_0000_0000–0x80_0000_0000 (64 GB)**; everything between is the dyld shared region or reserved.
Every Windows process of approach A lives in these 66 GB together.

Plan:
- **Data (64 GB window):** heaps, stacks, TEBs, x64 images and signed-code images already go above the
  exec limit by first-fit `mmap` (`winios_map_data_area`), which the kernel keeps disjoint between copies.
  Each copy's view tree only knows its own views; a copy never `MAP_FIXED`s outside its own views or
  reserved areas, so copies cannot overwrite each other (reasoning; the prototype ran four processes this
  way on the Mac). A host-side "VA broker" (a list of which slot owns which range) is still useful for
  diagnostics and for fixed-base requests (§4.2).
- **Primeable window (2 GB):** today `virtual_init` reserves all of it for the one copy. Give each copy a
  share through the host hooks (the `exec_address_limit` mechanism exists): e.g. slot k gets
  [start_k, end_k) for native code it must prime; the JIT pool stays the app's (`wi_jit`), shared by all
  box64ec instances. With signed code (most Wine DLLs) little native code needs priming, so small shares
  suffice.
- **Budget:** measured on the Mac, an idle console Wine process adds ~1.9 MB footprint (§5) but reserves
  address space; on iOS the per-process reservation is small (reasoning: EC bitmap 16 MB, heaps, stacks).
  **Chromium is the risk:** a Chromium process reserves very large ranges up front (PartitionAlloc pools,
  V8 pointer-compression cages/sandbox); several such processes may not fit in one shared 64 GB window.
  This must be measured (Steam-scout: trace `NtAllocateVirtualMemory` reservations of
  `steamwebhelper.exe` on the Mac). If it doesn't fit: run the web helper single-process if Steam allows,
  or use D2 for it.
- A paid developer account's `extended-virtual-addressing` entitlement would enlarge the map (device
  fact: rejected for the free team).

### 4.2 PE images: fixed bases and relocations

- Survey of the x64 EXEs we have (`build/apps`, `build/games`): Notepad++, PuTTY, SumatraPDF, GUP,
  Crispy Doom (3 exes): **all** have `DYNAMIC_BASE`, `HIGH_ENTROPY_VA` and relocations; preferred base
  0x1_4000_0000. (The only relocation-stripped ones are 32-bit: 7-Zip's installer, and `SteamSetup.exe`,
  which is a 32-bit installer, i.e. WoW64.)
- Two processes can't both have their EXE at 0x1_4000_0000. The first gets it, the others are relocated
  (Wine does this already: the prototype's two EXEs and two kernel32 copies landed at different
  addresses). An EXE **without relocations** whose base is taken cannot start: fail `CreateProcess` with
  a clear message (rare for x64; reasoning).
- **System DLLs at different addresses per process.** On Windows, kernel32/ntdll are at the same address
  in every process, and injectors rely on it (`CreateRemoteThread(target, GetProcAddress(kernel32,
  "LoadLibraryA"), dllpath)`). In A that address is the *injector's* kernel32 — valid memory in our single
  address space, so it would run the injector's kernel32 with the target's TEB: wrong and dangerous.
  Mitigation (S to M): in `NtCreateThreadEx`/`RtlCreateUserThread` for another process, if the start
  address lies in a module of the calling process, translate it to the same module+RVA in the target.
  Whether Steam's overlay or any game launcher injects this way: unknown (overlay can be turned off).
  D2 would not have this problem.

### 4.3 Shared sections, handles, cross-process calls

- `CreateFileMapping`/`MapViewOfFile` between processes: the server hands out the section's fd, each
  process maps it `MAP_SHARED` at its own address. **Shown (Mac only)**: parent and child see each other's
  writes. On iOS `MAP_SHARED` of the server's temp file works the same (reasoning).
- `DuplicateHandle`, named objects, inherited handles: server state, unchanged.
- `ReadProcessMemory`/`WriteProcessMemory`: server uses `mach_task_self()`; addresses are global, so it
  works (**shown, Mac only**). On iOS `vm_read_overwrite`/`vm_write` on our own task are device facts
  (inproc-server §3.3).
- `VirtualAllocEx`, `MapViewOfFile2`, `CreateRemoteThread`, `NtQueryVirtualMemory` of another process:
  Wine runs these as system APCs in a thread of the target process (target's ntdll copy): should work
  unchanged (reasoning).

### 4.4 Box64ec per process

box64ec is a PE DLL (`xtajit64.dll`), so each x64 process loads its own copy (own dynarec state, own
caches); its code is signed and shared. Its JIT blocks come from `__wine_winios_jit_alloc` in that
process's ntdll copy, which asks the host hooks, which hand out blocks of the one app-wide primed pool
(`wi_jit`). The pool's "constant rw−rx delta" holds because it is one pool. Each process's view tree must
only contain its own blocks (ntdll registers what it got). Costs: each x64 process has its own JIT cache
(up to 256 MB each, today never evicted) inside the 2 GB primeable window; a pool grow stops all threads
of all processes for 0.2 to 0.4 s with lldb (device fact). Not run tonight: an x64 child (the Mac host
build has no box64ec).

### 4.5 Exceptions and signals

- Faults (SIGSEGV/SIGBUS/SIGILL/SIGTRAP) and the server's thread signals (SIGUSR1 suspend/APC, SIGQUIT
  terminate) arrive on a specific thread; the handler must be the one of the thread's ntdll copy.
  Prototype: each copy's `signal_init_process` registers its handlers through `winios_mp_sigaction`;
  each thread tells the host its copy on start (`server_init_thread`, first thread in
  `signal_init_process`); one master handler per signal looks the copy up in a pthread key and calls it.
  **Mac only result:** with the router, a handled access violation in the parent (after the child had
  started and ended) is dispatched by the parent's ntdll and its vectored handler sees it; without it
  the child's handler takes it and the parent hangs (`fault-routing-off` run).
- Threads that belong to no Windows process (UI thread, server thread, audio, Metal) keep the default
  path (master handler falls back to "not ours" → chain to the previous handler; the prototype simply
  uses the first registered copy, to be fixed).
- iOS: the fault port (`patches/wine/apps/0010`) sets Mach exception ports per thread, so it is per copy
  already; the debugger/JIT protocol (`brk #0xf00d`) is per thread too.
- C++/SEH unwinding is PE-side per process: fine.

### 4.6 Process exit and crash isolation

- **Normal exit** (prototype): `process_exit_wrapper` → host hook → end the calling thread; the host
  counts live processes and ends the app only when the last one is gone (in the real app: show the end
  screen or return to the bottle list). The server notices the process's end when its socket closes.
- **Full teardown** (MP-1; the prototype only unloads the slot's `ntdll.so`, §6.5, and leaves the ended
  process's memory mapped): kill remaining threads
  (the server already sends SIGQUIT per thread), then in the copy: unmap every view (images, heaps,
  stacks, TEBs), return JIT blocks to the pool, drop signed/primed/alias ranges (`winios.c`), close the
  fd cache and server fds, stop the fault-port thread, unregister its signal handlers, then `dlclose` the
  slot (shown to give fresh globals, Mac only). Primed pages can't be made executable again after they
  are touched RW (device fact), so JIT blocks go back to the pool instead of being unmapped.
- **Crash isolation:** an unhandled Windows exception ends only its process (Wine's normal path, through
  the hook). Not isolated: a wild write from one process into another's memory, a crash in unix code
  (ntdll/win32u/drivers bugs), a crash on a non-Wine thread, or a wineserver failure: those end the app.
  This is the honest limit of A.

### 4.7 Memory budget (~6 GB with `increased-memory-limit`)

- **Measured, Mac only** (idle console children, `mp_parent spawnN`, `footprint` of the whole Unix
  process): for 1, 2, 4, 7 Windows processes 12, 14, 17 to 18, 23 MB (console parent) and 14, 15, 20,
  25 MB (parent with user32 loaded), i.e. **≈ 1.8 to 1.9 MB per extra idle console process** (code is
  file-backed and shared; only data counts). GUI processes will cost more (win32u fonts and GDI caches,
  window surfaces: a 1206×2622 32-bit surface is 12 MB).
- In A all processes share the app's one jetsam limit. For Steam (steam.exe, the CEF processes, the game)
  the browser processes will dominate; numbers: `docs/m5/steam.md`.
- D2 extensions would each have their own limit (size unknown) — one reason to keep D0 in the plan.

### 4.8 Display, input, audio

- Today `wineuikit.so` composes all top-level windows itself and owns the desktop window
  (`docs/m3/display-driver.md`). With several processes, each process's windows are flushed by its own
  copy of the driver. Plan: move the compositor (per-HWND front buffers, Z order from the server) to the
  host (`wi_display.c`), keyed by HWND, so every copy presents into one desktop image; Metal surfaces are
  already created per HWND by the host (`metal_surface_create`).
- The desktop window and its thread must outlive any program: run them in a permanent **system slot 0**
  (the explorer.exe stand-in), with services.exe/rpcss later in the same way. Programs start in slots
  1..N. This also removes "program exit = end screen" (the desktop stays).
- Input: the host injects into the server (`NtUserSendHardwareInput` from the system slot); the server
  routes to the focused window's thread in whatever process owns it (Wine's normal behaviour).
- Audio: each copy of winecoreaudio opens its own RemoteIO unit; one `AVAudioSession` for the app.
  Probably fine (several output units are allowed), better a host-side mixer later (reasoning).

### 4.9 JIT and the debugger

A keeps the single-debugger model: one attach (lldb or StikDebug) covers every Windows process. D2 would
need one attach per extension process.

---

## 5. Measurements and numbers (Mac only unless stated)

| Item | Value |
|---|---|
| Writable globals in the unix libs (iOS build) | 728 (633 without debug channels), §2.1 |
| Unix libs size (iOS, excl. signed PE code) | 7.7 MB per slot (14 libraries) |
| Footprint per extra idle console Windows process | ≈ 1.8 to 1.9 MB (12 → 23 MB for 1 → 7 processes) |
| VA reserved per extra process | ≈ 3.8 GB on the Mac, almost all the ARM64EC bitmap for a 128 TB space; on iOS ≈ 16 MB for that bitmap (reasoning) |
| ntdll changes in the prototype | 80 lines, 7 files (`tests/mp-proto/ntdll-mp-proto.diff`) |

---

## 6. Proofs run tonight (Mac only)

### 6.1 dyld copies (`tests/mp-dyld/run.sh`, output `build/mp-dyld/run.out`)

```
=== V1 plain copies (same install names)
  ntdll copy 0 at 0x102d68000, copy 1 at 0x102ec8000: two images
  win32u copy 0: 81 GOT entries point into build/mp-dyld/plain/p0/ntdll.so
  win32u copy 1: 81 GOT entries point into build/mp-dyld/plain/p0/ntdll.so      <- wrong copy
  after writing 77 into copy 0: copy0 77 copy1 1 -> separate globals
  dlclose copy 1: image unloaded
  reloaded copy 1 at 0x102ec8000: nb_threads 1 (fresh initial value: slot reusable)
=== V2 copy 1 renamed (install names @rpath/p1/...)
  win32u copy 0: 81 GOT entries point into build/mp-dyld/renamed/p0/ntdll.so
  win32u copy 1: 81 GOT entries point into build/mp-dyld/renamed/p1/ntdll.so    <- right copy
```

### 6.2 Two Windows processes in one Unix process (`tests/mp-proto/run.sh`)

Setup: host Wine 12.0-rc3 for macOS arm64 (`winios/prefix-host`, as used for the prefix template) plus
the seven in-process server commits, in a worktree `build/mp-wine-src` (branch `mp/host`), plus the
prototype diff; ntdll built in `build/mp-wine-host`; PE DLLs from `build/wine-host`. The launcher
`mp_launch.c` starts the in-process wineserver thread and `__wine_main` of slot 0; ntdll's
`NtCreateUserProcess` calls the launcher's `winios_mp_spawn(fd, argv)` instead of fork/exec, which
`dlopen`s the next slot's `ntdll.so` and runs `__wine_main` on a new thread with that fd. Prototype
ntdll changes: spawn through the host (process.c), exit through the host (server.c, thread.c), shared
KUSER_SHARED_DATA (virtual.c), keep `WINESERVERMACHPORT` (server.c), per-copy signal registration
(signal_arm64.c), `WINIOS_MP_NO_WINEBOOT` to skip the session start (env.c).

```
parent: pid 32, kernel32 at 00006F7B006D0000, CreateEventA at 00006F7B0070C594
parent: shared section view at 00000087A0840000
parent: CreateProcess ok, child pid 44 tid 48
child: pid 44, argv[1] "hello", kernel32 at 00000070029F0000, CreateEventA at 0000007002A2C594
child: shared section view at 0000007004460000 says "written by the parent"
parent: child set the named event: yes
parent: shared section now says "written by the child"
parent: ReadProcessMemory(child, 00007FF7F7F44000) = "a string in the child's own .data"
child: exiting with 42
parent: child process handle signalled: yes, exit code 42
parent: still running after the child ended; exiting with 7
[mp] slot 0: ntdll.so image at 0x101240000 (…/slot0/dlls/ntdll/ntdll.so), server fd 3, program C:\mp\mp_parent.exe
[mp] CreateProcess from a Windows process -> new slot
[mp] slot 1: ntdll.so image at 0x70008cc000 (…/slot1/dlls/ntdll/ntdll.so), server fd 52, program C:\mp\mp_child.exe
[mp] a Windows process ended, unix exit code 42, 1 still running
[mp] a Windows process ended, unix exit code 7, 0 still running
[mp] last Windows process ended: exit(7)
```

(Log of the first launcher version; `tests/mp-proto/run.sh` prints the same with slot numbers.) Note
the two kernel32 images at different addresses (§4.2).

### 6.3 Signal routing (`fault-routing-off` / `fault-routing-on`)

The parent, after its child ended, adds a vectored exception handler and calls `IsBadReadPtr(0x1234, 1)`:

| Routing | Result |
|---|---|
| off (last `sigaction` wins: the child's ntdll) | the parent hangs at the fault (run killed by the 60 s timeout, exit 124) |
| on (host router, per copy) | `IsBadReadPtr = 1`, **vectored handler saw 1 access violation**, parent exits 7 |

(An earlier variant with `IsBadReadPtr(NULL)` "worked" without routing only because Wine returns early
for NULL without faulting.)

### 6.4 A normal session start (`boot`)

Without `WINIOS_MP_NO_WINEBOOT`, `hello-aarch64.exe` starts the session the Wine way:
`hello.exe` (slot 0) → `wineboot.exe` (slot 1) → `services.exe` (slot 2) → `winedevice.exe` (slot 3,
loads drivers with their own unix libraries from the slot). `hello` prints "hello from aarch64", two
processes (hello, wineboot) exit with 0, and services/winedevice keep running, as system processes do
(the in-process server is persistent, so nothing tells them to quit; the run ends by timeout). Before
signal routing was added this chain hung after winedevice started (not analysed; most likely a signal
handled by the wrong copy). One driver failed as on a plain Mac host (`winebth`).

### 6.5 Slot reuse (`reuse`)

`mp_parent.exe twice` starts three children one after the other. When a child ends, the launcher waits
for its first thread, drops its signal handlers from the router and `dlclose`s the slot's `ntdll.so`;
the next child gets the same slot with a fresh copy:

```
[mp] slot 1 (use 1): ntdll.so image at 0x70007cc000, server fd 50, program C:\mp\mp_child.exe
[mp] slot 1: Windows process ended, unix exit code 43, 1 still running
[mp] slot 1: process gone, ntdll.so unloaded after 1 dlclose
[mp] slot 1 (use 2): ntdll.so image at 0x70007cc000, server fd 52, program C:\mp\mp_child.exe
…
[mp] slot 1 (use 3): ntdll.so image at 0x70007cc000, server fd 55, program C:\mp\mp_child.exe
parent: child 2 (pid 68) exited with 43
[mp] last Windows process ended: exit(0)
```

The ended children's memory (heaps, stacks, image views) stays mapped: unmapping it is MP-1's
teardown. Console children only load `ntdll.so`; a GUI child would also have `win32u.so` and drivers to
unload.

### 6.6 Window messages between processes (`gui`)

Display driver `null` (prefix key `Software\\Wine\\Drivers` `Graphics`). The parent creates a window and
starts the child; win32u starts `explorer.exe` for the desktop on its own (upstream behaviour; on iOS a
desktop thread replaces it), so three Windows processes run, each with its own `win32u.so` copy:

```
parent: window 000000000001004E created, user32 at 00006F10C4210000
child: found window 000000000001004E of process 32 (thread 36), user32 at 000000934C850000
parent: window got WM_USER+1(21) from another process, returns 42
parent: WM_COPYDATA from another process: "hello through WM_COPYDATA"
parent: window got posted WM_USER+2(7)
child: SendMessage returned 42
child: WM_COPYDATA returned 1
parent: child ended, exit code 0
[mp] slot 1 (use 1): ntdll.so image at 0x70007cc000, server fd 57, program C:\windows\system32\explorer.exe
[mp] slot 2 (use 1): ntdll.so image at 0x70022d0000, server fd 97, program C:\mp\mp_child.exe
[mp] slot 2: process gone, ntdll.so STILL LOADED after 17 dlclose
```

Finding: **a GUI process's slot cannot be unloaded** this way: `win32u.so` (and any other unix library
the process loaded) was `dlopen`ed by ntdll itself and is never closed, and it keeps `ntdll.so` loaded.
MP-1 teardown must close every unix library the copy loaded (ntdll knows them: its builtin module list),
in dependency order.

### 6.7 Not shown

Unmapping an ended process's memory, unloading a GUI process's slot (§6.6), a real display driver in
several copies, x64 processes (box64ec), anything on iOS.

---

## 7. Recommended plan (approach A), with effort

Effort is focused working days for one agent, including Mac tests; "phone" means the step must also pass
on the iPhone before it is done.

| Step | What | Effort | Tested on |
|---|---|---|---|
| **MP-0** Mac test vehicle | turn `tests/mp-proto` into the maintained harness (host launcher + slots + test programs, x64 later); keep it building from `winios/apps` patches applied to the host tree | 1 to 2 d | Mac |
| **MP-1** End a process without ending the app; start again | `exit_process`/`abort_process` → host; real teardown of a copy (§4.6: unmap its views, return JIT blocks, drop code ranges, close fds); `dlclose`/re-`dlopen` of the slot (works in the prototype for console processes, §6.5; GUI processes also need ntdll to close the unix libraries it loaded, §6.6); server keeps running; app shows the bottle again or runs the next program | 4 to 6 d | Mac, then phone: run Notepad++ twice in one app run, footprint back near baseline, JIT pool reused |
| **MP-2** Slots in the bundle + spawn path in the app | `stage-wine-runtime.sh` builds N slot copies (unix libs linked with `-headerpad_max_install_names`, per-slot install names); `wi_wine.c`: spawn hook, exit hook, signal router, slot table; new `__wine_main_inproc(argc, argv, server_fd, mach_port)` (no environment) | 3 to 4 d | Mac (harness), phone: app starts with 2 slots, bundle size, signing by Xcode and Sideloadly |
| **MP-3** Two concurrent processes on the phone | ntdll: shared KUSER mapping done properly, per-copy share of the 2 GB primeable window via hooks, `fchdir` → `openat` (or host lock), `setlocale` once, fatal init errors fail one process; host: VA owner table, fallback for signals on non-Wine threads | 5 to 8 d | Mac, then phone: `tests/pe-mp` (parent/child: event, section, pipe, `ReadProcessMemory`, `TerminateProcess`, exit codes) with JIT and without; a launcher (e.g. `crispy-doom-setup.exe` → game) |
| **MP-4** Display for several processes | compositor moved into the host keyed by HWND; system slot 0 keeps the desktop thread; input through the server | 5 to 7 d | Mac (host compositor test exists), phone: two windowed programs, focus and input go to the right one |
| **MP-5** Services and installers | `wineboot`/`services.exe`/`rpcss.exe`/`winedevice.exe` in slots on the device (already ran on the Mac, §6.4); `msiexec`; `start`/`rundll32` | 3 to 5 d | Mac, phone: an MSI installer and an Inno Setup installer end to end |
| **MP-6** Robustness | per-process memory and slot accounting in the UI (task list, kill), watchdog for hung processes, remote-thread start address translation (§4.2), many processes (N = 8 to 16) | 5 to 10 d | Mac + phone |
| **MP-7** Steam | depends on `docs/m5/steam.md`: web helper reservations vs the 64 GB window, single-process web helper, overlay off, GPU process | unknown (weeks) | phone |
| **D0** Extension-process spike (in parallel, early) | add a LiveContainer-style extension to a test build: start N instances, get pids, pass an fd, attach lldb by pid and run the JIT protocol, measure its memory limit, try Metal without a scene | 1 to 2 d | phone only |

Smallest useful result: **MP-0 + MP-1 (about 1.5 weeks)**: run program after program without restarting
the app. **Launcher → game: MP-2 + MP-3 (about 2 more weeks)**. Several GUI programs on one desktop:
MP-4. **Decision gate after MP-3 and D0:** if Chromium's reservations or memory don't fit one process,
use D2 for the web helper (or for all of Steam) and keep A for everything else.

What can be tested where:
- **Mac:** everything in Wine's logic: spawn, exit, teardown, slot reuse, signal routing, shared
  sections, handles, services, installers, the host compositor (exists), dyld behaviour of copies.
- **Phone only:** signing and loading of many dylib copies, the real address map (2 GB + 64 GB windows),
  priming/JIT across processes, signed-code remapping per process, store emulation and the fault port
  with several copies, memory limits (jetsam), Metal/Vulkan from several processes, StikDebug, D0.

---

## 8. Open questions

1. How much address space does `steamwebhelper.exe` (and each CEF child) reserve under Wine? Can Steam
   run its web helper in one process? (Steam-scout.)
2. Does any target (Steam overlay, launchers, anti-cheat-free games) inject with the same-address
   kernel32 trick? (§4.2)
3. Can a free-team build signed by Xcode/Sideloadly carry an extension with `_MultipleInstances` and
   start it with `NSExtension`, and how large is its memory limit? (D0)
4. Does iOS charge anything noticeable for 8 to 16 extra signed dylibs (launch time, page-in)? (MP-2)

---

## 9. Ideas for `docs/IDEAS.md` (proposed; the file was not edited)

- §5 "True multi-process in one address space": replace "research" by this design: **one copy of the
  unix libraries per Windows process**, per-copy install names, host-side signal router, spawn/exit
  hooks; works on the Mac (this doc §6).
- **Link the unix libraries with `-headerpad_max_install_names`** now (free; lets the staging script give
  each slot its own install names with `install_name_tool`).
- **Pass the server fd and Mach port to ntdll as arguments, not environment variables** (shared
  environment broke the prototype once).
- **A permanent system process (slot 0)** for the desktop thread, later services.exe/rpcss: the desktop
  survives program exits (no end screen), installers get their services.
- **Run `wineboot --update` on the device** once child processes work: old bottles could be brought up
  to a new template instead of keeping what they were created with.
- **Remote-thread start address translation** (§4.2) for injectors that assume kernel32 is at the same
  address in every process.
- **JIT cache eviction in box64ec** becomes more important: every x64 process has its own cache inside
  the one 2 GB primeable window.
- **Measure Chromium's address-space reservations under Wine on the Mac** before betting Steam on one
  shared 64 GB window.
- **Extension processes (LiveContainer's LiveProcess trick)** as a spike: real processes with their own
  address space, memory limit and crash isolation; phone only.

---

## MP-0 status (2026-12-22)

Author: MP-0-harness. **Everything here is Mac only** (macOS 27.3, arm64, host Wine build); nothing ran
on the phone. MP-0 is done; MP-1's Mac part (end a program, tear its slot down, start the next one in
the same run, no leaks) works; MP-1 on the phone is not started.

**Harness:** `tests/mp0/run.sh` (launcher `tests/mp0/mp0_launch.c`, test programs `tests/mp0/pe/`,
per-slot malloc zone `tests/mp0/mp_slot_zone.c`). It builds everything it needs (worktree
`build/mp0-wine-src` from `winios/prefix-host` + the 7 in-process server commits +
`patches/wine/mp/*.patch`; unix libs in `build/mp0-wine-host`; slots, prefix, logs in `build/mp0-run`),
prints PASS/FAIL per test and exits non-zero on any failure. Last run: **16 passed, 0 failed** (14 slots;
about 5 minutes with slot building).

| Test | What it shows |
|---|---|
| parent, fault, fault-norouting, gui, reuse, boot | the prototype's proofs (§6), now with PASS/FAIL checks |
| kill | `TerminateProcess` of a child with 4 threads: SIGQUIT per thread handled by the child's copy, slot unloaded |
| dirs, dirs-nolock | 6 processes list directories while 6 more start: all 6 × 300 listings right with the host-wide cwd lock; **without it 60 to 90 % of listings returned another process's directory** (control) |
| burst | 6 children started at once, twice: concurrent init (the old environment race), concurrent teardown, slot reuse |
| sequence | **MP-1:** 6 top-level programs one after the other in one run (3 × child, 3 × hello), each slot torn down before the next starts |
| threads | a process that ends with 3 more threads running, 3 times |
| window | MP-1 with a GUI program, 5 runs; `explorer.exe` (desktop) stays in its own slot |
| leak / leak-gui | 30 console / 20 GUI start-exit cycles: footprint **1 to 5 KB per cycle** over the second half of the run (first cycles warm up shared caches), VM regions, fds and pthread keys flat |
| leak-noteardown | reference without teardown: **about 1.4 MB per cycle**, +87 VM regions, +4 fds, +1 pthread key per cycle |

**Fixes from §2.2 / §6 done** (Wine side: `patches/wine/mp/0001-0006`, experimental, not in the app series;
0001 is the prototype diff unchanged; 0002-0006 add 279 lines to ntdll and win32u):
- **Server connection as arguments** (0002): new export `__wine_main_inproc(argc, argv, server_fd,
  mach_port)`; ntdll then reads and writes no `WINESERVER*`/`WINEINPROCSERVER`/`WINELOADERNOEXEC`
  variables (checked by `parent`; `burst` starts 6 processes at once).
- **Signal routing per slot** (launcher): as in the prototype, plus: signals on threads of no Windows
  process are chained to the handler installed before Wine (checked); copies are tracked even with
  routing off; host threads created from inside a Wine hook (a child's first thread, the reaper) start
  with an empty signal mask (they inherited Wine's blocked server signals: found by the chaining test).
- **Own install names + `-headerpad_max_install_names`**: the unix libs are linked with
  `LDFLAGS=-Wl,-headerpad_max_install_names`; each slot's copies get `@rpath/slot<k>/dlls/<dir>/<lib>.so`
  (real paths, no same-length name tricks), dependencies renamed to the same slot, one rpath (the slots
  root). 6.9 MB of unix libs per slot on the Mac.
- **Teardown** (0003, 0005): `__wine_mp_teardown()` in ntdll, called by the host once every thread
  of the ended process is gone (the launcher keeps a Mach thread port per thread of each copy and
  waits until all are terminated): closes the unix libs the process loaded (calling an optional
  `__wine_unix_lib_mp_teardown` in each; win32u deletes its pthread key), unmaps every view and reserved
  area except KUSER_SHARED_DATA, frees the view/vprot/area bookkeeping, closes cached handle fds, the
  server socket and the Mach message port, deletes `thread_data_key`, frees the NLS tables. Then one
  `dlclose` unloads the whole slot, GUI processes included (§6.6's "STILL LOADED" is gone).
- **New leak found and fixed** (0004): on macOS (and iOS: same `#ifdef __APPLE__`) every process
  creates a system thread for the app's main thread (`apple_spawn_main_thread`, run from the main run
  loop). With several processes the app's main thread would be claimed by each of them in turn; in the
  launcher (no run loop) the unstarted thread leaked its request pipe, 1 fd per process. Skipped when
  started through `__wine_main_inproc`.
- **One unix cwd for all processes** (0006): shown to be a real bug (dirs-nolock). ntdll takes the
  host's `winios_mp_cwd_lock()` in `NtQueryDirectoryFile` (it `fchdir`s into the directory) and around the
  config-dir `chdir` at process start.
- **Per-slot malloc zone** (harness, `mp_slot_zone.c`): each slot's unix libs load `slot<k>/mpzone.dylib`
  instead of libSystem (it re-exports libSystem and overrides malloc/calloc/realloc/free/strdup/
  asprintf...); the zone is destroyed when the slot unloads. A GUI process leaves **~3.1 MB** on the
  unix heap (win32u's window surface and per-process state; a console process ~4 KB of startup
  strings): without the zone that is +3 MB malloc and +1 VM region per GUI cycle (`MP0_ZONE=0`:
  leak-gui fails). The launcher copies the argv a parent passes to a child, since the parent's zone
  can go first.

**Not done / known gaps** (next steps, in order):
1. MP-1 on the phone (MP-2 integration): `wi_wine.c` slot table, router, spawn/exit hooks and reaper as
   in `mp0_launch.c`; `stage-wine-runtime.sh` slots with headerpad, per-slot install names and
   `mpzone.dylib` (re-signed); then "run Notepad++ twice in one app run" with footprint and JIT pool reuse.
   iOS teardown also needs: `winios.c` code ranges dropped, fault-port thread stopped, JIT blocks returned
   to `wi_jit` (not unmapped), signed-code remaps (they are views: covered).
2. Process-wide side effects left: `setlocale` in every process start, KUSER_SHARED_DATA "take-over"
   remaps the shared page for a moment; ~20 `exit()`/`fatal_error` sites still end the whole app; the
   cwd lock is a lock (an `openat`/`fdopendir` listing without `fchdir` would remove it).
3. A process whose threads don't end within 5 s leaves its slot marked broken (no watchdog/kill yet).
4. System processes (`explorer.exe`, `services.exe`, `winedevice.exe`) never end; the launcher simply
   exits when its program queue is done. The app needs the permanent system slot 0 (§4.8).
5. Not tested: x64 (box64ec) processes, a real display driver in several copies, more than 8 slots.

**Ideas for `docs/IDEAS.md`** (proposed; the file was not edited): per-slot malloc zone through a
libSystem re-export shim (frees everything an ended process left on the unix heap, no Wine changes);
the `__wine_unix_lib_mp_teardown` convention for unix libraries with process state; the harness as a
CI gate (`tests/mp0/run.sh` exits non-zero); symbolizing leaks in unloaded copies (`leaks` on a
get-task-allow-signed launcher + `MP_IMAGES=1` slot addresses); MP-1 alone already lets the app go back
to the bottle list instead of the end screen and start the next program without a restart.

## MP-2 status (2026-12-22)

On `main`. **Works on the phone, sound included** (tables below).

**What there is**
- `patches/wine/mp` 0001-0013 on winios/apps 5913063. All MP code in ntdll runs only for a process started
  with `__wine_main_inproc`; a one-slot build still uses `__wine_main` and the environment.
- `scripts/stage-slots.sh` (`WINE_SLOTS=<n> scripts/stage-all.sh ...`, default 3). Slot 0 is `aarch64-unix/`,
  slot k is `aarch64-unix/slot<k>/`: real files, own install names, own `mpzone.so`. The existing Xcode phase
  signs them (`find wine -name '*.so'`). **7.5 MB per extra slot** (14 libraries), 2.4 MB compressed.
- `App/Runtime/wi_slots.c` (slot table, spawn, exit, signal router, reaper) and the session part of
  `wi_wine.c`: when the last process of a session has ended, the server is stopped, its library unloaded, the
  environment and current directory put back, and the app returns to the bottles. A crash or a Wine error is
  shown first, with "Back to Bottles". If anything could not be unloaded, the old end screen stays.
- `-run-then=<path>` (`App/RunHook.swift`): programs one after the other in one app run.

**On the phone** (iPhone 18 Pro, 3 slots, before patch 0013)

| Run | Result |
|---|---|
| 12 x86-64 console programs in a row, JIT | all unloaded, memory flat at 33-35 MB |
| a crash in the middle of a sequence | fine, the next program starts |
| 3 programs without JIT | fine |
| one-slot mode, x86-64 program | runs and exits |
| Doom three times, JIT, Vulkan, `-nosound` | all unloaded, 35 fps |
| Doom with sound | **not unloaded**: `winecoreaudio.so` (and `ntdll.so`, `mpzone.so`, which it links) stayed, the sequence stopped |
| `notepad.exe` after `notepad.exe` | failed (0x140000000 taken, STATUS_IMAGE_NOT_AT_BASE), fixed by 0012 |

With 0012, 0013 and the merged build (Box64 0001-0051, Wine 0070), same phone, same day:

| Run | Result |
|---|---|
| Doom six times, JIT, Vulkan, sound | all unloaded (5 unix libs closed each), 35 fps; 1257 MB free below 8 GB after it (1255 after three silent runs) |
| Doom, Doom, `notepad.exe` | all unloaded |
| `notepad.exe`, `notepad.exe`, `winemine.exe`, no JIT | all unloaded, `winemine.exe` relocated |
| Doom with `-wine-slots=1` | as before |

**End Session** (session menu) ends only the program, not the app; the debugger stays attached. The app calls
`wineserver_inproc_kill_all()` (Wine mp/0014): every process gets SIGQUIT per thread, the usual reaper does the rest.
A thread killed inside MoltenVK, Metal, malloc or the app's code could leave a lock behind that the app needs, so
such a thread goes on until it is back in Windows or slot code (2 s at most, then forced; where it hangs goes to
the log). This holds for every thread that the server ends, see "MP-3 on the phone". Test: `-wine-end=<s>[,<s>...]`. On the phone: Doom ended in play six times per app run,
18 of 18 with JIT and lldb, 6 of 6 without JIT (30 ms). **Known cost:** a killed game doesn't destroy its Vulkan
objects, about 155 MB more per killed Doom (270 to 1050 MB over six). Quitting in the game frees them.

**Sound: cause and fix (0013).** mmdevapi loads the audio driver by name (`__wine_load_unix_lib`), not as the
unix side of a builtin DLL, and on process exit it doesn't unload it. The teardown only went through the
builtin DLLs, so it never closed the driver and never called its `__wine_unix_lib_mp_teardown`: its manager
thread, output unit and notification observers stayed alive too. It has nothing to do with iOS or dyld:
the Mac shows the same three lines as soon as a program plays sound (`tests/mp-app` had no audio driver).
ntdll now keeps a list of libraries loaded by name and closes them in the teardown; it also calls the
library's teardown function when `mmdevapi.dll` is unloaded while the process goes on (since `ios_output.c`
is plain C, dyld really removes the code then, and the manager thread would have crashed).

**Running it on the phone.** Add `-run-then=<path>` for each further program to a `-run-exe` run. With JIT any
program works. Without JIT use `hello-x86_64.exe` (Box64's interpreter): `hello-aarch64-64k.exe` is not signed
as a code page library on the phone, so it can't run without a debugger. Expected for each program:
`slot 0: teardown: ... unix libs closed`, `all slot libraries unloaded`, `RESULT run: program <i> of <n> ended`,
and no `still loaded` line.

**Tests on the Mac**
- `tests/audio/run.sh`: plays through `ios_output.c` and unloads it, three times, as a Mac build and as Mac
  Catalyst (the iPhone's code path: AVAudioSession, RemoteIO, observers).
- `tests/mp0/run.sh`: 16 of 16, now through the app's `wi_jit.c` with a fake debugger. `window` and `leak-gui`
  now check that a real window was created: on this base they first passed with window handle 0.
- `tests/mp-app/run.sh`: 30 of 30. The app's own launcher code and staged PE DLLs, macOS unix libraries, no
  display driver: ARM64 and x86-64 programs one after the other in two bottles, with and without JIT, a crash
  followed by a normal program, a parent with a child, one-slot mode, and programs that play sound (WASAPI,
  muted) with the phone's audio driver built for the Mac: exit after and during playback, and unloading
  `mmdevapi.dll` three times within one process.

**Found on the way**
- dyld never unloads a library with Objective-C metadata: `winecoreaudio.so` was the only one, its output unit
  is now plain C (`ios_output.c`).
- The server left 16 descriptors and about 6 MB behind per session (iOS default limit: 256 descriptors).
  `wineserver_thread_stop()` now releases them; the server library has its own malloc zone.
- The first process reserved all free memory below 8 GB. It now keeps half, later ones an eighth of what is
  left; all can still allocate from what is free.

**Open**
1. Sideloadly signing of the slot copies; a person switching programs in the app by hand.
2. Wine ends threads with a signal wherever they are. One that dies holding a lock of a shared library
   (MoltenVK, Metal, libc) can block the next program. Our own locks are safe, theirs are not.
3. Memory primed by a debugger may not be mappable again after teardown, so each run with JIT may use up part
   of the window below 8 GB. The log line `mem (...)` shows it per run. The size of the reserved areas goes up and down between
   runs (six Dooms: 4221, 2241, 3194, 3747, 2884, 1313 MB); the free space below 8 GB stays the same.
4. MoltenVK objects of an ended program are not freed (MoltenVK is shared and stays loaded).
5. Child processes get no display (null driver): done, see MP-3 below. There is no permanent system slot (MP-4).
6. A fatal error inside ntdll (`exit(1)`) still ends the app.

## MP-3 status (2026-12-22)

**Merged, and run on the phone: see "MP-3 on the phone" below.** The table is the state before that. Patches 0015-0018. A program and the processes it starts run at the
same time, with windows on one desktop, input, Vulkan and sound. **Mac only so far; the iOS side is compiled
only** (Wine's unix libraries, the server, the app without signing). The test for the phone is at the end.

| What | State |
|---|---|
| Pipes, inherited handles, exit codes, `TerminateProcess`, a crashing child, abandoned mutex, own directory and environment, a grandchild that outlives its parent, 10 children in a row, all slots in use | worked already in MP-2 apart from the last (it now waits for a slot that is being freed; error 1450 instead of "not supported"). Mac: ARM64, x86-64, and x86-64 without JIT |
| Windows of several processes on one desktop, Z order across them | Mac, same three |
| Clicks and keys reach the right process; a tap still arrives after the first program has ended | Mac, same three |
| Vulkan in two processes at once, one cut out where the other's window covers it | Mac with MoltenVK: frames counted, layers and masks checked. **Nobody has seen the layers on a screen** |
| Sound from two processes, one ends and the other plays on | Mac: both streams play out, the session is closed once. The `AVAudioSession` calls are compiled only |
| 20 children terminated at any moment while they draw and play | Mac: nothing stuck, every slot clean |

**Design: a driver copy per slot, one desktop image in the app; no owner process.** The compositor moved from
`wineuikit.drv` to `App/Runtime/wi_display.c`. Each driver reports the content and position of its windows and the
Z order of all top-level windows. Why not one owner process:
- A launcher that starts its game and ends would take the desktop with it. An owner that never ends would be a
  process of its own: one more slot, its memory and start time, also for the programs that need only one.
- Pixels would have to go from one process to the other. Here every driver writes to the app's memory directly.
- A driver can go away at any time: the app owns all that is left behind (windows, surfaces, cursor clip) and
  knows whose it is.

How the parts work:
- **Desktop window.** The first process creates it (`claim_desktop`; the claim is passed on if that process dies
  first). It stays when its process ends, the server keeps it. There is no explorer.exe. The server closes a
  desktop on which only the owner of the desktop window is left; that is off now (`keep_desktop`).
- **Input.** The server finds the window for an event in whatever process it is, so any driver can hand events
  in. Every process with a window runs an input thread; the app uses one until its process ends, then another.
- **Z order.** Two processes can report at the same time. Each takes a ticket before it asks the server; a list
  with an older ticket than the current one is refused and its sender asks again.
- **Vulkan.** The layers lie above the desktop image, so `wi_display.c` works out what of each can be seen and
  `wi_vulkan.m` masks the rest. No mask while nothing covers the layer. `WINIOS_VK_COVER=hide` brings back the
  old rule (a partly covered layer disappears), should masks turn out slow or wrong on the phone.
- **Cursor** state (hidden, clipped, moved) is kept in the app and undone when the process that set it ends.
- **Sound.** Deactivating the audio session stops the output of all processes. The app counts who plays
  (`winios_mp_audio_session`) and the last one deactivates it.
- **Locks.** Wine ends and suspends threads with signals. Locks of the app that such threads take now hold signals
  back (`wi_lock.h`), also around `nextDrawable` and Core Animation's flush, which take locks the UI needs.
- **Session.** It goes on while a process runs. When the first program has ended and no window has been visible for
  60 s, the rest is ended and another program can start (before: 10 s, then the app had to be restarted).

**Slots.** 7.5 MB each in the bundle, 2.4 MB compressed; one per process. 3 (the default) is enough for a
launcher and its game. Steam needs 2 processes for the login with a single-process web helper and 3 with a game, plus
short-lived helpers: `WINE_SLOTS=6` (23 MB more than now, 7 MB compressed). With CEF's normal process model it is 6 or more that
stay: 10 to 12. Address space and memory will be the limit there before the slots are (docs/m5/steam.md).

**Tests on the Mac**
- `tests/mp-app/run.sh`: 56 of 56, now with the phone's display driver and MoltenVK. `tests/mp0/run.sh`: 16 of 16.
- `tests/pe-gui/host/run.sh`: 39 checks of the compositor as before (it did not link any more, repaired) and 27
  for two processes without Wine, among them 800 threads killed inside the host functions.
- `tests/gfx-host/run.sh`: also the mask.
- `tests/pe-multiproc`: the Windows program for all of this, `multiproc.exe [console|gui|all|stress|leftover]`.

**On the phone**

```
tests/pe-multiproc/build.sh
WINE_SLOTS=3 scripts/stage-all.sh --x64 --apps --dotnet && scripts/device-build.sh $U <team>
SHOT_NAME=mp3 SHOTS="15 20 25 30 35 40 45 50 55 60 65 70" WAIT=150 scripts/device-jit-test.sh $U $B \
  -wine-hello -wine-gui -wine-exe=multiproc-x86_64.exe -wine-timeout=140 "-wine-tap=201,640@50;201,640@60;201,640@70;201,640@80;201,640@90"
```
The same with `--no-debugger` first, then with `-wine-env=MULTIPROC_PART=stress` (no taps). The program is x86-64: the
ARM64 build is not signed and needs JIT. Expected in `build/wine.log`: no `[multiproc] FAIL`,
`[multiproc] PASS all: 37 passed, 0 failed`, `[multiproc] PASS orphan: 3 passed, 0 failed` (2 and a `SKIP` line if no tap hit),
`display: slot <n> delivers the input now`, `vulkan: surface <n> is partly covered`, `session over: ... another program can start`,
and no `NOT CLEAN` or `still loaded`. With `stress`: `PASS stress: 2 passed, 0 failed`.

Needs eyes: `LOOK 2` in a screenshot (blue, and cyan over its lower right part; the Vulkan layers are not in the app's own
desktop images). Needs ears: `LISTEN` (two tones, then only the higher one). `LOOK 1`, `3` and `4` are also in the desktop images.

**Open**
1. All of it on the phone, above all: two RemoteIO units in one app, the cost of the layer masks.
2. A thread that is ended inside MoltenVK, Metal or malloc can still leave a lock behind, and with several
   processes the others need it at once. 40 kills on the Mac did not hit it. The waiting that the app's End Session
   does for such threads should be used for every process that is terminated while others run.
3. MoltenVK objects of a process that was terminated are not freed (about 60 MB footprint after 20 of them).
4. `WaitForInputIdle` can return early: the input thread of the driver counts as idle.
5. Chromium's sandbox puts its processes on a desktop of its own; not handled (`--no-sandbox`). Services and
   `explorer.exe` (tray icons, `ShellExecute` through it) are MP-4.
6. `tests/pe-gui/host/run-wine.sh` and `tests/pe-input/host` still use the driver interface before MP-3.

## MP-3 on the phone (2026-12-22)

| Test (`multiproc-x86_64.exe`) | With JIT (lldb) | Without JIT |
|---|---|---|
| `all` + `orphan` | last build 5 of 5 (37 + 3 checks) | 1 of 1 |
| `stress`: 20 children terminated while they draw and play | 6 of 6 since the server hands over its signals | 3 of 3 since the safe point |
| End Session, six Dooms in a row | 6 of 6 | 6 of 6 |

`LOOK 2` was seen in a screenshot: cyan over the lower right part of blue. **Nobody has listened to `LISTEN`**; the test only
knows that both streams played out.

Three faults that only the phone showed:
1. **A terminated process left a Metal lock behind** (open point 2 above): `_os_unfair_lock_corruption_abort` in the next
   process's `renderCommandEncoder`. Now the SIGQUIT handler looks where the thread is. Inside system or app code it goes on,
   and the "wine-quitter" thread sends the signal again (`wi_slots.c`, "safe point"; 2 s at most).
2. **A signal got lost with lldb attached**; the process then kept its slot for good. The server now hands the thread to the app
   (`winios_mp_quit_thread`, Wine mp/0019), which sends the signal until the thread has taken it.
3. **CreateProcess failed right after TerminateProcess**: with lldb the threads took over 2 s to end and the start waited
   0.5 s. It now waits for a slot whose threads were told to end (4 to 5 s at most).

`tests/mp0` `dirs-nolock` is a control without the lock, so its outcome is random: wrong listings (what it expects), or
a crash or no error (both count as FAIL). Not a fault of the app.
