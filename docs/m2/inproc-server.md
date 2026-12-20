# M2: wineserver as a thread inside the app

Status (2026-12-20): **implemented, and the test harness passes on the macOS host and on an
iPhone (iOS 27.0.1)** (§3.1, §3.3).

Branches:
- `winios/inproc-server` in `vendor/wine-server-wt`: the series on plain `wine-12.0-rc3`.
- `winios/m2-merge` in `vendor/wine`: `winios/ios-build` + a revert of its patch 0007 + this
  series. This is the branch to build the iOS Wine from.

`patches/wine/inproc-server/` holds the m2-merge version, which applies on top of
`winios/ios-build`: 0001 is the revert, 0002–0008 are this series. The test harness is in
`tests/inproc-server/`.

This doc builds on `wine-port-map.md` §1 (a): the startup chain and the list of the server's
process-wide assumptions.

---

## 1. Design

```
 App process (one pid, one task)
 ┌───────────────────────────────────────────────────────────────────────────┐
 │ host thread                      server thread "wineserver"               │
 │ wineserver_thread_start() ──────► init_server(), then main_loop()          │
 │   ◄── start pipe (status) ─────── (kqueue/poll over all server fds)        │
 │ new_client(): socketpair, ──────► control pipe: {NEW_CLIENT, fd}           │
 │   server end via ctl pipe          create_process(fd) + create_thread      │
 │   ◄── ack pipe (status) ──────────                                         │
 │ setenv WINESERVERSOCKET=<fd>                                               │
 │        WINEINPROCSERVER=1                                                  │
 │        WINESERVERMACHPORT=<name>                                           │
 │                                                                           │
 │ Wine thread(s): __wine_main ─► server_init_process(): uses the inherited  │
 │   socket, receives the request fd, sends its reply/wait pipes (SCM_RIGHTS)│
 │   init_wineserver_port(): mach_msg to the server's port name (same task), │
 │   sends its message port only (never the task port)                       │
 └───────────────────────────────────────────────────────────────────────────┘
```

- **All server state stays on the server thread.** Other threads reach it only through the
  control pipe, which the main loop polls like any other fd. `wineserver_inproc_new_client()` and
  `wineserver_thread_stop()` are serialized by one mutex. No server global is touched from two
  threads.
- **Clients are socketpairs, not connections to a master socket.** The server end goes through
  the same path as an `accept()`ed connection (`create_process(fd, NULL, …)` +
  `create_thread(-1, …)`), so the wire protocol is unchanged. ntdll gets the client end through
  the existing `WINESERVERSOCKET` mechanism (the same one used for child processes).
- **No fork, lock file or master socket** in-process. Only one app instance runs at a time, and
  nothing else can connect.
- **Mach:** **the task port is never sent.** On iOS the task control port is immovable:
  putting `mach_task_self()` in a Mach message kills the process instantly, with no crash log
  (measured on device). The server sets the client process's task port to `mach_task_self()`
  itself. The client sends only its message port (handle 2, used by `get_handle_mach_port`),
  straight to the server's receive-port name (same task, so names are shared), not via a
  bootstrap lookup.
- **Thread ports are not extracted either.** `mach_port_extract_right` is not used in-process.
  The client's `unix_tid` (its `mach_thread_self()` name) is already valid in our own space, so
  `get_thread_mach_port()` returns it directly. That path serves thread signals
  (`__pthread_kill`), priorities (`thread_policy_set`) and x86 debug registers.
- **Nothing calls `task_suspend(mach_task_self())`.** `write_process_memory` skips the
  suspend/resume pair for our own task.
- **Exit:** every `exit()`/`fatal_error()` in the server goes through
  `server_exit(status, message)`. In-process this calls the `on_exit` callback and ends the
  server thread with `pthread_exit()`. A fatal error with no callback aborts with a
  `wineserver: in-process server failed …, aborting` message. A failure during startup is
  returned from `wineserver_thread_start()` as -1.
- **Signals:** in-process the server installs no handler at all. Its thread blocks every
  asynchronous signal, including SIGPIPE, so a write to a dead client returns EPIPE. It leaves
  SIGSEGV/SIGBUS/SIGILL/SIGFPE/SIGTRAP/SIGABRT/SIGSYS unblocked. ntdll's handlers can never
  run on the server thread for an async signal.
