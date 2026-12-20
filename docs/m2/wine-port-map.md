# M2 — Wine → iOS port map

Wine **12.0-rc3**, tag `wine-12.0-rc3`, commit `c8cb72863a2413b76c292ed9f2bd79cfcd1ecb32`
(2026-12-18), fetched by `scripts/bootstrap-wine.sh` into `vendor/wine`.
Line numbers below are for that commit. Paths are relative to `vendor/wine/`.

Status at time of writing:
- Host tools (winebuild, widl, wrc, winegcc, wmc, makedep, make_xftmpl, sfnt2fon) build on
  macOS 27.3 arm64 → `vendor/wine-build-tools` (`scripts/build-wine-tools.sh`). Use with
  `configure --with-wine-tools=$ROOT/vendor/wine-build-tools`.
- Cross **configure** for iOS succeeds; the Unix side compiles except for about 10 errors in
  8 files (§6). The PE side (`ntdll.dll`, `kernel32.dll`, ARM64X) builds with llvm-mingw 20261215.

---

## 0. The five things that matter most

1. **x18 is the problem nobody listed.** Windows ARM64 and ARM64EC code keeps the TEB pointer in
   `x18` (`include/winnt.h:3217` `register struct _TEB *__wine_current_teb __asm__("x18")`).
   Apple's kernel does not preserve x18 for user code. Upstream Wine on macOS gets around this
   with `os_set_custom_x18_abi_enabled()` (`dlls/ntdll/unix/signal_arm64.c:316-345, 1001-1011,
   1732, 1900-1943, 2076-2091`). That call is **`API_UNAVAILABLE(ios)`** (macOS 26.4+ only) and is
   the first compile error. Without it, every ARM64/ARM64EC PE DLL (all of Wine's own PE side
   plus the emulator DLL) can find x18 cleared after any context switch. **Needs a device spike
   before anything else** (§3.4).
2. **The KUSER_SHARED_DATA page must sit at 0x7ffe0000, which is below 4 GB.** That is impossible
   on iOS. `virtual_map_user_shared_data()` (`virtual.c:4402`) `exit(1)`s if the mmap fails.
   Wine's own PE code hard-codes that address in 6 places (§2.5).
3. **Upstream macOS/ARM64 Wine depends on three macOS-26-only facilities that iOS lacks:** the
   4K-page process mode (`posix_spawnattr_set_4k_page_size_np`, `loader.c:466`), the custom x18
   ABI, and mapping over an 8 GB `__PAGEZERO` (`configure.ac` darwin/aarch64 block plus
   `loader/main.c:46-92`, entitlement `com.apple.developer.cross-architecture-support`). So the
   macOS port is a good starting point for the build system and Darwin APIs, but not for
   memory or the CPU ABI.
4. **16 KB pages already have generic support.** On aarch64, `virtual.c` uses a runtime
   `host_page_size` (`virtual.c:167-169`, set in `virtual_init()` at 3496). It keeps 4 KB
   Windows protections per page in `pages_vprot` and applies the **union** of the 4 KB
   protections to each 16 KB host page (`get_host_page_vprot` 856, `mprotect_range` 1755).
   Wine's own aarch64/ARM64X PE DLLs are linked with **SectionAlignment 0x10000** (checked on
   our built `ntdll.dll`), so their sections never share a 16 KB page.
5. **The in-process wineserver has a ready-made seam.** ntdll already accepts a pre-connected
   server socket through `WINESERVERSOCKET` (`server.c:1692` `server_init_process`). The server
   already turns an accepted socket into a process with one call: `create_process(fd, NULL, 0, …)`
   (`server/request.c:543`). Done in-process: socketpair → server thread calls
   `create_process(fd_server)` → set `WINESERVERSOCKET=fd_client` → call `__wine_main`.
   SCM_RIGHTS fd passing (`wine_server_send_fd` / `receive_fd`) works on the device as-is (M1).

---

## 1. (a) Process and wineserver startup

