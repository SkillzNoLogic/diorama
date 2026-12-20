# M2: first Wine runs on the iPhone (`-wine-hello`)

Device: iPhone 18 Pro (iPhone19,2), iOS 27.0.1, free team 46656N78RW. Date: 2026-12-20.
Goal: ARM64 console `hello.exe` (tests/pe-hello, llvm-mingw, no x18 use) printing through
Wine inside the app.

## 1. How to run

```sh
scripts/stage-wine-runtime.sh                    # build/wine-runtime/ (see §2)
scripts/device-build.sh 00008160-001529522180000A 46656N78RW
# with the Mac lldb JIT server (needed once ntdll primes images through the host hooks):
scripts/device-jit-test.sh 00008160-001529522180000A dev.winios.app.46656N78RW -wine-hello [-wine-fresh] [-winedebug=+loaddll,+virtual,...]
# without a debugger (no executable memory at all):
WAIT=40 scripts/device-jit-test.sh 00008160-001529522180000A dev.winios.app.46656N78RW --no-debugger -wine-hello
```
Output: `build/selftest.txt` (app diagnostics) and `build/wine.log` (everything Wine, the
server and the Windows program write to fds 1/2, plus `[winios …]` launcher lines).

App options (`App/WiniOSApp.swift` `DiagnosticReport.wineHello`): `-winedebug=<channels>`
(default `err+all,warn+all,+loaddll,+module,+process`), `-wine-server-debug=<n>`,
`-wine-jit=none|detach|attached` (default: `attached` with a debugger, else `none`),
`-wine-jit-mb=<n>` (code cache, default 32), `-wine-fresh` (recreate the prefix),
`-wine-timeout=<s>`.

With a debugger, `device-jit-test.sh` turns on signal pass-through for `-wine*` runs:
`settings set platform.plugin.darwin.ignored-exceptions EXC_BAD_ACCESS|EXC_BAD_INSTRUCTION|EXC_ARITHMETIC`
before attaching, and `jit_serve --pass-signals` (SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGUSR1/2,
SIGQUIT, SIGPIPE, SIGALRM, SIGIO, SIGCHLD, … go to the app without stopping). Any other stop
(a brk other than `#0xf00d`, SIGTRAP, SIGABRT, SIGSTOP) ends the server with a backtrace of
the stopped thread in `build/lldb.log`.

## 2. What is bundled

`scripts/stage-wine-runtime.sh` → `build/wine-runtime/` → copied into the app by the
"Bundle Wine runtime" build phase in `project.yml` (a script, so the app still builds when
nothing is staged; it also signs the unix modules where ntdll needs them).

| In the app | Size | From |
|---|---|---|
| `wine/lib/wine/aarch64-unix/ntdll.so` (signed dylib) | 644 KB | `build/wine-ios`, or rebuilt from `vendor/wine` `winios/m2-integrate` via `git archive` when that build lacks the in-process client (see below) |
| `wine/lib/wine/aarch64-windows/ntdll.dll` | 2.36 MB | build/wine-ios, `llvm-strip --strip-debug` (7.9 MB unstripped) |
| `…/kernelbase.dll` | 4.52 MB | (10.4 MB unstripped) |
| `…/ucrtbase.dll` | 2.75 MB | api-ms-win-crt-* resolve to it through apisetschema |
| `…/kernel32.dll` | 1.57 MB | (4.1 MB unstripped) |
| `…/apisetschema.dll` | 0.20 MB | loaded by ntdll.so itself |
| `wine/share/wine/nls/*.nls` (all 78) | 10 MB | `--min-nls` keeps 8 files (4.6 MB) |
| `Frameworks/libwineserver_inproc.dylib` | 860 KB | `build/inproc-server-test/ios/libwineserver_inproc.a`, `-all_load` into a dylib; 5 exports; dlopen'ed |
| `wine/tests/hello-aarch64.exe` | 53 KB | tests/pe-hello |
| total | 22 MB | |

The PE set is hello.exe's transitive import closure (`llvm-objdump -p`) plus what ntdll loads
itself. More DLLs: `--dlls "a.dll b.dll"`.