- **Our own pid is never signalled.** The server treats a Windows process whose unix pid is
  `getpid()` as dead as soon as its threads are gone. It never calls `kill(pid, 0/SIGKILL)` on it.

### API (`server/wineserver_inproc.h`, no Wine headers needed)

```c
struct wineserver_inproc_options {
    unsigned int size;          /* sizeof(struct wineserver_inproc_options) */
    const char  *nls_dir;       /* dir containing l_intl.nls (NULL: standard locations) */
    int          debug_level;   /* like wineserver -d<n>, traces to stderr */
    int          idle_timeout;  /* s after last process exits; 0 = persistent (default) */
    wineserver_exit_callback on_exit;   /* void (*)(int status, const char *msg, void *ctx) */
    void        *context;
};
int  wineserver_thread_start( int *client_fd_out, const char *prefix_dir,
                              const struct wineserver_inproc_options *options /* may be NULL */ );
int  wineserver_inproc_new_client( int *client_fd_out );  /* another process slot */
int  wineserver_inproc_setenv( int client_fd );  /* WINEINPROCSERVER, WINESERVERSOCKET, WINESERVERMACHPORT */
unsigned int wineserver_inproc_mach_port( void );
int  wineserver_thread_stop( void );  /* flush registry, stop + join; returns exit status */
```

The library build (`-DWINESERVER_LIBRARY`, no `main()`) is pre-linked with
`ld -r -exported_symbols_list`. Only these 5 functions stay global, so the server's generic
names (`current`, `fatal_error`, `debug_level`, `main_loop`, `create_process` …) can't clash with
the app, Box64 or ntdll.

---

## 2. What changed, per commit

| # | Commit | Files | Change |
|---|---|---|---|
| 1 | `server: Use directory fds instead of changing the current directory.` | fd.c, mapping.c, registry.c | `open_fd()` uses `openat`/`mkdirat` on the root fd instead of `fchdir(root)`. Registry load/save uses `openat`/`fstatat`/`renameat`/`unlinkat` on `config_dir_fd`. Anon-mapping temp files use `openat`/`unlinkat` on the chosen dir fd. No behaviour change for the standalone server. |
| 2 | `server: Add an in-process mode that runs the server as a thread.` | inproc.c (new), wineserver_inproc.h (new), Makefile.in, main.c, request.c/h, signal.c, unicode.c, mach.c (accessor only) | API and control pipe. `main()` split into `init_server()` + `main_loop()`, with `main()` left out under `WINESERVER_LIBRARY`. `create_server_dir()` only opens the dirs: no `chdir`, except that the standalone server still `fchdir`s to the server dir for its relative `lock`/`socket` names. In-process: server dir is `<prefix>/.wineserver/server-<dev>-<ino>`; `open_master_socket()` skips stdio, fork, lock and socket; `init_signals()` does nothing; `exit()` → `server_exit()`; explicit nls dir. |
| 3 | `server: Skip the Mach bootstrap registration in-process and build mach.c for iOS.` | mach.c | No `bootstrap_register2` in-process; sender audit check trusted in-process; no `task_suspend(mach_task_self())` in `write_process_memory`. iOS: no `servers/bootstrap.h`; `mach_vm_*` → `vm_*` wrappers. |
| 4 | `server: Never signal the unix process that the server itself runs in.` | process.c | `start_sigkill_timer`/`process_sigkill`: pid == `getpid()` → `process_died()` immediately, no `kill()`. |
| 5 | `ntdll: Support connecting to an in-process wineserver.` | unix/server.c, loader.c, unix_private.h | `is_inproc_server()`: always on iOS (`TARGET_OS_IPHONE`), else `WINEINPROCSERVER=1`. `server_init_process` requires `WINESERVERSOCKET` (still runs `setup_config_dir()` and goes back to the initial dir) and never starts a server. `init_wineserver_port` uses `WINESERVERMACHPORT` and has no bootstrap code on iOS. `__wine_main` skips `check_command_line` (no re-exec, no preloader). `start_server`/`reexec_loader`/`exec_wineloader` refuse. |
| 6 | `ntdll: Fail process creation cleanly with the in-process wineserver.` | unix/process.c | `NtCreateUserProcess` and `__wine_unix_spawnvp` → `ERR(...)` + `STATUS_NOT_SUPPORTED`. `spawn_process`/`fork_and_exec` are only reachable through them. |
| 7 | `server: Never transfer the task port in-process; use mach_task_self() directly.` | server/mach.c, thread.c/h, ntdll unix/server.c | Device fix. `init_process_tracing` sets `process_port = mach_task_self()` in-process and only receives handle 2. `finish_process_tracing` doesn't deallocate it. New `get/put_thread_mach_port()` use `unix_tid` directly in-process instead of `mach_port_extract_right` (signals, priorities, debug regs). ntdll and the harness no longer send handle 1 in-process. |