### 1.1 Client-side startup chain (ntdll Unix side)
| Step | Function | File:line | iOS status |
|---|---|---|---|
| Entry from loader | `__wine_main(argc, argv)` | `dlls/ntdll/unix/loader.c:2091` | Call it from **our app** on a secondary pthread (never returns). |
| Paths | `init_paths()` | loader.c:383 | Uses `dladdr` of ntdll to find `dll_dir`. On macOS/aarch64 `wineloader = …/wine.app/Contents/MacOS/wine` (loader.c:406). Needs an iOS layout. |
| Re-exec decision | `check_command_line()` → `reexec_loader()` | loader.c:2033, 2001 | **Must not exec.** No exec happens when `pre_exec()` returns 0 (Apple, no build_dir, no preloader: loader.c:1970), there is no extra arg, and `dlsym(RTLD_DEFAULT,"wine_main_preload_info")` is non-NULL. So the **app executable must export `wine_main_preload_info`**, and we pass `argv[0]="wine"`. Any other basename that matches a builtin exe triggers `reexec_loader(…, basename)` → `posix_spawn` → EPERM. |
| Exec paths (dead on iOS) | `loader_exec` / `preloader_exec` / `exec_wineloader` | loader.c:474, 447, 493 | `preloader_exec` uses `posix_spawnattr_set_4k_page_size_np` + `POSIX_SPAWN_SETEXEC` (macOS 26 only). Stub out on iOS. |
| Server spawn | `start_server()` → `exec_wineserver()` → `build_path_and_exec()` (`posix_spawn`) | loader.c:549, 522, 248 | Replace with "start the server thread" (or never reach it, see below). |
| Memory init | `virtual_init()` | virtual.c:3482 | See §2. |
| Apple main-thread trick | `apple_main_thread()` | loader.c:1899 | Uses `MPTaskIsPreemptive` and `CFNotificationCenterGetDistributedCenter` (both **unavailable on iOS**, compile errors). It returns early if `!pthread_main_np()`, so it is harmless at runtime when called off the main thread. `#ifdef` it out. |
| Process init | `start_main_thread()` → `server_init_process()` | loader.c:1843, server.c:1692 | Honors `WINESERVERSOCKET` (env, fd number). Otherwise `server_connect()` (server.c:1402): chdir into `/tmp/.wine-<uid>/server-<dev>-<ino>`, `start_server()`, connect to the `socket` file. |
| Server dir | `init_server_dir()` | server.c:1304 | Hard-codes `/tmp`. Android already uses `$WINEPREFIX/.wineserver`; take that path for iOS (`__ANDROID__ \|\| TARGET_OS_IPHONE`). The same change is needed in `server/request.c:623-627`. |
| Mach task port to server | `init_wineserver_port()` | server.c:1525 | `bootstrap_look_up` on a name the server registered with `bootstrap_register2` (`server/mach.c:93`). `servers/bootstrap.h` **is not in the iOS SDK** (compile error), and a sandboxed app can't register launchd names anyway. In-process the server can just use `mach_task_self()`. Delete the exchange. |
| `run_wineboot` | `env.c:1542` (called from `init_environment`, env.c:1953) | | Runs when the prefix is new → `NtCreateUserProcess(wineboot.exe)` → a process spawn. Wineboot then spawns `services.exe`, `rundll32`, and others (`programs/wineboot/wineboot.c:1487`, `1258`, `1481`, `1599`). **For M2: ship a pre-built prefix** (generated by the same Wine build) and skip wineboot. |

### 1.2 New Windows processes
- `NtCreateUserProcess()` `dlls/ntdll/unix/process.c:683` creates the server objects, then
  `spawn_process()` (402, a double `fork()` + `exec_wineloader`). For non-PE files
  `fork_and_exec()` (563) and `__wine_unix_spawnvp()` (470) do the same. **All of these fail
  on iOS.**
- M2: make these return `STATUS_NOT_SUPPORTED` (installers and launchers fail cleanly).
- M5 (child processes): either (a) a "process in a thread group" model that the in-process server
  already almost supports (it tracks processes by socket, not by pid, but ntdll is
  one-process-per-address-space: one `peb`, one `views_tree`, one module list, one
  `user_shared_data`, and so on), or (b) serial "exec in place": tear down and re-init ntdll
  for the child. Both are large. Out of scope for M2.
- Console: `alloc_console()` (`dlls/kernelbase/console.c:404`) spawns `conhost.exe`. That is
  avoided if we start the exe with stdin/stdout/stderr as plain Unix fds (pipes into the app
  log). Wine then wraps them as file handles. `hello.exe` → `WriteFile` → pipe → log.

### 1.3 wineserver as a thread: what the server code assumes
Entry point `server/main.c` `main()` runs, in order: `parse_options`, `signal(...)`,
`init_limits`, `sock_init`, `open_master_socket`, `set_current_time`, `init_signals`,
`init_memory`, `init_directories`, `init_threading`, `init_registry`, `main_loop`
(`server/fd.c:920`).

