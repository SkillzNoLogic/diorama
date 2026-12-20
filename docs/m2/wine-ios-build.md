# M2: Building Wine for iOS

Wine 12.0-rc3 (`vendor/wine`, branch `winios/ios-build`, 16 commits on top of
`c8cb728` = tag `wine-12.0-rc3`), exported to `patches/wine/ios-build/0001…0016`.
Build dir: `build/wine-ios`. Date: 2026-12-20.
Background and the full Darwin/iOS gap analysis: `wine-port-map.md`.

**Status:** the whole tree builds (`make` → "Wine build complete.", 0 errors). All 24 Unix
modules link as iOS arm64 Mach-O dylibs (platform IOS, minos 27.0). The PE side (593 DLLs,
110 programs, ARM64X = aarch64 + arm64ec) no longer uses x18 for the TEB. Nothing has run
on the device yet.

## 1. How to build

Prereqs (already scripted):
```
scripts/bootstrap-wine.sh          # vendor/wine at wine-12.0-rc3
scripts/bootstrap-toolchain.sh     # vendor/llvm-mingw 20261215
scripts/build-wine-tools.sh        # vendor/wine-build-tools (host winebuild, widl, wrc, ...)
```
The host needs Xcode with an iPhoneOS SDK (27.1 here) and Homebrew bison >= 3
(`/opt/homebrew/opt/bison/bin`; the script puts it first in PATH). autoconf 2.73 is only
needed if `configure.ac` is newer than `configure`, because the patches carry both.

```
scripts/build-wine-ios.sh --apply-patches   # fresh checkout: creates branch winios/ios-build from the patches
scripts/build-wine-ios.sh [-j6] [make targets...]
scripts/build-wine-ios.sh --configure-only | --clean
```
The script configures once, and again whenever `configure` changes. It uses:
- `--host=aarch64-apple-darwin` plus the new **`--enable-winios`**. configure keys all
  Darwin logic on `darwin*`; an `-ios` host would fall into the Linux branch.
- `CC/CXX/LDFLAGS = $(xcrun --sdk iphoneos -f clang) -target arm64-apple-ios27.0 -isysroot <SDK>`
- `--enable-archs=aarch64,arm64ec --with-mingw=llvm-mingw`, which makes the PE DLLs ARM64X.
- `--with-wine-tools=vendor/wine-build-tools`, `--disable-tests`, and every optional library
  off (X11, freetype, gnutls, gstreamer, cups, sane, krb5, vulkan, sdl, coreaudio, …).

It then runs `make -j6`, which builds the whole tree in about 40 min from clean on this Mac.
The log goes to `build/wine-ios/build.log`.

Verified: applying the 16 patches to a clean `wine-12.0-rc3` worktree gives a tree identical
to the branch (tree `aa916e95`). The configure step of the script was run as-is. The make step
was run by hand with the same PATH (`make -k -j6`), not through the script.

## 2. The patches