In `winios/m2-merge`, these 7 commits follow `Revert "ntdll: Don't use launchd bootstrap ports on
iOS (compile fix only)."` (ios-build 0007). That placeholder skipped the port exchange, which
would leave the server blocked in `init_process_done`. All 7 cherry-picked cleanly; the
resulting tree is identical to applying `patches/wine/inproc-server/*` with `git am` on
`winios/ios-build`.

### Process-wide things that remain (and why they're OK)

- **cwd:** the server never uses or changes it in-process. The only server `fchdir` left is
  in the standalone path. ntdll's own `setup_config_dir()` briefly `chdir`s to the prefix on
  the Wine thread (as upstream does), then returns to the initial dir. That no longer matters to
  the server thread. ntdll owns the cwd.
- **`setrlimit(RLIMIT_NOFILE)`** in `init_limits()`: raises the soft fd limit to the max. ntdll
  does the same (`set_max_limit`), so it's harmless. Server and client fds now share one table,
  so the higher limit is actually useful.
- **`SIGPIPE`:** blocked on the server thread, and the disposition is untouched. ntdll sets
  SIG_IGN itself in `server_init_process`.
- **stderr:** the server's debug traces and error messages go to the process stderr, the same
  one the app redirects into its log.
- **Dead code still linked:** `fork`, `setsid`, `kill`, `alarm`, `fchdir`, `waitpid` are still
  referenced, from the standalone-only paths (`open_master_socket` fork branch,
  `kill_lock_owner`, ptrace watchdog). They are never reached in-process. The iOS link still
  resolves them because they exist in libSystem, so there is no build problem.

---

## 3. Testing

### 3.1 Harness on the macOS host (`tests/inproc-server/build.sh host`)

`build.sh host` configures `build/wine-inproc-host` if needed (archs=none, about 1 min). It then
compiles the 46 server files with `-DWINESERVER_LIBRARY` into
`build/inproc-server-test/host/libwineserver_inproc.a` (pre-linked, 5 global symbols) and does a
link check. Finally it builds and runs `harness.c`.

The harness plays ntdll. Its `wine_server_call()` is a copy of ntdll's, and it uses the real
`SERVER_START_REQ` macros and the generated `server_protocol.h`. It does the exact handshake of
`server_init_process()` + `server_init_process_done()`, then exercises the in-process-specific
paths. Output (2026-12-20, macOS 27.3 arm64):

