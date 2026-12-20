# M2: Bottle template (pre-built Wine prefix)

iOS can't run `wineboot`: it spawns processes (services.exe, rundll32, winedevice …), and the
in-process wineserver build makes `NtCreateUserProcess` return `STATUS_NOT_SUPPORTED`. So the
prefix is created once on the Mac with the same Wine version, cleaned up, and the app copies
it into every new bottle.

Status (2026-12-20): **native macOS arm64 Wine 12.0-rc3 runs `wineboot --init` on this Mac,
after 4 host-only patches** (§1). The template is built by `scripts/build-prefix-template.sh`.
It was checked on the Mac by running ARM64 test programs from a copy of the template, with
wineboot disabled to imitate iOS (§6).

| Output | Size |
|---|---|
| `build/prefix-template/` | **50 MB**, 875 files (757 of them DLL/EXE placeholders) |
| `build/prefix-template.tar.zst` | **7.0 MB** (zstd -19) |
| `build/prefix-template.manifest` | list of every placeholder: original size, stub size, sha256 prefix |

For comparison, the prefix straight out of `wineboot` is 1.8 GB: full builtin copies with
DWARF. With the copies kept but stripped (`--full-dlls`) it is 768 MB (64 MB as tar.zst).

---

## 1. Host Wine: why upstream doesn't run here, and what was patched

Build: worktree `vendor/wine-host-wt` (from `vendor/wine` at `c8cb728` = wine-12.0-rc3), branch
`winios/prefix-host`, build dir `build/wine-host`. Configure: `--enable-archs=aarch64,arm64ec
--with-mingw=llvm-mingw --with-wine-tools=vendor/wine-build-tools --disable-tests`, plus the
same `--without-*` list as `build-wine-ios.sh`, so the DLL set matches the iOS build (no X11,
freetype, gnutls, vulkan …). PE DLLs are ARM64X. A full build takes about 9 min at `-j4`.

The pristine build does not run on macOS 27.3 (SIP on, no Apple provisioning profile). These
are the measured failures, and each one comes from upstream's reliance on the restricted
`com.apple.developer.cross-architecture-support` entitlement:

| # | Upstream mechanism | What happens without the entitlement (ad-hoc signed) |
|---|---|---|
| 1 | `wine.app` signed with the entitlement (`loader/Makefile.in`) | AMFI kills it at exec: exit 137. Configure already warns: "Wine will crash on launch on an unmodified macOS system". |
| 2 | Re-exec in 4K-page mode: `posix_spawn(POSIX_SPAWN_SETEXEC)` + `posix_spawnattr_set_4k_page_size_np` (`ntdll/unix/loader.c preloader_exec`) | Without SETEXEC, spawn returns `EBADMACHO`. With SETEXEC (what Wine does), the process is SIGKILLed (137). A binary linked `-segalign 0x1000` is killed at launch. |
| 3 | Memory below 4 GB: `-pagezero_size 0x200000000` plus `mmap(MAP_FIXED)` over PAGEZERO (`loader/main.c`), needed for KUSER_SHARED_DATA at `0x7ffe0000` | Any `mmap` below 4 GB fails (tested with 4 GB and 8 GB PAGEZERO; a 16 KB PAGEZERO binary is killed). With the re-exec skipped (`WINELOADERNOEXEC=1`): `err:virtual:map_fixed_area out of memory for 0x7ffe0000-0x7ffe1000` → `failed to map the shared user data`, exit 1. |
| 4 | x18 = TEB through `os_set_custom_x18_abi_enabled()` (macOS 26.4+) | The call returns, but the next preemption SIGTRAPs the thread (pure busy loop, no syscalls). With the ABI off, x18 is zeroed about 300 times per 10⁹ iterations. In Wine this showed up as `c0000005` at `__wine_syscall_dispatcher+4` with x18 = 0. |

The branch `winios/prefix-host` has 4 commits on top of `c8cb728`:

