# M2: device integration log

## 2026-12-20: Wine unix side on device (branch winios/ios-build, 16 patches)
Run: `device-jit-test.sh … --no-debugger -winelib` (`App/Runtime/spikes2.c`).
- **TSD slot 6** (TEB slot, `shared/winios_teb.h`): 0 on main thread, 8 new pthreads,
  16 GCD worker blocks; `pthread_key_init_np(6)` → EINVAL (libpthread won't hand it out). ✅
- **`ntdll.so`** (iOS dylib, 664 KB, bundled via project.yml copy-files → `Frameworks/`,
  re-signed by Xcode): `dlopen(RTLD_NOW)` ✅; `__wine_main`, `wine_server_call` resolve.
  All undefined symbols bind to libSystem / CoreFoundation.
- Not yet run: `__wine_main` (needs the in-process server + wi_jit hook in virtual.c).

## 2026-12-20: in-process wineserver on device (branch winios/inproc-server)
Run: `scripts/build-inproc-device-test.sh` then `device-jit-test.sh … --no-debugger -inproc`.
- ✅ server thread starts on device; cwd and signal dispositions unchanged; `.wineserver/` inside prefix
- ✅ handshake: request fd, protocol 993, `init_first_thread` (native machine aa64)
- ❌ app killed instantly (no crash log) at sending `mach_task_self()` to the server port.
  Isolated (`-machport`): sending an ordinary port works (kr=0); sending **our own task port
  kills the process**: iOS's immovable task control port.
  **Fix (in progress):** in-process server uses `mach_task_self()` directly; the client never sends it.
- ✅ **Fixed** (commit d435a32): server uses `mach_task_self()` directly and in-process thread
  port names as-is; client sends only its message port. Device harness: **PASSED, 0 failures**
  (handshake, task-port memory read/write, events, registry, 2nd process + SIGQUIT to its
  thread only, host survives, exit code 42, clean stop + registry flush). Re-verified by main.
- Merged tree for further work: `vendor/wine` branch **`winios/m2-merge`** (ios-build − 0007 + inproc-server).