```
== start the server thread (prefix …/inproc-prefix.xxKA0H, host pid 40572)
  ok    wineserver_thread_start() = 0, client fd 3
  ok    server mach port 7171
  ok    wineserver_inproc_setenv(): WINESERVERSOCKET=3 WINESERVERMACHPORT=7171
  ok    process cwd unchanged (/Users/aarav/winios)
  ok    no process signal disposition changed by the server
  ok    server dir created inside the prefix (…/inproc-prefix.xxKA0H/.wineserver)
== process A: client handshake (as ntdll server_init_process)
  ok    process A: received request fd 17
  ok    process A: protocol version 993 (expected 993)
  ok    process A: init_first_thread: pid 0020 tid 0024, native machine aa64
  ok    process A: init_first_thread status 0
  ok    process A: sent message port to server port 7171 (no task port)
  ok    process A: init_process_done status 0
== process A: requests
  ok    get_process_info: pid 0020, status 0
  ok    read_process_memory via task port: "read by the server" (status 0)
  ok    write_process_memory via task port: "written by server" (status 0)
  ok    create_event: handle 0x4
  ok    event_op(SET_EVENT): previous state 0
  ok    event_op(RESET_EVENT): previous state 1
  ok    close_handle
  ok    create_key HKLM\WiniOSInprocTest: handle 0x4 status 0
  ok    set_key_value Greeting: status 0
  ok    get_key_value Greeting matches: status 0
== process B: second client from wineserver_inproc_new_client(), on another thread
  ok    wineserver_inproc_new_client() = 0, fd 19
  ok    process B: received request fd 26
  ok    process B: protocol version 993 (expected 993)
  ok    process B: init_first_thread: pid 0028 tid 002c, native machine aa64
  ok    process B: init_first_thread status 0
  ok    process B: sent message port to server port 7171 (no task port)
  ok    process B: init_process_done status 0
  ok    process B initialized (pid 0028)
== process A terminates process B (server signals B's thread, never the unix pid)
  ok    open_process(B): handle 0x8
  ok    terminate_process(B, 42): status 0 self 0
  ok    SIGQUIT delivered to process B's thread only (count 1)
  ok    host process still alive 2s after process B died (no kill() of our own pid)
  ok    process B exit code 42 (status 0)
== stop the server
  [on_exit callback: status 0]
  ok    wineserver_thread_stop() = 0
  ok    process cwd still unchanged
  ok    signal dispositions still unchanged
  ok    registry flushed to …/system.reg with the new value
  ok    new client after stop fails cleanly

PASSED: 0 failure(s)
```

What this proves:
- Startup works with no fork, no `/tmp`, no cwd change, and no change to the SIGCHLD, SIGINT,
  SIGTERM, SIGQUIT, SIGHUP, SIGIO, SIGALRM, SIGXFSZ, SIGUSR1/2, SIGPIPE or SIGSEGV dispositions.
- The protocol handshake matches what ntdll does: request fd + version over SCM_RIGHTS,
  reply/wait pipes back, `init_first_thread`, the Mach port exchange to the in-task port, and
  `init_process_done` (which consumes the inflight Mach ports).
- The `mach_task_self()` task port works for `read/write_process_memory`. It also works for
  thread signalling: process A's `terminate_process(B)` made the server `__pthread_kill`
  SIGQUIT to B's thread only.
- The object manager, the registry, and the config_dir_fd-based registry save all work.
- Two Windows "processes" can share one server, on two host threads.
- **Negative control:** the same harness linked with the upstream `server/process.c` is killed
  by the server: exit status **137 (SIGKILL)** right after process B dies. Commit 4 is
  required.

`INPROC_DEBUG=1` turns on the server's request trace (`-d1`).

### 3.2 Other checks

- **Standalone wineserver unchanged** (host build `build/wine-inproc-host/server/wineserver`):
  `wineserver -f -d1` creates `lock` + `socket` in `/tmp/.wine-501/server-<dev>-<ino>`, and
  `wineserver -k` saves `system.reg`/`user.reg`/`userdef.reg` into the prefix and exits.
- **Every commit builds** on the host (`server/wineserver` + ntdll `server.o loader.o process.o`).
  No warnings.
- **iOS:** `tests/inproc-server/build.sh ios` compiles all 46 server files with
  `-target arm64-apple-ios27.0` (iPhoneOS27.1 SDK) with no warnings or errors, pre-links them,
  and links a test executable (`platform IOS, minos 27.0`). The changed ntdll files compile for
  iOS too: `server.c` and `process.c` are clean (upstream `server.c` failed on
  `servers/bootstrap.h`). `loader.c` has only the existing `apple_main_thread` errors
  (`MPTaskIsPreemptive`, `CFNotificationCenterGetDistributedCenter`), which the ios-build branch
  fixes.
- **Merged branch `winios/m2-merge`** (ios-build + revert of its 0007 + this series): the
  server lib (`WINE_SRC=<m2-merge tree> tests/inproc-server/build.sh ios`) and ntdll
  `server.c`/`process.c`/`loader.c` compile for iOS with no errors or warnings. `loader.c` is
  clean there because ios-build fixes `apple_main_thread`.