1. `patches/wine/prefix-host/0001-…` (host only):
   - KUSER_SHARED_DATA at **`0x7fffe0000`** for aarch64/arm64ec. This is the address
     proposed for iOS in `wine-ios-build.md` §7. All 7 C definitions change: ntdll unix +
     PE, kernel32 ×2, kernelbase ×2, win32u. The x64-only uses are untouched.
   - `loader/main.c`: drop the PAGEZERO entry from `wine_main_preload_info` if it can't be
     remapped.
   - No 4K-page re-exec. A plain `execv` runs with 16 KB pages, which Wine supports through
     `host_page_size`.
   - `wine.app` is ad-hoc signed without the entitlement.
2. `patches/wine/ios-build/0008`–`0010` unchanged: TEB in TSD slot 6 instead of x18. They
   are enabled with `-D__WINIOS__` in `CFLAGS` / `aarch64_CFLAGS` / `arm64ec_CFLAGS`; in this
   tree that define affects only these three patches.

Side result for the iOS port: the **USD relocation (§7 design) and the TSD-slot TEB patches
both survive a full multi-process Wine run**. `wineboot --init` starts about 20 Windows
processes (services, winedevice, rundll32 ×n, rpcss, explorer, plugplay …) on 16 KB pages
with no x18, and every one completes.

Not usable as alternatives: CrossOver 26.3 is installed but its Wine is x86_64 under Rosetta.
It would make an x64-only prefix with no ARM64X registrations and a different Wine version.
Generating the registry with Wine's tools without running Wine isn't realistic:
`wine.inf` is installed by setupapi inside a running Wine, and then ~400 DLLs run their own
`DllRegisterServer`.