| # | Commit | What / why |
|---|---|---|
| 1 | configure: Add `--enable-winios` | Darwin + iOS: no `wine.app`, preloader, 8 GB `__PAGEZERO` or `x86_64_layout_emulation` (`WINELOADER_PROGRAMS` empty; `loader/` still makes `wine.inf`). winemac.drv, wineserver and CoreAudio are off by default (the server becomes an in-process library). AppKit, ApplicationServices, DiskArbitration and CoreServices are dropped. IOKit is not linked. CoreText also links CoreGraphics. Defines `__WINIOS__` for the Unix side (`EXTRACFLAGS`) and the PE side (`<arch>_EXTRACFLAGS`). |
| 2 | ntdll: FIODTYPE / VLNK | No `<sys/conf.h>` / `<sys/vnode.h>` in the iOS SDK. Defines the stable xnu values (file.c). |
| 3 | ntdll: Mac main-thread run loop | `MPTaskIsPreemptive` and `CFNotificationCenterGetDistributedCenter` don't exist. `apple_main_thread()` returns at once on iOS because the app owns the main thread (loader.c). |
| 4 | ntdll: IOKit serial | No `<IOKit/serial/ioss.h>`. Defines `IOSSIOSPEED` (serial.c). |
| 5 | ntdll: SMBIOS / battery | No IOKitLib / IOPowerSources headers. Uses the generic code (system.c). |
| 6 | ntdll: `mach_vm_*` | `<mach/mach_vm.h>` is "unsupported". Maps to `vm_map`/`vm_region_64`/`vm_deallocate` (virtual.c). |
| 7 | ntdll: launchd bootstrap | No `<servers/bootstrap.h>`. `init_wineserver_port()` is a no-op, marked **WINIOS_TODO(inproc-server)** (server.c; compile fix only). |
| 8 | include: TEB not in x18 | `NtCurrentTeb()` reads TSD slot 6 through TPIDRRO_EL0. `WINIOS_TEB_TSD_SLOT` is in winnt.h. `__ASM_GET_TEB()`/`__ASM_TEB()` are in wine/asm.h. |
| 9 | ntdll (PE): asm TEB loads | KiUserCallbackDispatcher, KiUserExceptionDispatcher / RtlRaiseException (EC), DbgUiRemoteBreakin, `arm64x_check_call`. |
| 10 | ntdll (Unix): TSD slot | See §4. The custom-x18 ABI calls are now only built on macOS (`USE_CUSTOM_X18_ABI`). The dispatchers get the TEB from the slot. `call_user_mode_callback` uses its argument. Startup check and per-thread store. |
| 11 | configure: winemac default | Fix for #1: the generic Darwin default had already enabled winemac.drv. |
| 12 | crypt32 | No `SecTrustSettings*` / `SecItemExport`. Uses the certificate-directory fallback. |
| 13 | winebus.sys | No IOHID headers. The IOHID bus is not built (controllers will come through GameController later). |
| 14 | winspool.drv | No PMPrinter (ApplicationServices). |
| 15 | nsiproxy.sys | No `<net/route.h>` / `<sys/kern_event.h>`. The ARP and route tables use the generic fallbacks. The interface list keeps working (stable RTM_IFINFO/RTA_IFP values). No change notifications. |
| 16 | mountmgr.sys | DiskArbitration, IOKit storage, `<sys/disk.h>`, Keychain and MDQuery are macOS-only. Uses the generic paths (cdrom/cred/diskarb). |

Two conventions: `#if defined(__APPLE__) && !defined(__WINIOS__)` where an Apple-only API is
avoided, and a missing-header check (`HAVE_SYS_CONF_H`, `HAVE_NET_ROUTE_H`) where that is
cleaner. `server/` and the server-start/spawn paths (owned by `winios/inproc-server`) are
untouched, apart from the compile-only change in #7.

## 3. What links

All Unix modules: `file` reports `Mach-O 64-bit dynamically linked shared library arm64`, and
`otool -l` shows `LC_BUILD_VERSION platform 2 (IOS) minos 27.0 sdk 27.1`. The install name is
`@rpath/<name>.so`, with rpath `@loader_path/`. Copy them into the app bundle and sign them as-is.

| Module | Bytes | Extra deps besides libSystem |
|---|---|---|
| **ntdll.so** | 644,592 | CoreFoundation |
| **win32u.so** | 2,119,328 | CoreText, CoreGraphics, CoreFoundation |
| opengl32.so | 1,726,848 | none |
| winevulkan.so | 919,144 | none (no Vulkan loader yet) |
| odbc32.so | 126,456 | none |
| winedmo.so | 110,760 | none |
| nsiproxy.so | 95,912 | none |
| winebus.so | 93,376 | CoreFoundation |
| wineps.so | 86,784 | none |
| qcap.so | 81,000 | none |
| mountmgr.so | 73,528 | SystemConfiguration, Security, CoreFoundation |
| winebth.so | 71,848 | none |
| ws2_32.so | 69,576 | none |
| crypt32.so | 69,000 | Security, CoreFoundation |
| localspl.so | 68,160 | none |
| dnsapi.so | 68,008 | libresolv |
| msv1_0.so | 68,016 | none |
| winspool.so | 67,528 | none |
| dwrite.so | 51,488 | none |
| ctapi32.so | 50,488 | none |
| avicap32.so | 49,728 | none |
| netapi32.so, secur32.so, wined3d.so | 16,456 each | none (stubs: their libraries are off) |