### 3.3 On device (iPhone, iOS 27.0.1, 2026-12-20)

Steps:
1. `tests/inproc-server/build.sh ios`
2. `scripts/build-inproc-device-test.sh`
3. `scripts/device-build.sh 00008160-001529522180000A 46656N78RW`
4. `WAIT=25 scripts/device-jit-test.sh 00008160-001529522180000A dev.winios.app.46656N78RW --no-debugger -inproc`

The app runs the same harness from a dylib, without a debugger (`debugged: false`).

The first device run passed up to `init_first_thread`. The process was then killed instantly at
`send_mach_port(mach_task_self(), 1)`, because the iOS task control port is immovable. After
commit 7, the harness's own device log reads:

```
== start the server thread (prefix …/Documents/inproc-prefix-16987, host pid 16987)
  ok    wineserver_thread_start() = 0, client fd 7
  ok    server mach port 30987
  ok    process cwd unchanged (/)
  ok    no process signal disposition changed by the server
  ok    server dir created inside the prefix (…/inproc-prefix-16987/.wineserver)
== process A: client handshake (as ntdll server_init_process)
  ok    process A: protocol version 993 (expected 993)
  ok    process A: init_first_thread: pid 0020 tid 0024, native machine aa64
  ok    process A: sent message port to server port 30987 (no task port)
  ok    process A: init_process_done status 0
== process A: requests
  ok    read_process_memory via task port: "read by the server" (status 0)
  ok    write_process_memory via task port: "written by server" (status 0)
  ok    … events, registry create/set/get …
== process B: second client from wineserver_inproc_new_client(), on another thread
  ok    process B: init_process_done status 0
== process A terminates process B (server signals B's thread, never the unix pid)
  ok    SIGQUIT delivered to process B's thread only (count 1)
  ok    host process still alive 2s after process B died (no kill() of our own pid)
  ok    process B exit code 42 (status 0)
== stop the server
  ok    wineserver_thread_stop() = 0
  ok    registry flushed to …/system.reg with the new value
  ok    new client after stop fails cleanly

PASSED: 0 failure(s)
[  2.03s] RESULT inproc: harness returned 0 (0 = all checks passed)
```

### 3.4 Not done: a full Wine run on the host

I did not try running a real console exe through ntdll with the server in-process. It needs a
full macOS build: PE side for aarch64/arm64ec plus all Unix libs, roughly 1–2 h at `-j4`. It also
needs a host app exporting `wine_main_preload_info`. And upstream arm64 macOS Wine normally
re-execs through the 4K-page preloader (`posix_spawnattr_set_4k_page_size_np`), which in-process
mode skips by design, so a host run would also be testing an untested 16K-page path. That is
outside this task. The harness covers the server side and the protocol. The first full-stack
run should be on the iOS build (port-map §5 step 7) or a macOS build of the combined branches.

---

## 4. Known limitations

1. **One Windows process per app (for now).** The server supports many clients (the harness
   runs two), but ntdll is one-process-per-address-space: one PEB, one view tree, one
   `user_shared_data`, and so on. `NtCreateUserProcess` therefore returns
   `STATUS_NOT_SUPPORTED`, logged as
   `err:process:NtCreateUserProcess cannot create process L"…": not supported with the
   in-process wineserver`. Installers and launchers that spawn helpers fail cleanly. M5 options
   are in port-map §1.2.
2. **Process exit = app exit.** When the Windows process exits, ntdll's
   `process_exit_wrapper()` calls `exit()`, which ends the app. The server needs no special
   handling for this. To keep the app alive after a program exits, `exit` in ntdll would have
   to become "tear down Wine threads, return to the UI", which is part of M5.
3. **Server failure is fatal to Wine.** After a fatal error the server thread ends (callback),
   or the process aborts (no callback). Client fds stay open, so Wine threads blocked on a
   reply would hang. The callback should abort or show an error and quit.
   `wineserver_thread_stop()` also leaves clients connected. Use it only when no Wine thread
   runs or at app shutdown. The server can be started only once per process, because its
   globals are not re-initializable.