**Why `WiniOS.app/wine/…` and not `Frameworks/`:** `ntdll.so` derives every path from its
own realpath (`dlls/ntdll/unix/loader.c` `init_paths()`): `dll_dir` = its directory minus
`/aarch64-unix`; `ntdll.dll` and `apisetschema.dll` are opened only from
`dll_dir/aarch64-windows/` (not via WINEDLLPATH); NLS files only from
`data_dir/nls` = `dll_dir/../../share/wine/nls`. With `Frameworks/ntdll.so`, data_dir would be
outside the bundle. So the bundle mirrors an installed Wine. On device a signed dylib outside
`Frameworks/` dlopens fine (verified). Risks: App Store validation (irrelevant) and
Sideloadly, which may not re-sign Mach-O files outside `Frameworks/` (untested; fallback:
ask agent A for a `WINEDLLDIR`/`WINEDATADIR` override on iOS and move ntdll.so to Frameworks/).

**Staging bug found and fixed:** `compile_commands.json` keeps make variables unexpanded
(`-DDATADIR=\"${datadir}\"`); the first rebuilt ntdll.so looked for
`…/wine/lib/wine/../../${datadir}/wine/nls/l_intl.nls`. The script now expands them from the
Makefile.

## 3. How the launch is wired (`App/Runtime/wi_wine.c`)