A console program needs only **ntdll.so** on the Unix side; kernel32/kernelbase/ucrtbase have
no Unix part. ws2_32/nsiproxy/dnsapi are needed once it uses networking, win32u.so once it uses
user32/gdi32. Not built: wineserver (`enable_server=no`, it becomes a library in the
inproc-server branch), winemac.drv, winecoreaudio.drv, and `fonts/`, which is disabled
because there is no freetype. The fonts need a decision before GUI work (M3).

PE side: 593 DLLs/drivers + 110 programs in `*/aarch64-windows/`. They are ARM64X: aarch64
plus `#`-prefixed arm64ec code in one image, ImageBase 0x180000000. Sizes: ntdll.dll 7.9 MB,
kernel32.dll 4.1 MB, kernelbase.dll 10.4 MB (unstripped, with DWARF).

## 4. TEB without x18: the TSD slot

**Choice: `WINIOS_TEB_TSD_SLOT = 6`** (offset 0x30 from TPIDRRO_EL0 & ~7). It is in
`shared/winios_teb.h` (API unchanged) and hard-coded in `include/winnt.h` under `__WINIOS__`.

Why slot 6:
- xnu `libsyscall/os/tsd.h` (read from apple-oss-distributions/xnu) reserves slots 0–9 for
  libsyscall and states: *"slot 6 is reserved for Windows/WINE compatibility reasons"*.
  The neighbouring slots are THREAD_SELF, ERRNO, MIG_REPLY, MACH_THREAD_SELF, QOS_CLASS,
  RETURN_TO_KERNEL (5) and PTR_MUNGE, MACH_SPECIAL_REPLY, SEMAPHORE_CACHE (7–9).
- libpthread never hands it out. `pthread_key_init_np` accepts only 10..255 (framework static
  keys), `pthread_key_create` starts at 256 (280 on the device, 262 on macOS 27.3 here), and
  `pthread_key_init_np(6)` and `pthread_setspecific(6)` return EINVAL.
- Probed on macOS 27.3 arm64 (same libpthread) with CoreFoundation and libdispatch active:
  tsd[6] is NULL on the main thread, on dispatch workers and on every new pthread, including
  reused thread structs after a previous thread wrote it.
- Rejected alternatives: a dynamic key, because its number depends on how many keys
  frameworks created first, and PE code needs a compile-time constant. A framework static key
  (10–255), because Apple assigns those to its own frameworks over time.

Wine's use of it:
- PE side (`winnt.h`): `NtCurrentTeb()` = `mrs xN, tpidrro_el0; and xN, xN, #~7; ldr xN, [xN, #0x30]`.
  It is non-volatile, so the compiler CSEs it within a function. Hand-written asm uses
  `__ASM_GET_TEB("xN")`.
- Unix side (`dlls/ntdll/unix/signal_arm64.c`):
  - `signal_init_process()` runs `winios_check_teb_slot()`, which aborts with a message
    unless `pthread_key_init_np(6)` is still refused (i.e. the slot is still in libsyscall's
    reserved range). It then calls `winios_set_teb()`.
  - `init_syscall_frame()` (every thread, before any PE code) calls `winios_set_teb(teb)`.
    That aborts if the slot already holds a different value. It writes `tsd[6]` directly,
    because the pthread API refuses reserved slots. It then checks that
    `pthread_getspecific(6)` sees the same value, which confirms TPIDRRO_EL0 is the TSD base.
  - `__wine_syscall_dispatcher` and `__wine_unix_call_dispatcher` load the TEB from the slot.
    `call_user_mode_callback` uses its `teb` argument: an interrupt between `mov x18,x4` and
    the load would otherwise zero it.
  - x18 is still set to the TEB when entering PE code, saved and restored in the syscall
    frame, and written to `CONTEXT.X18`. That is a courtesy only; nothing reads it. In
    `ntdll.so` the only x18 instructions are `mov x18,x4`, `mov x18,x19` and 2× `stp`/`ldp`
    of the frame, with no loads through x18.
