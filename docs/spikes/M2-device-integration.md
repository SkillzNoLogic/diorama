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

## 2026-12-20: clean ARM64 hello + first x64 attempt (m2-integrate 0001–0010, box64 0001–0006)
- ✅ **Stock 4 KB-section `hello-aarch64.exe`, no local patches:** loaded at preferred base
  0x140000000, ntdll/kernelbase/kernel32/ucrtbase builtin, prints `hello from aarch64`.
  Only error: wineboot can't spawn (expected; prefix template pending).
- 🟡 **x64 `hello-x86_64.exe`** with box64ec.dll bundled as `system32/xtajit64.dll`:
  ARM64EC mode engages; `xtajit64.dll` loads at 0x118D20000; hello.exe + kernelbase/kernel32/ucrtbase load;
  then `virtual_setup_exception stack overflow 1632 bytes addr 0x118c0cff8` (inside ntdll.dll) ~5 s in.
  Log: `docs/m2/x64-first-run.log`.
- ✅ **x64 `hello-x86_64.exe` prints `hello from x86_64`** (interpreter and dynarec; box64 patch 0007:
  `mrs CTR_EL0` traps on iOS, so the dynarec's first `ClearCache` raised SIGILL). Details: `docs/m2/x64-bringup.md`.

## 2026-12-20: M2 verified by main on device (box64 0001–0008, wine m2-integrate 0001–0010)
| Program | Mode | Result | launch → exit |
|---|---|---|---|
| hello-aarch64.exe | native ARM64 | ✅ `hello from aarch64` | 1.25 s (4 MB JIT pool) |
| hello-arm64ec.exe | native ARM64EC | ✅ `hello from arm64ec` | 1.75 s |
| hello-x86_64.exe | box64ec interpreter (`BOX64_DYNAREC=0`) | ✅ `hello from x86_64` | 1.70 s |
| hello-x86_64.exe | box64ec dynarec | ✅ `hello from x86_64` | 1.62 s |
| same, **with Bottle-Maker's prefix template** | dynarec | ✅ ARM64 1.30 s, x64 1.60 s / 1.42 s (warm) | |
Root cause of the earlier x64 stack overflow: Box64 read `CTR_EL0` (traps on iOS) → patch 0007.
Template integration fixes in `App/Runtime/wi_wine.c`: copyfile copies *into* an existing dir (create
parent only); copy symlinks as symlinks + repair `dosdevices/c:`; no `z:` with a template; box64ec.dll
installed into system32 (registry Wow64\amd64 = box64ec.dll, verified loaded); `USER=winios` always.
All runs: Mac lldb attached (JIT), debugger never detached.