| Assumption | Where | Change |
|---|---|---|
| Daemonizes with `fork()` + `setsid()` unless `-f` | `open_master_socket()` request.c:822-880 | Run as foreground (`foreground=1`). Skip `fork`. |
| Filesystem master socket + lock file | `acquire_lock()` request.c:744, `create_server_dir()` 577 | Optional. Keep it (unix sockets work in the sandbox) or skip it and inject the socketpair through `create_process(fd,…)` (request.c:543 shows the accept path). |
| **Process-wide cwd**: server `chdir`s into the server dir and `fchdir`s to the config dir for registry saves and to `root_fd` for relative opens | request.c:609/640, registry.c:1870/1966/2090-2120, mapping.c:367-388, fd.c:1923/2079 | ntdll also uses the cwd (`file.c:2632`, process.c:439). Sharing one cwd between the two threads is a race. Fix: convert to `openat`-style calls with stored dir fds, or use per-thread cwd (`pthread_fchdir_np`, private but exported in libsystem_pthread). |
| Installs process-wide signal handlers (SIGCHLD, SIGINT, SIGTERM, SIGHUP, SIGQUIT, SIGIO, SIGXFSZ, maybe SIGSEGV) | `init_signals()` server/signal.c:246 | These would clobber ntdll's handlers. Skip `init_signals` in-process (keep only the handler pipe for timers, if needed). |
| `exit()` / `fatal_error()` everywhere | 16 `exit(` + 48 `fatal_error` in server/*.c; `close_socket_timeout()` request.c:883 exits when the last client leaves | Exiting kills the app. Route through a hook (`wi_server_fatal`), and make "last process gone" end the thread instead of exiting. |
| `setrlimit(RLIMIT_NOFILE)` and `setpriority` | main.c:229, thread.c:190 | Harmless but process-wide. Keep or drop. |
| Kills processes with `kill(unix_pid, SIGKILL)` | `process_sigkill()` process.c:562-571 | unix_pid == our pid → **would kill the app**. Replace with "terminate the Windows process" (ntdll-side exit path). |
| Signals threads | `send_thread_signal()` `server/mach.c:499` (`mach_port_extract_right(process_port, unix_tid)` + `__pthread_kill`) | In-process `process_port = mach_task_self()`. This works as is once the port is set directly. SIGUSR1 (suspend) and SIGQUIT (terminate thread) are handled by ntdll per thread. |
| Task port for memory and context | `init_process_tracing()` mach.c:280, `read/write_process_memory` mach.c:529/552 | Set `process->process_port = mach_task_self()`. `bootstrap_register2` in `init_tracing_mechanism()` mach.c:93 goes away (compile error: no `servers/bootstrap.h`). |
| Global state | `current`, `global_error`, object lists, `server_dir`, `config_dir_fd` … all globals in one single-threaded event loop | Fine as long as only the server thread touches them. Build the server as its own dylib (`libwineserver.dylib`, `main` renamed `wine_server_main`). Two-level namespace keeps names like `fatal_error` from clashing with ntdll. |
| `inproc_device` (ntsync) | `server/inproc_sync.c:47` opens `/dev/ntsync` | Linux only. Absent on Darwin. Fine. |
| Shared-memory sections are files in the server dir | `server/mapping.c` (`create_temp_file`) | Works in the sandbox (needs a writable server dir, see §1.1). |

Size: about 1–2 weeks for a booting server thread. Most of it is cwd and exit hygiene.

---

## 2. (b) Executable memory, PE images, page size

### 2.1 Page-size model (already present)
- `page_size/page_shift` = 4 KB (Windows) is a constant. `host_page_size/mask` is a runtime value
  on aarch64 (virtual.c:163-172, 3496). It exists for 16K/64K Linux kernels (Asahi etc.).
- Per-4K-page protection bytes: `pages_vprot` (2-level table, `set_page_vprot`,
  `get_page_vprot`).
- `get_host_page_vprot()` (856) ORs all 4K vprots in a host page. `mprotect_range()` (1755)
  applies that union. **Semantics are lenient**: a 4K guard or no-access page inside a 16K page
  is not enforced; a 16K page holding both code and data becomes RWX.
- `map_file_into_view()` (2185): if the file offset or size isn't host-page aligned it falls
  back to `pread()` into anonymous memory. Unaligned image sections therefore load correctly.
- `map_pe_header()` (2552): header mmap is truncated to a host page; the rest is read with
  `pread`.
- `virtual_handle_fault()` (4549): guard pages, write-watch, and **W^X emulation** for macOS
  (`write_exec_disallowed`, detected by `is_write_exec_disallowed()` 2625). It drops PROT_EXEC
  from writable pages and then flips protections on fault (`mprotect_range(..., VPROT_EXEC)`
  at 4549+50 and 4549+64). **On iOS that flip to r-x fails** for anything the debugger hasn't
  primed, and (per M1 `protect`) even a primed page can't go RW→r-x. It must go through the
  alias scheme instead.
- `get_host_addr_space_limit()` (2588) returns a hard-coded `0x7ffffe000000` on Apple. iOS
  without extended-VA is far smaller (M1: 64 GB reservations OK, 256 GB fail). Use the generic
  `_WIN64` probing branch, and set `user_space_limit` / `address_space_limit` to match.
- Apple-specific reservations use `mach_vm_map` / `mach_vm_region` / `mach_vm_deallocate`
  (`anon_mmap_tryfixed` 587, `reserve_area` 621). **`<mach/mach_vm.h>` is "unsupported" in the
  iOS SDK** (compile error). Switch to `vm_map` / `vm_region_64` / `vm_deallocate`, which are
  identical on a 64-bit task.

### 2.2 Every place memory becomes executable
All go through `mprotect_exec()` (1733) ← `mprotect_range()` (1755) ← `set_vprot()` /
`set_protection()` (1808). The callers:
- **PE images**: `map_image_into_view()` (2886). It maps the header, then each section via
  `map_file_into_view()` (`mmap(MAP_PRIVATE|MAP_FIXED, fd)` or `pread`), applies relocations
  (`process_relocation_block` 2829), runs ARM64X/ARM64EC fixups (`update_arm64x_mapping` 2743,
  `update_arm64ec_ranges` 2673), and finally sets per-section vprot including `VPROT_EXEC`
  (end of the function, `set_vprot(..., vprot)`). Reached from:
  - `virtual_map_image()` 3260 / `map_image_view()` 3192 ← `virtual_map_section()` 3347 ←
    `NtMapViewOfSection[Ex]` 6239/6318 (all DLL and EXE loads from the PE-side loader),
  - `virtual_map_builtin_module()` 3596 (Wine's own PE DLLs),
  - `virtual_map_main_module()` 3641.
- **Anonymous exec memory**: `allocate_virtual_memory()` 5002 / `NtAllocateVirtualMemory`
  with `PAGE_EXECUTE_*`, and `NtProtectVirtualMemory()` 5432. These serve JITs, .NET, the
  emulator's code cache, and thunks.
- `virtual_set_force_exec()` 4955 (forces exec on all readable pages; 32-bit legacy only).
- Unix-side signal trampolines and syscall thunks live in the ntdll dylib (signed, fine).

### 2.3 What iOS needs here (hook design for `wi_*`)
On iOS a page can only become executable like this: mmap anon → mprotect r-x → **debugger
writes once** (priming) → later writes go through a `vm_remap` RW alias. File mappings with
PROT_EXEC never work (unsigned file).
Proposed change, confined to virtual.c:
1. `#ifdef __WINIOS__` in `mprotect_exec()`: never call `mprotect(...PROT_EXEC)` directly. For
   exec requests call `wi_exec_make_rx(host_base, host_size)`, which ensures the 16K pages are
   anonymous, r-x and primed (bulk prime via the debugger bridge; cached per page) and returns
   an RW alias. Pages that are exec **and** write (RWX union) stay r-x at the Windows address.
   Writes are then emulated: a write fault in `virtual_handle_fault()` does the store through
   the alias. This is slow and needs instruction decoding, but it is rare for 64K-aligned
   images.
2. `map_image_into_view()` on iOS: for sections that will become exec, don't
   `mmap(fd, MAP_PRIVATE)`. Instead `pread` into the RW alias after `wi_exec_make_rx` (the order
   is required by M1 `appmap-rw` vs `appmap-rx`). Relocations and ARM64X patching then also
   write through the alias. This is simplest if the image view is created r-x+primed for
   exec ranges **before** contents are written. In practice: compute the section layout first,
   prime, then fill.
3. **x64 code (the main target) does not need to be host-executable.** Under ARM64EC the
   emulator reads x64 code as data and runs its own JIT cache. Only ARM64/ARM64EC
   PE code needs real exec: Wine's DLLs plus the emulator DLL, about 40–80 MB if every builtin
   is loaded, much less for a console app. So `VPROT_EXEC` on pages that `is_emulated_code`
   says are x64 can map to plain `PROT_READ`. ntdll already knows code ranges per page
   (`arm64ec_view` bitmap, `set_arm64ec_range` 1100, `is_emulated_code` 2642).
4. Emulator JIT cache: the emulator calls `NtAllocateVirtualMemory(PAGE_EXECUTE_READWRITE)`.
   Give it a dedicated path, `wi_jit_alloc()`: a pre-primed pool with an RW alias. Box64 and FEX
   both support a separate write address with some work.
5. Builtin-DLL fast path: at startup, prime one region big enough for the builtin PE DLLs we
   ship, then load builtins at relocated bases inside it (`virtual_map_builtin_module` with
   a `limit_low/high` inside the pool). This avoids per-DLL debugger round-trips (5 MB/s over
   USB per M1).

### 2.4 Low 4 GB
- `virtual_init()` reserves `low_range` 0x10000–0x40000000 (and `high_range` on 32-bit). On iOS
  this silently fails, which is fine.
- **Windows x64 EXEs without relocations** (old `/DYNAMICBASE:NO` builds at 0x400000)
  **cannot load**. Modern ones (base 0x140000000 with relocs) are fine.
- `MEM_32BIT` / `zero_bits` allocations below 4 GB fail → `STATUS_NO_MEMORY`. Rare in x64 apps.
- WoW64/32-bit: out (M1).

### 2.5 KUSER_SHARED_DATA at 0x7ffe0000 (blocker)
- Unix side: `user_shared_data = (void *)0x7ffe0000` (virtual.c:194), mapped by
  `virtual_map_user_shared_data()` (4402, `exit(1)` on failure).
- PE side has hard-coded readers: `dlls/ntdll/thread.c:38`, `dlls/kernel32/process.c:42`,
  `dlls/kernel32/sync.c:45`, `dlls/kernelbase/memory.c:43`, `dlls/kernelbase/sync.c:42`,
  `dlls/win32u/message.c:48` (plus `ntoskrnl.exe/instr.c:493`). For Wine's own code, patch
  these to read an exported `__wine_user_shared_data` pointer (or a fixed address ≥ 4 GB).
- Third-party x64 code reads `SharedUserData` (0x7ffe0000) directly: inlined `GetTickCount`
  variants, Chromium/CEF, games, anti-cheat. The ARM64EC emulator must redirect guest
  address range 0x7ffe0000–0x7ffe0fff. That is a few lines in Box64's memory-access path or
  in a fault handler. For native ARM64 third-party code it needs a SIGSEGV + decode + emulate
  fallback.

---

## 3. (c) Darwin assumptions that iOS breaks, and upstream arm64 macOS status

### 3.1 Upstream status
Wine 12 **does** build for aarch64 macOS natively (configure.ac darwin block,
`HOST_ARCH=aarch64` case):
- loader built as `wine.app` (codesigned with `loader/wine_arm64_entitlements.plist` =
  `com.apple.developer.cross-architecture-support`, plus a provisioning profile. configure
  warns that "Wine will crash on launch on an unmodified macOS system" without these),
- `-Wl,-segalign,0x4000,-pagezero_size,0x200000000 -no_fixup_chains -x86_64_layout_emulation`,
- 8 GB pagezero that `loader/main.c:init_reserved_areas()` mmaps over (`MAP_FIXED`) to free the
  low address space,
- processes re-exec'd in **4K-page mode** (`preloader_exec`, loader.c:462-468),
- the x18 custom ABI (macOS 26.4).
No preloader on aarch64 (`wine_use_preloader=no`). Every one of these special facilities is
macOS-only. iOS gets the Darwin code paths but none of the special treatment: 16K pages, no
low 4 GB, no x18 ABI, no spawn.

### 3.2 Compile-level breakage (found by the actual cross build, §6)
| What | Where | Fix |
|---|---|---|
| `os_set_custom_x18_abi_enabled` / `os_custom_x18_abi_enabled` unavailable | signal_arm64.c 318-343, 1732, inline asm 1006, 1907, 1943, 2080, 2091 | See §3.4. |
| `mach_vm_*` unsupported | virtual.c 596-656 | `vm_map`/`vm_region_64`/`vm_deallocate`. |
| `servers/bootstrap.h` missing | ntdll server.c:1475, server/mach.c:49 | Remove the Mach port exchange in-process (§1.3). |
| `MPTaskIsPreemptive`, `CFNotificationCenterGetDistributedCenter` | loader.c:1911-1917 | `#if !TARGET_OS_IPHONE`. |
| `IOKit/ps/IOPSKeys.h` (power sources), `IOServiceGetMatchingService` SMBIOS/platform expert | system.c:66-67, 2368-2466 | Headers missing from the iOS SDK (IOKit.framework ships only partial headers). Stub the IOKit SMBIOS and platform-expert lookups and battery info. |
| `IOKit/serial/ioss.h` | serial.c:46 | Stub serial ioctls. |
| `D_TTY`/`D_DISK`/`D_TAPE` (sys/conf.h), `VLNK` | file.c:7108-7117, 2317 | Missing from the iOS SDK. Define or `#ifdef`. |

### 3.3 Link and runtime-level Darwin dependencies
- `dlls/ntdll/Makefile.in:8` `UNIX_LIBS = $(IOKIT_LIBS) $(COREFOUNDATION_LIBS) $(CORESERVICES_LIBS)…`.
  IOKit and CoreServices exist as iOS frameworks, but the configure-chosen sets need checking per
  module. Other unix libs request **AppKit** (winemac.drv, excluded), **ApplicationServices** and
  **CoreText** (gdi32/win32u font paths), **DiskArbitration** (mountmgr.sys: no iOS equivalent),
  **SystemConfiguration**, **Security**, CoreAudio/AudioUnit/CoreMIDI (winecoreaudio.drv, to
  adapt), OpenCL (absent on iOS). For M2: build only ntdll, win32u (headless), and the server.
  Disable `winemac.drv`, `mountmgr.sys` unix part, `winecoreaudio.drv`, `opencl`.
- dyld: `get_image_address()` uses `TASK_DYLD_INFO` (loader.c:1831). Works on iOS.
  `_NSGetEnviron` works.
- Loader: there is no `wine` executable on iOS. The **app binary is the loader**. It must:
  export `wine_main_preload_info` (an empty list `{0,0}` is fine: low memory is unavailable
  anyway), `dlopen` ntdll.so from the bundle, and call `__wine_main` on a non-main thread.
  The macOS `pagezero_size`/`segalign` flags must **not** be applied to the app.
- Unix modules: on Darwin `DLLEXT=""`, so Unix libs are Mach-O dylibs named `*.so`
  (`UNIXLDFLAGS = -dynamiclib -install_name @rpath/$(UNIXLIB)`). They must be copied into
  `Frameworks/` (or the bundle's wine dir) and signed. `init_paths` locates them relative to
  ntdll (`aarch64-unix/`, `aarch64-windows/`; `get_so_dir`/`get_pe_dir` loader.c:259/271). PE DLLs are
  plain data files and can live anywhere in the bundle (read-only is fine).
- Signals versus the JIT debugger: Wine depends on SIGSEGV/SIGBUS (guard pages, W^X
  emulation, write watches, page emulation, x18 repair). With lldb attached, EXC_BAD_ACCESS
  stops in the debugger first. The JIT enabler must pass these exceptions through, or detach
  after priming. Check with StikDebug.
- Exit: `NtTerminateProcess` → `exit()` ends the app. That is acceptable for M2 (the app
  relaunches). For a CrossOver-like UX, hook process exit to unwind the Wine thread instead.

### 3.4 x18 on iOS (top risk)
The Unix side gets the TEB from pthread TSD (`unix_private.h:138`) and is fine. All **PE-side
ARM64 and ARM64EC code** uses x18 as the TEB pointer. Options, cheapest first:
1. **Device spike first:** does iOS 27 actually clobber x18 for user threads (zero on context
   switch or exception return)? Set x18, spin and yield, check. If it is preserved, skip the
   rest.
2. Fault-and-repair: the low 4 GB is `__PAGEZERO`, so any `[x18+off]` with x18==0 faults.
   The SIGSEGV handler checks "x18==0 and the faulting instruction's base register is x18" →
   set x18 = TEB (from the thread's TSD) → retry. This breaks if code copied x18 before it
   was cleared and then compares it. That is rare.
3. Rebuild Wine's own PE DLLs with `-ffixed-x18` and change `NtCurrentTeb()` to read TEB
   from `TPIDR_EL0`, if XNU preserves the user-writable TPIDR_EL0 on iOS (check). Third-party ARM64
   binaries still need option 2. ARM64EC x64 code is fine: the emulator keeps guest GS itself.
   It still reaches Wine's ARM64EC DLLs, which use x18.
4. Restore x18 in the signal-return path and at every unix→PE transition. Wine already does
   this at syscall returns (signal_arm64.c 1029-1037), but preemption isn't covered.

---

## 4. (d) ARM64EC / WoW64 emulator interface (how Box64 or FEX plug in)

### 4.1 x64 apps → ARM64EC (the v1 path)
- Wine must be configured with `--enable-archs=arm64ec,aarch64`. Builtin PE DLLs become
  **ARM64X** hybrids (checked: our `ntdll.dll` = `IMAGE_FILE_MACHINE_ARM64X`, EC view
  `ARM64EC`, SectionAlignment 0x10000, ImageBase 0x180000000) in `aarch64-windows/`.
- When the main exe is AMD64, the process runs as ARM64EC: `load_arm64ec_module()`
  `dlls/ntdll/loader.c:4269` (called at 4490) reads **`HKLM\Software\Microsoft\Wow64\amd64`
  (default value, REG_SZ)**. Default `xtajit64.dll`. It loads
  `C:\windows\system32\<name>` and calls `arm64ec_process_init(module)`
  (`dlls/ntdll/signal_arm64ec.c:199`).
- The emulator DLL must be **ARM64EC** and export (`dlls/xtajit64/xtajit64.spec`, Wine's stub
  that just errors "x64 emulation not implemented"):
  - data/entry exports used as dispatch pointers: `DispatchJump`
    (`__os_arm64x_dispatch_fptr`), `RetToEntryThunk` (`__os_arm64x_dispatch_ret`), `ExitToX64`
    (`__os_arm64x_dispatch_call_no_redirect`), `BeginSimulation`;
  - functions: `ProcessInit`, `ProcessTerm`, `ThreadInit`, `ThreadTerm`,
    `ResetToConsistentState`, `UpdateProcessorInformation`, `FlushInstructionCacheHeavy`,
    `NotifyMapViewOfSection`, `NotifyUnmapViewOfSection`, `NotifyMemoryAlloc`,
    `NotifyMemoryFree`, `NotifyMemoryProtect`, `BTCpu64FlushInstructionCache`,
    `BTCpu64IsProcessorFeaturePresent`, `BTCpu64NotifyMemoryDirty`,
    `BTCpu64NotifyReadFile`.
- Our app selects the emulator by writing the registry value, e.g.
  `[HKLM\Software\Microsoft\Wow64\amd64] @="libarm64ecfex.dll"`, or Box64's `box64ec`
  output. **`vendor/box64/wine/box64ec/` exists** (ARM64EC build via
  `wine/toolchain_mingw_arm64ec.cmake`): Box64 now has an ARM64EC frontend, so Box64 with its
  16K-page support is a viable choice here, not only FEX.
- ntdll tracks which pages hold x64 code via `arm64ec_view` (`alloc_arm64ec_map` virtual.c:2654,
  `is_emulated_code` 2642), filled from image CHPE metadata.

### 4.2 x86 (32-bit) → WoW64 (postponed)
`dlls/wow64/syscall.c:935` reads `HKLM\Software\Microsoft\Wow64\x86` (default `xtajit.dll`
on ARM64). The CPU DLL exports `BTCpuSimulate`, `BTCpuProcessInit`, `BTCpuThreadInit`,
`BTCpuGetContext`/`SetContext`, `BTCpuResetToConsistentState`, `BTCpuNotify*`,
`BTCpuFlushInstructionCache2`, `__wine_get_unix_opcode`, … (syscall.c:1019-1076). Box64's
`wowbox64.dll` fits here. Blocked by the no-low-4GB rule.

---

## 5. (e) Proposed order: "ARM64 console hello.exe prints on iOS"

| # | Step | Est. |
|---|---|---|
| 0 | **Device spikes**: (a) x18 preservation, (b) can lldb/StikDebug pass EXC_BAD_ACCESS through to our signal handler, (c) mmap a signed dylib's neighbourhood + `dlopen` of a `.so`-named signed dylib from the bundle. | 2–3 d |
| 1 | `scripts/build-wine-ios.sh`: configure as in §6, with `--disable-winemac-drv` etc. Patch the ~10 compile errors behind `#if TARGET_OS_IPHONE` / `__WINIOS__`. Produce `ntdll.so`, `win32u.so`, the server dylib, and PE side (`aarch64,arm64ec`). Keep patches as a quilt-style series in `patches/wine/`. | 3–5 d |
| 2 | Packaging: copy `lib/wine/aarch64-unix/*.so` → bundle, sign; `aarch64-windows/*` as resources; `wine_main_preload_info` + `__wine_main` call in `App/Runtime` on a dedicated pthread with `argv = {"wine", "C:\\hello.exe"}`, `WINEPREFIX` in Application Support, stdout/stderr pipe → in-app log. | 2–3 d |
| 3 | In-process wineserver: build `server/` as a dylib, `wine_server_main()` in a thread, foreground, no signals, no exit, socketpair + `create_process()`, `WINESERVERSOCKET`. Mach task-port shortcut, cwd → `openat`/per-thread cwd, `process_sigkill` hook. | 1–2 wk |
| 4 | Memory: `get_host_addr_space_limit` probe, `mach_vm` → `vm`, USD relocation (§2.5) including the six PE-side constants, exec path via `wi_exec_make_rx` for images (§2.3 items 1, 2, 5), disable the W^X flip path. | 1–2 wk |
| 5 | x18 fix as decided by the spike (§3.4). | 2 d – 1 wk |
| 6 | Prefix: generate a matching prefix offline (run wineboot once under this Wine on a Linux arm64 box or a macOS build) and ship it as a template copied into each bottle. Skip `run_wineboot` when the template exists. Stub `NtCreateUserProcess` → `STATUS_NOT_SUPPORTED`. | 3–5 d |
| 7 | Debug to first output: `ARM64 hello.exe` (llvm-mingw `aarch64-w64-mingw32-clang hello.c`) prints via `WriteFile` → pipe → app log. | 1–2 wk |
| 8 | Then x64: emulator DLL (Box64 `box64ec` or FEX `libarm64ecfex`) built ARM64EC with llvm-mingw, registry value §4.1, JIT pool (`wi_jit_alloc`), USD guest remap. | 2–4 wk |

Total to "ARM64 hello prints": about **5–8 weeks** of focused work. To "x64 hello prints": about **+3–5 weeks**.
This fits the M2 estimate (1–3 months).

---

## 6. Cross-configure for iOS: what was tried and the result

Build dir `build/wine-ios-probe` (throwaway):
```
PATH=/opt/homebrew/opt/bison/bin:$ROOT/vendor/llvm-mingw/bin:$PATH
S=$(xcrun --sdk iphoneos --show-sdk-path)
$ROOT/vendor/wine/configure --host=aarch64-apple-darwin --build=aarch64-apple-darwin27.3.0 \
  --with-wine-tools=$ROOT/vendor/wine-build-tools --enable-archs=aarch64,arm64ec --disable-tests \
  --without-x --without-freetype --without-gnutls … (all optional libs off) \
  CC="xcrun --sdk iphoneos clang -target arm64-apple-ios27.0 -isysroot $S" \
  CXX="… clang++ …" LDFLAGS="-target arm64-apple-ios27.0 -isysroot $S"
```
Notes:
- Use `--host=aarch64-apple-darwin`, **not** `aarch64-apple-ios`. configure.ac keys all Darwin
  logic on `host_os = darwin*`. An `ios` host_os would fall into the generic/Linux branch (ELF
  flags, `-Wl,-z,defs`).
- **configure: succeeded** (34 s). It still picks macOS settings: `WINELOADER_PROGRAMS=wine.app`,
  pagezero/`x86_64_layout_emulation` flags, `APPKIT_LIBS`, `winemac.drv` enabled. A proper iOS
  build needs a small configure.ac patch (or `--disable-winemac-drv` and friends) and must not
  build `loader/wine.app`.
- **PE side** (llvm-mingw 20261215): `dlls/ntdll/aarch64-windows/ntdll.dll` and
  `dlls/kernel32/aarch64-windows/kernel32.dll` build (ARM64X). Needed the `nls/*.nls` links
  that `build-wine-tools.sh` now creates (wrc: "unable to load locale.nls").
- **Unix side**, `make -k dlls/ntdll/ntdll.so server/wineserver dlls/win32u/win32u.so`:
  - win32u: all Unix objects compile.
  - server: 44/45 compile; `server/mach.c` fails (`servers/bootstrap.h` not found).
  - ntdll Unix: 15 of 22 .c files compile; the 7 failures:
    - `virtual.c`: `mach_vm.h unsupported`, then `mach_vm_map`/`mach_vm_region`/`mach_vm_deallocate`
    - `signal_arm64.c`: `os_set_custom_x18_abi_enabled`/`os_custom_x18_abi_enabled` "not available on iOS"
    - `server.c`: `servers/bootstrap.h` not found
    - `loader.c`: `MPTaskIsPreemptive`, `MPCurrentTaskID`, `CFNotificationCenterGetDistributedCenter`
    - `system.c`: `IOKit/ps/IOPSKeys.h` not found (more IOKit errors likely hidden behind it)
    - `serial.c`: `IOKit/serial/ioss.h` not found
    - `file.c`: `D_TAPE`, `D_DISK`, `D_TTY`, `VLNK` undeclared
  - Linking was not attempted.

The Unix side is therefore **about 10 small, mechanical compile fixes** away from building. The real
work is the runtime model (§1–§4), not the build.