- box64ec must be built with the same slot. Include `shared/winios_teb.h` and replace its
  `NtCurrentTeb` / `__readx18*` uses.

### x18 counts (`llvm-objdump -d | grep -cwE 'x18|w18'`)
| Image | Before (probe build) | After |
|---|---|---|
| ntdll.dll (ARM64X) | 1373 | **1**: `RtlCaptureContext` `stp x17, x18, [x0,#0x90]` (stores CONTEXT.X18; deliberate) |
| kernel32.dll | 973 | **0** |
| kernelbase.dll | n/a | **0** |
| ucrtbase, msvcrt, user32, advapi32 | n/a | 0 |
| all 703 PE modules | n/a | 2 refs total: the ntdll one above, plus `icu.dll` 1 (`stp x18, x19` in a register-save routine from bundled code; stores only) |

`TPIDRRO_EL0` reads after the change: ntdll 813, kernel32 748, kernelbase 2976. Both the
aarch64 and the arm64ec (`#…`) halves are covered; for example, `#arm64x_check_call` now
starts with the TSD load.

## 5. Remaining stubs / TODOs
- **WINIOS_TODO(inproc-server)** `dlls/ntdll/unix/server.c init_wineserver_port()`: no Mach
  task-port exchange. The in-process server should set `wineserver_port`/`message_port`
  directly (it shares our task).
- No Unix symbols are stubbed: everything links, since unresolved symbols would fail a
  Darwin link. The runtime gaps are the fallbacks listed in §2: no SMBIOS from IOKit (generic
  "Wine" table), no battery, no serial, no macOS root store in crypt32, no IOHID, no ARP/route
  tables, no network change notifications, no disk arbitration.
- Third-party prebuilt **ARM64** Windows binaries still read x18 and are unsupported (as decided
  in M2-x18). x64 apps are unaffected because the emulator keeps guest GS itself.
- `fonts/` is not built (no freetype). win32u will need a font source for GUI work.

## 6. Next, toward "ARM64 hello.exe on the device"
1. **In-process wineserver** (branch `winios/inproc-server`): server thread +
   `WINESERVERSOCKET`, ports for #7, process-creation stubs.
2. **App packaging**: copy `*.so` into the bundle and sign them; PE DLLs as resources; the app
   exports `wine_main_preload_info` and calls `__wine_main` on a secondary pthread
   (`wine-port-map.md` §1.1, §3.3).
3. **Executable memory**: hook `wi_jit` into `virtual.c` `mprotect_exec()` /
   `map_image_into_view()` (map r-x, prime, fill through the RW alias; `wine-port-map.md` §2.3).
   **New option (docs/spikes/M2-signed-code-results.md):** signed `__TEXT` pages can be
   `vm_remap`ed to any address and run **without a debugger**. Wine's own ARM64/ARM64EC PE
   code sections could be shipped as signed pages and remapped into each image instead of
   being JIT-primed. For the PE build that means:
   - fixed image bases, so no relocations land in code;
   - 16 KB-aligned sections (today: SectionAlignment 0x10000, already fine);
   - code sections that are never written (no hotpatching; imports and IAT only in data).
   Next step: check which of Wine's ARM64X DLLs have base relocations in `.text` (ARM64X
   fixups, `__os_arm64x_*` pointers) and whether `-Wl,--dynamicbase:no` / a fixed-base layout
   removes them. Then decide on a packer that puts each `.text` page-aligned into an app
   section, with `map_image_into_view()` remapping from there.
4. **KUSER_SHARED_DATA** away from 0x7ffe0000 (§7).
   Items 3 (JIT-primed path) and 4 are done in `winios/m2-integrate`: `ntdll-integration.md`.