`wi_wine_launch_ex(opts, prefix, "C:\\hello.exe", argc, argv)`, on the caller's thread:
1. open the run log (`Documents/wine.log` for diagnostics; default
   `Documents/wine-logs/run-<date>-<pid>.log`), `atexit` handler that writes a last line and
   fsyncs (the Windows process's exit is `exit()` of the app);
2. JIT (`wi_jit_init(32 MB)` eager, before ntdll reserves the low 8 GB); `attached` keeps the
   debugger, `detach` calls `wi_jit_detach(true)` before Wine starts;
3. `dlopen` `wine/lib/wine/aarch64-unix/ntdll.so`, resolve `__wine_main`;
   `__wine_winios_set_host_hooks` with the wi_jit table from `ntdll-host-hooks.md` when exported;
4. env: `WINEPREFIX`, `WINEDEBUG`, `LANG=en_US.UTF-8` and `USER` if unset; `WINEDLLPATH`
   unset (not needed);
5. stdin ← /dev/null, stdout/stderr → the log (not a tty, so ntdll wraps fds 1/2 as the std
   handles and kernelbase starts no conhost: `CONSOLE_HANDLE_SHELL_NO_WINDOW`);
6. `dlopen` `Frameworks/libwineserver_inproc.dylib`, `wineserver_thread_start(&fd, prefix,
   {nls_dir = bundle nls, debug_level, on_exit = log + abort on failure})`,
   `wineserver_inproc_setenv(fd)`;
7. `__wine_main(2, {"wine", "C:\\hello.exe"})` on a detached 16 MB pthread `wine-main`.

Prefix (`wi_wine_prepare_prefix`): copies `WiniOS.app/wine/prefix-template` if staged
(agent B's `build/prefix-template/`), else creates `drive_c/windows/{system32,temp}`,
`dosdevices/c: -> ../drive_c`, `z: -> /`; then copies hello.exe to `C:\hello.exe`.

## 4. Device runs

### Run 1-3 (ntdll from `winios/m2-merge`/`m2-integrate` 353d5af, no hooks, no USD relocation)
Both with and without the debugger the run stops at the same point, ~20 ms into `__wine_main`:
```
[winios   0.009s] ntdll.so loaded from /private/var/containers/Bundle/Application/…/WiniOS.app/wine/lib/wine/aarch64-unix/ntdll.so
[winios   0.009s] hooks: ntdll has no __wine_winios_set_host_hooks; running without JIT hooks
[winios   0.017s] wineserver: running in-process, client fd 3, WINESERVERSOCKET=3 WINESERVERMACHPORT=28163
[winios   0.017s] calling __wine_main(2, {"wine", "C:\hello.exe", ...}) on thread 0x16d95b000
err:virtual:map_fixed_area out of memory for 0x7ffe0000-0x7ffe1000
err:virtual:virtual_alloc_first_thread_data wine: failed to map the shared user data: c0000017
[winios   0.018s] exit() called: the Windows process ended (or Wine hit a fatal error); app terminates
```
With lldb: 32 MB pool primed in 1.8 s (0.87 ms/page), signal pass-through active, then
`process state: exited`. So: ntdll.so dlopen from `wine/lib/…`, nls loading (after the
`${datadir}` fix), in-process server start and the client env all work on device; Wine stops
at KUSER_SHARED_DATA (expected: agent A task 3, `wine-ios-build.md` §7).

### Run 4 (ntdll.so from `m2-integrate` 31204cb: USD at 0x7_fffe_0000, real VM limit) — **Wine blocker**
```
err:virtual:virtual_init wine: cannot reserve KUSER_SHARED_DATA at 0x7fffe0000: File exists
```
Same with and without the debugger (so not the wi_jit pool, which is at 0x1_14xx_xxxx).
The launcher now logs the task's address map before `__wine_main` (`log_address_space()` in
`wi_wine.c`). **On iOS 27.0.1 (iPhone 18 Pro, free team, no extended-VA entitlement) the map is:**

| Range | What | Fixed mapping possible? |
|---|---|---|
| 0x0 – 0x1_0000_0000 | `__PAGEZERO` | no |
| 0x1_0000_0000 – 0x1_8000_0000 (2 GB) | app image, dyld, malloc, stacks, **wi_jit pool** (0x1_14…) | yes where free (probe at 0x1_7ffe_0000: ok) |
| **0x1_8000_0000 – 0xF_C000_0000 (~59 GB)** | **dyld shared region** (cache mappings + a 52 GB reserved submap 0x2_F000_0000–0xF_C000_0000, prot r/r) | **no** (0x7_fffe_0000 and 0xF_7ffe_0000: `no space available`) |
| 0xF_C000_0000 – 0x70_0000_0000 | reserved, prot 0/0 (two entries) | no (0x10_7ffe_0000: `no space available`) |
| 0x70_0000_0000 – 0x80_0000_0000 (64 GB) | free; `max_address` = 0x80_0000_0000; `mmap(NULL, 64 GB)` lands at 0x70_0000_0000 | yes (0x70_7ffe_0000, 0x7f_7ffe_0000: ok) |

So 0x7_FFFE_0000 (chosen in `wine-ios-build.md` §7 assuming the shared region ends near
0x2_0000_0000) is inside the shared region. Candidates that keep the low 32 bits 0x7ffe0000:
**0x70_7ffe_0000** (first free 4 GB-aligned slot above the reserved hole) or 0x1_7ffe_0000
(top of the app's own 2 GB; malloc/stacks could already be there in a long-running app).
Owner: **agent A** (`include/wine/winios.h` `WINE_USER_SHARED_DATA_ADDRESS`, rebuild PE side).

**Consequences beyond USD (agent A / architecture):**
- Wine's default PE bases: DLLs 0x1_8000_0000 → inside the shared region → every builtin DLL
  is relocated; hello.exe 0x1_4000_0000 → in the app's 2 GB (probably free).
- Everything that must be **primed through StikDebug** has to be below 64 GB (36-bit address
  encoding in universal.js). Below 64 GB the only free space is the app's own 2 GB
  (0x1_0000_0000–0x1_8000_0000), shared with malloc and thread stacks. The 64 GB at
  0x70_0000_0000+ is free but above StikDebug's limit (our Mac lldb server has no such limit;
  `wi_jit` refuses ≥ 64 GB to stay StikDebug-compatible). Native images + the JIT cache must
  fit in ~1.5 GB of the app area, or StikDebug's address encoding must be widened (its
  `prepare_memory_region` writes 9 hex digits; JS helpers parse 5 bytes).
- ntdll's `reserve_area` ("most free space below 8 GB") will take the rest of the app's 2 GB,
  i.e. malloc's growth area; malloc then falls back to 0x70_…, which works, but the app and
  Wine compete for the only primeable range.