4. **Prefix creation needs child processes.** A new prefix triggers `run_wineboot()`, which
   now fails (`err:environ:run_wineboot failed to start wineboot c00000bb`) and continues with
   a bare registry. Wineboot itself spawns services, rundll32 and others. **Plan:** generate a
   prefix offline with the same Wine build (`wineboot -i` on a macOS/Linux build), ship it as a
   template in the bundle, copy it into each bottle, and keep `system.reg` complete so that
   ntdll doesn't consider the prefix new. The server only needs the prefix dir to exist (it
   creates `.wineserver/` and `drive_c/windows/system32` if missing).
5. **Synchronous signals on the server thread.** A crash (SIGSEGV/SIGBUS) on the server thread
   runs ntdll's handler on a non-Wine thread, which may itself crash, but it's a crash either
   way. Asynchronous signals can't reach the server thread.
6. **`write_process_memory` into our own task** is not atomic against other threads: it can't
   `task_suspend` itself. Its `vm_protect` RX→RW→RX dance on code pages needs JIT permissions on
   iOS (fine with the debugger-attached JIT model, but untested).
7. **`check_dir_for_exec`** (anonymous mapping temp dir) does `mprotect(PROT_EXEC)` on a file
   mapping, once. It doesn't execute it. On iOS this should simply fail and fall back to the
   server dir; untested on device.
8. **The Mach port name is passed in an env var** (`WINESERVERMACHPORT`). ntdll unsets it, along
   with `WINESERVERSOCKET`. `WINEINPROCSERVER` stays set, and is only read on non-iOS builds.
9. **Device-verified with the harness only.** On device, `__pthread_kill` on a thread port
   name, `vm_read_overwrite`/`vm_write` on `mach_task_self()`, and Mach messages carrying a
   receive-right port all work. Sending the task port does not (commit 7). Not yet exercised on
   device: `thread_policy_set` on real Wine threads, and the
   `vm_protect` path of `write_process_memory`.

---

## 5. Integration steps for the app

1. **Build.** Build the server for iOS with `tests/inproc-server/build.sh ios` →
   `build/inproc-server-test/ios/libwineserver_inproc.a`. Move this into the real iOS build
   script once `build-wine-ios.sh` exists. It needs an iOS `include/config.h`; set
   `IOS_BUILD_DIR`. Link the `.a` into the app (or a small `WineHost` framework). No extra
   system libraries are needed.
2. **Combine the patch series.** Build Wine from `vendor/wine` branch `winios/m2-merge`, or `git
   am patches/wine/inproc-server/*` on `winios/ios-build`. `is_inproc_server()` is on
   automatically for iOS.
3. **Bundle resources.** Ship `nls/` (at least `l_intl.nls` for the server, plus the nls files
   ntdll loads) and a pre-built prefix template (§4.4).
4. **Launch sequence**, in `App/Runtime`, on a dedicated pthread:
   ```c
   setenv("WINEPREFIX", bottle_dir, 1);              /* absolute, must exist */
   struct wineserver_inproc_options o = { .size = sizeof(o), .nls_dir = bundle_nls_dir,
                                          .on_exit = server_died_cb /* log + abort */ };
   int fd;
   if (wineserver_thread_start(&fd, bottle_dir, &o)) { /* show error */ }
   wineserver_inproc_setenv(fd);                     /* WINEINPROCSERVER/WINESERVERSOCKET/WINESERVERMACHPORT */
   char *argv[] = { "wine", "C:\\hello.exe", NULL }; /* argv[0] must be "wine" */
   __wine_main(2, argv);                             /* from dlopen()ed ntdll.so; never returns */
   ```
   With the in-process server, `__wine_main` never re-execs, so exporting
   `wine_main_preload_info` (port-map §1.1) is optional. `virtual_init()` accepts a NULL one.
   `argv[0]` is not checked any more, but keep it `"wine"`.
5. **Logging.** Redirect stderr to the in-app log before starting the server; server and Wine
   messages both go there. `debug_level` 1 traces every request, which is useful for the first
   device bring-up.