5. **Prebuilt prefix** (skip `wineboot`), then debug to first output.

## 7. KUSER_SHARED_DATA relocation (design)

**Implemented** as proposed (0x7_FFFE_0000) in `winios/m2-integrate`; see `ntdll-integration.md` §4.

iOS can't map anything below 4 GB, so Wine's fixed USD address 0x7ffe0000 fails, and
`virtual_map_user_shared_data()` / `virtual_alloc_first_teb()` `exit(1)`.

Wine's own uses of the address:
| Where | Side | Use |
|---|---|---|
| `dlls/ntdll/unix/virtual.c:205` `user_shared_data = (void *)0x7ffe0000` | Unix | the definition; reserved with `map_view()` in `virtual_alloc_first_teb()` (~4002), remapped onto the server's USD section in `virtual_map_user_shared_data()` (~4427) |
| `dlls/ntdll/thread.c:38` | PE (ntdll) | global `user_shared_data`, read by `time.c` (tick/interrupt time), `exception.c` (XState config), `signal_arm64*.c` (processor features) |
| `dlls/kernel32/process.c:42`, `dlls/kernel32/sync.c:45` | PE | tick count, etc. |
| `dlls/kernelbase/memory.c:43`, `dlls/kernelbase/sync.c:42` | PE | `GetTickCount`, system info |
| `dlls/win32u/message.c:48` | Unix (win32u.so) | tick count |
| `dlls/ntoskrnl.exe/instr.c:493` | PE, x86_64 only | kernel-driver instruction emulation; not built for aarch64 |
| `include/wine/asm.h` `__ASM_SYSCALL_FUNC` (x86_64 / `__arm64ec_x64__`) and `signal_arm64ec.c:~2034` syscall template: `testb $1,0x7ffe0308` | x64 code | executed by the emulator; needs the guest redirect below |
| `include/winternl.h` `INTERNAL_TS_ACTIVE_CONSOLE_ID` (0x7ffe02d8) | header | unused in the tree |
| `signal_x86_64.c` / `signal_i386.c` absolute `0x7ffe02xx` | Unix x86 only | not built on iOS |

The server side (`server/mapping.c`) maps the USD section at any address, so it needs no change.

Proposal:
- One constant in a shared header (`include/wine/asm.h` or a small `wine/usd.h`):
  `#ifdef __WINIOS__ #define WINE_USER_SHARED_DATA 0x7fffe0000 #else 0x7ffe0000`.
  That is **0x7_FFFE_0000** (≈ 32 GB − 128 KB), the Windows address plus
  `WINIOS_USD_GUEST_DELTA = 0x7_8000_0000`.
  - It is above 4 GB, well inside the 64 GB that M1 showed can be reserved, and away from
    the dyld shared region (0x1_8000_0000…), the app's mmap area (~4–8 GB), and the usual
    PE bases (0x1_4000_0000 EXE, 0x1_8000_0000 DLL).
  - The low 32 bits are unchanged, so the emulator can redirect guest accesses to
    0x7ffe0000–0x7ffe0fff by adding one constant.
- Replace the 6 C definitions above with that constant: 4 PE, 1 Unix in virtual.c, 1 in
  win32u. Reserve it in `virtual_init()` before anything else with `anon_mmap_tryfixed`. If
  that fails, abort with a message (no silent fallback; the PE side bakes in the address).
- x64 guest code that reads 0x7ffe0xxx (Wine's x64 syscall thunks, inlined `GetTickCount`,
  Chromium, games): **box64ec** remaps that guest range in its memory-access path (or maps
  host 0x7ffe0000 → impossible on iOS, so it has to be a redirect). This needs the box64 agent.
- Native third-party ARM64 code reading 0x7ffe0000 is unsupported anyway (x18).
- Alternative considered: a runtime pointer (`__wine_user_shared_data` exported from ntdll).
  It is more flexible, but every PE reader becomes a load through a pointer, and box64ec
  still needs a constant to redirect to. The fixed address is simpler.