Remaining Mac-only noise during `wineboot` (doesn't affect the template): `winebus.sys`
(IOHID) and `mountmgr.sys` (DiskArbitration) time out in winedevice, and `winebth` fails.
None of these are built for iOS. `Wow64Install` tries `syswow64\rundll32.exe` and fails
(`c0000135`) because no i386 PE side is built; 32-bit x86 is postponed.

---

## 2. Contents

```
prefix-template/
  .update-timestamp     "disable"           (§4)
  dosdevices/c: -> ../drive_c                (only drive; no z: -> /)
  system.reg  (1.8 MB)  user.reg  userdef.reg
  drive_c/
    windows/system32/   785 files: placeholders for every builtin .dll/.exe/.sys/.drv…,
                        plus nls (c_*.nls, locale.nls, l_intl.nls … 7 MB), tlbs, inf
    windows/syswow64/   empty (no i386 PE side)
    windows/winsxs/     manifests + placeholder comctl32 v6, gdiplus …
    windows/globalization/sorting/ (3.3 MB), windows/resources/themes/aero (7.4 MB)
    windows/Fonts/      empty (no freetype build; fonts are an M3 decision)
    users/winios/ (AppData, Desktop, Documents … real directories, no symlinks)
    users/Public/, users/Default/, ProgramData/, Program Files/, Program Files (x86)/
```
Not installed: wine-mono and wine-gecko (`WINEDLLOVERRIDES=mscoree,mshtml=` while booting),
so .NET and MSHTML apps need component recipes later. Windows version is Wine's default,
**Windows 10** (CurrentVersion 10.0, build 19045); no `Version` override is set.

User: **`winios`** (`USER=winios` during wineboot), SID `S-1-5-21-0-0-0-1000` (Wine's fixed
SID). `HOME` was an empty directory, so shell32 created real profile folders instead of
symlinks into a Mac home.

## 3. Registry changes (`scripts/prefix-template/fix-registry.py`)

Applied to the saved `.reg` text after the server has exited. The script fails if the Mac's
host name, user name, home or repo path is still in any `.reg` file, or if a window metric
(`HKCU\Control Panel\Desktop\WindowMetrics`, sizes and fonts) is implausible.

| Key / value | Template value | Why |
|---|---|---|
| `HKLM\Software\Microsoft\Wow64\amd64` `@` | `box64ec.dll` (was `xtajit64.dll`) | ntdll `load_arm64ec_module()` reads this REG_SZ and loads `C:\windows\system32\<value>` for every x64 (ARM64EC) process. **Tested on the Mac**: an x64 exe makes ntdll load `box64ec.dll` from system32. The stock `arm64ec-stock` build then overflows its stack, but that is a box64ec/TEB issue, not the template's. |
| `HKLM\System\…\ComputerName\ComputerName` `ComputerName` | `WINIOS` | was the Mac's host name |
| `HKLM\System\…\ComputerName\ActiveComputerName` `ComputerName` | `WINIOS` (new, persistent) | wineboot creates it as a volatile key on every boot. Without it `GetComputerName()` fails and `%COMPUTERNAME%` is missing (ntdll `add_registry_environment` reads it). |
| `HKLM\System\…\Services\Tcpip\Parameters` `Hostname` / `Domain` | `winios` / empty | were the Mac's host name and DNS domain |
| `HKLM\System\…\Control\TimeZoneInformation` | `UTC` | was the Mac's zone. kernelbase rewrites it from the host zone at every process start, so this is only a neutral default. |
| `HKLM\Software\Microsoft\Cryptography` `MachineGuid` | deleted | random per prefix. advapi32 creates a new one on first use, so each bottle gets its own. |
| `HKLM\Software\Microsoft\SQMClient` `MachineId` | deleted | random per prefix, written by wineboot. The app may write a fresh `{GUID}` per bottle (§5). |
| `HKLM\…\CurrentVersion\RunServices` `winemenubuilder` | deleted | boot-time child process (desktop menu entries) |
| `HKCU\Software\Wine\DllOverrides` `winemenubuilder.exe` | `""` (disabled) | shell32 spawns it whenever a shortcut or file association is written |
| Services `Eventlog`, `PlugPlay`, `NDIS`, `nsiproxy` (Start 2), `MountMgr` (Start 0) | `Start=3` (demand) | auto-start would make services.exe spawn `svchost.exe`, `plugplay.exe` and `winedevice.exe` (for `mountmgr.sys`, `ndis.sys`, `nsiproxy.sys`). `winebus`/`winebth` are already Start=3; services.exe only starts them for their Root PnP devices. Revert when child processes exist (M5); networking (`nsiproxy`) will need it. |
| `HKLM\HARDWARE\Description\System` + `CentralProcessor\0` | neutral ARM64 values (new, persistent) | volatile, rebuilt by wineboot every boot from the real CPU and SMBIOS. A single generic CPU entry. The app may rewrite it with the device's core count. |
| `HKCU\Volatile Environment` `LOGONSERVER` / `USERDOMAIN` | `\\WINIOS` / `WINIOS` | were the Mac's host name. The key is already saved in `user.reg` (APPDATA, USERPROFILE, HOMEDRIVE/PATH, LOCALAPPDATA, USERNAME). ntdll builds the process environment from it, so it must stay. |
| `HKCU\Control Panel\Desktop\WindowMetrics` `CaptionHeight` / `SmCaptionHeight` / `MenuHeight` | `25` / `17` / `18` | garbage otherwise (147, 114, 210 in three runs). The host Wine has no FreeType, so win32u raises these heights to "2 + font height" with a font height it never got (uninitialised `TEXTMETRICW` in `normalize_nonclientmetrics()`), and uxtheme writes the result back when it activates the theme. The values are what the same wineboot writes with fonts: the theme's caption sizes (`dlls/aero.msstyles`) and the default menu height. Found by the display driver's host test (docs/m3/display-driver.md §10). |
| `HKCU\…\ThemeManager` `NonClientMetrics` (binary `NONCLIENTMETRICSW`): `iCaptionHeight` / `iSmCaptionHeight` / `iMenuHeight` | 18 / 15 / 18 | the same garbage in uxtheme's backup of the metrics from before the theme (restored when theming is turned off); these are win32u's defaults |
| `HKLM\Software\Wine\Drives` `d:` … `z:` | deleted | drive types of volumes that were mounted on the Mac during wineboot (docs/m3/fonts.md §6) |

The `#time=` stamps and `[key] <time>` modification times are left in place; they're harmless.

## 4. How a wineboot re-run is prevented, and what ntdll does at startup

- **ntdll calls `run_wineboot()` at the start of every top-level process**, not only for new
  prefixes. In Wine 12 it's called from `build_initial_params` in `dlls/ntdll/unix/env.c`. It
  creates `\KernelObjects\__wineboot_event` and starts `wineboot.exe --init`. On iOS
  `NtCreateUserProcess` returns `STATUS_NOT_SUPPORTED`, so ntdll logs
  `err:environ:run_wineboot failed to start wineboot c00000bb` and carries on. It doesn't
  wait. No template file can stop that attempt. A one-line `#ifdef` in ntdll could skip it on
  iOS to get rid of the ERR.
- **"New prefix" logic:** ntdll only treats the prefix as new (`created the configuration
  directory`) when `$WINEPREFIX` doesn't exist. It only creates `dosdevices/{c:,z:}` when
  `dosdevices/` is missing (`unix/server.c setup_config_dir`). The template ships both, so
  ntdll never adds `z: -> /`.
- **`.update-timestamp` = `disable`:** if wineboot ever runs (M5, or the template used on a
  Mac), `update_wineprefix()` compares this file with `wine.inf`'s mtime. A mismatch re-runs
  the whole `wine.inf` install, which would overwrite `Wow64\amd64` among other things. The
  literal `disable` skips that comparison for good. The bundle's `wine.inf` mtime changes on
  every install, so a number would not be reliable.
- **`prefix_needs_update()`** forces the install anyway if `C:\windows\system32\ntdll.dll` is
  missing or its machine type isn't the native one. The placeholder `ntdll.dll` keeps
  Machine = `0xAA64`, so this stays false. **Don't delete system32\ntdll.dll.**
- Checked on the Mac: running a copy of the template started no `rundll32` and left
  `.update-timestamp` and `Wow64\amd64` unchanged.

**Per-boot wineboot work that doesn't happen on iOS**, and what covers it:

| wineboot step | On iOS |
|---|---|
| `create_user_shared_data` (USD `NtMajorVersion`, `NtBuildNumber`, `NtProductType`, `NtSystemRoot`) | **not covered.** Wine itself doesn't read these; apps that read SharedUserData directly see zeros. Follow-up: fill them in ntdll on iOS. |
| `create_hardware_registry_keys` | static stand-in in the template (§3) |
| `create_computer_name_keys` (ActiveComputerName, Tcpip Hostname) | static in the template |
| `create_volatile_environment_registry_key` | already persistent in `user.reg` |
| `create_known_dlls` (`\KnownDlls` object directory) | missing. The loader falls back to a normal search; only slower. |
| `wininit` / `pendingRename` / `RunOnce` / `Run` / StartUp folder | not run. Installers that schedule reboot-time renames need M5. |
| `start_services_process` | not run (§6) |
| `create_sqmclient_registry_key`, `initialize_internet` | not run; not needed |

## 5. Builtin DLLs vs files in system32 (placeholders)

How Wine 12 resolves a DLL:
- Outside bootstrap mode, the PE loader only loads a builtin if **a file of that name is found
  on the search path**. `find_builtin_without_file()` returns early unless
  `is_prefix_bootstrap`. So system32 can't simply be emptied: kernel32 would not be found
  (`first-device-run.md` §3 hit this).
- When the file it finds starts with `Wine builtin DLL` at offset 0x40, which is what
  wineboot's full copies have, `load_builtin()` uses `LO_BUILTIN_NATIVE`: the builtin from
  Wine's dll dir first, the system32 file only as a fallback.
- With `Wine placeholder DLL` it uses `LO_BUILTIN`: always the builtin from the dll dir, never
  the file. On iOS that dir is `wine/lib/wine/aarch64-windows/` in the bundle.

So the copies in system32 are never executed when the bundle has the builtin. The template
replaces each one with a **placeholder** (`scripts/prefix-template/mkplaceholder.py`) that keeps:
- Machine, Characteristics, subsystem, versions, ImageBase and SizeOfImage (so
  `prefix_needs_update` and image-type checks still pass);
- the `.rsrc` section at its original RVA, so `GetFileVersionInfo` and
  `LoadLibraryEx(AS_DATAFILE)` still work. Checked: kernel32 10.0.19045.5796, shell32
  6.0.2900.6242, d3d11 7.0.6002.18107 are read from the placeholders.
- the export name, when it differs from the file name, in a tiny `.edata`. The winsxs
  `comctl32.dll` exports as `comctl32_v6.dll`, and the server passes that name to the builtin
  lookup. Checked: an exe with a Common-Controls 6 manifest loads comctl32 6.0 through the
  stub.

It has no code (SizeOfCode 0, no entry point, no exec section), so the server reports
`ImageContainsCode = FALSE` and ntdll's `is_valid_binary()` accepts it in an ARM64EC (x64)
process too.

| Option | Prefix size | Pro | Con |
|---|---|---|---|
| **Placeholders (default)** | 50 MB / 7 MB zst | small IPA and small bottles; Wine always runs the bundle's (JIT-primed / signed) code | a builtin missing from the bundle can't fall back to the file. Tools that hash or parse system32 files (anti-cheat, some installers) see stubs. |
| `--full-dlls` (stripped copies) | 768 MB / 64 MB zst | identical to a normal Wine prefix | the IPA grows ~700 MB unless the app clones the files from the bundle instead of shipping them twice |
| Placeholders, then the app swaps in clones | ~50 MB in the IPA, ~0 extra per bottle | real files in system32 | needs `clonefile()` between the bundle and the data container (same APFS volume on iOS; untested) |

Third-party DLLs are never stubbed: `box64ec.dll` and anything installed later have no
builtin marker. `mkplaceholder.py` only touches files that carry `Wine builtin DLL`.

## 6. Child processes Wine will still try on iOS

Checked on the Mac by running a copy of the template with `WINEDLLOVERRIDES=wineboot.exe=d`
(wineboot can't start, as on iOS), with an ARM64 probe exe. The probe printed `computer WINIOS`,
`user winios`, and `USERPROFILE`/`APPDATA`/`COMPUTERNAME`/`TEMP` all set from the template's
keys. The only process creations attempted were:

| Spawn | Trigger | On iOS |
|---|---|---|
| `wineboot.exe --init` | ntdll, every start | fails with `c00000bb`; harmless |
| `explorer.exe /desktop` | first use of the desktop window (user32/shell32) | fails. Needs an in-process desktop for M3 (wineuikit). |
| `rpcss.exe` via services | ole32 `start_rpcss` on first COM marshal | fails cleanly ("Failed to open service manager"). Out-of-process COM won't work until M5. |

Other spawns that only happen on demand: `conhost.exe` (consoles; avoided when stdio isn't a
tty, as in `wi_wine.c`), `winedbg --auto` (AeDebug on an unhandled exception; the failed
spawn just ends the process), `winemenubuilder.exe` (disabled in the template), and services
(no services.exe).

## 7. How the app should create a bottle

1. **Copy** the template to `Application Support/Bottles/<uuid>/prefix`, either from the
   bundle folder (`WiniOS.app/wine/prefix-template`, already looked for by
   `wi_wine_prepare_prefix`) or from the unpacked `.tar.zst`. `FileManager.copyItem` uses
   APFS clones on the same volume, so the copy is nearly free. Keep or recreate the relative
   symlink `dosdevices/c: -> ../drive_c`. Xcode folder references and some copy paths drop
   symlinks, so the app should check it and `createSymbolicLink(atPath:"…/dosdevices/c:",
   withDestinationPath:"../drive_c")` if needed. **Never** add `z: -> /`. For a drive that
   the Files app can see, add a relative link into the container's `Documents/`
   (e.g. `d: -> ../../../../../../Documents/<bottle>` from `Library/Application Support/Bottles/<uuid>/prefix/dosdevices/`)
   instead.
2. **Environment before `__wine_main`:** `USER=winios` (and `LOGNAME`), always: the profile
   is `C:\users\winios`, and on iOS `USER` is often `mobile` or unset. `wi_wine.c` currently
   sets USER only if unset; it should force it. Also `WINEPREFIX=<bottle>/prefix`, and
   `WINEDLLOVERRIDES` unset (or not touching mscoree/mshtml).
3. **Put the emulator DLL in place:** copy `box64ec.dll` (built with TSD-slot-6 TEB support,
   `box64ec-port.md`) to `drive_c/windows/system32/box64ec.dll`. The template already names
   it in `Wow64\amd64`. Copy it on every app update, because it isn't a Wine builtin and
   placeholders don't cover it. `build-prefix-template.sh --box64ec <dll>` can bake one in.
4. **Per-bottle edits** (all optional, with the server stopped; append to the `.reg` text or
   edit in place. Appending a new `[key]` block to `user.reg` works; tested):
   - Windows version for `Bottle.windowsVersion`: in `user.reg`
     `[Software\\Wine] <time>` + `"Version"="win11"` (or `win7`, `winxp`). Win10 needs
     nothing. The app's rawValues are exactly Wine's names. Tested: `win7` → GetVersionEx
     6.1.7601.
   - `HKLM\Software\Microsoft\SQMClient` `"MachineId"="{<new uuid>}"` if wanted.
     `MachineGuid` creates itself.
   - Nothing else has to change. There are no absolute paths in the registry, and every
     path is `C:\…`.
5. **Renaming the user** isn't recommended. If it's ever needed, do all of these: rename
   `drive_c/users/winios`; replace `C:\\users\\winios` and `\\users\\winios` in `user.reg`
   (Shell Folders, User Shell Folders, Volatile Environment, Environment TEMP/TMP); change
   `USERNAME` in Volatile Environment; replace the ProfileList `ProfileImagePath` in
   `system.reg`; set `USER`.
6. **Updates:** a template is tied to its Wine build. Its registry holds CLSIDs and typelibs
   registered by that build's DLLs. When the bundled Wine changes, either keep old bottles
   (placeholders mean they still run the new builtins) or rebuild the template and merge
   registry changes. wineboot won't do it on device.

## 8. Reproduce

```
scripts/build-prefix-template.sh            # build host Wine if needed, wineboot, clean, package
scripts/build-prefix-template.sh --no-build # reuse build/wine-host (~2 min)
  [--full-dlls] [--box64ec path/to/box64ec.dll] [-jN]
```
On a fresh checkout the script creates `vendor/wine-host-wt` itself: `git worktree add` at
`c8cb728`, then `git am` of `patches/wine/prefix-host/*` and `ios-build/0008-0010`. It then
configures and builds `build/wine-host` (~9 min at -j4), runs `wineboot --init` into
`build/prefix-work/prefix` with `HOME` = an empty directory, `USER=winios`, and mono/gecko
disabled. Then `wineserver -k`, `fix-registry.py`, the file clean-up (dosdevices,
`.update-timestamp`, temp files, a symlink check) and `mkplaceholder.py`. Finally it moves
the result to `build/prefix-template` and writes the `.tar.zst` (sorted file list, owner
root:wheel) and the manifest. `build/prefix-work/registry-changes.txt` lists every registry
edit with the old value. It is not shipped, because it names the build Mac.

Host tools used: Homebrew bison (via PATH), `zstd` (`/opt/homebrew/bin`), python3, llvm-mingw.
Nothing new was installed.

## 9. Open issues

- **USD fields:** `create_user_shared_data` doesn't run on iOS, so `NtMajorVersion`,
  `NtSystemRoot` and similar are zero (§4). Fill them in ntdll's iOS path.
- **explorer.exe /desktop and rpcss** are spawned as soon as GUI or COM is used (§6). These
  belong to M3/M5 and the template can't fix them.
- **Fonts:** `windows/Fonts` is empty and no font registry exists (no freetype in either
  build). Decide in M3.
- **Hardware keys** are a static single-CPU stand-in. The app could write the real core count.
- **x86 (WoW64):** `syswow64/` is empty and `Wow64Install` didn't run. Enabling i386 later
  means rebuilding the template.
- **Placeholders vs integrity checks:** apps that hash system32 DLLs see stubs. `--full-dlls`
  or clone-on-create (§5) is the fallback. `clonefile` from the bundle into the data
  container is untested on device.
- **box64ec on the Mac:** the stock `arm64ec-stock/box64ec.dll` loads through the template's
  `Wow64\amd64` value but overflows its stack straight away. It needs the TSD-slot TEB build
  (box64 agent).
- Mac-host-only failures during template creation (winebus/mountmgr/winebth in winedevice)
  leave `Enum\ROOT\WINE\winebus`/`winebth` partly installed. They aren't used on iOS.
