# M4 .NET: Wine Mono in every bottle (workstream DotNet-Mono)

Status file, kept current after every finished step. Last update: 2026-12-21, checkpoint 1
(early: research and download done, nothing staged, nothing run yet).

## 1. State in one table

| Step | State | Verified how and where |
|---|---|---|
| Wine Mono version and download | done | `scripts/bootstrap-wine-mono.sh` ran on the Mac; checksums pinned; unpacked to `vendor/wine-mono-11.3.0` |
| How mscoree finds Mono, what path it needs | read in the source (section 3) | not run yet |
| Process type of AnyCPU programs | read in the source (section 4) | not run yet |
| Test programs `tests/pe-dotnet/*.cs` | sources written | **not compiled yet**, no `build.sh` yet |
| `scripts/dll-sets/dotnet.txt`, staging option | not started | |
| Launch-time top-up in `App/Runtime/wi_wine.c`, template change | not started (design in section 3) | |
| Run on the Mac host Wine (console test, x86-64 through host box64ec) | not started; harness exists (`tests/perf/host-run.sh` shows the way) | |
| `App/Models/PEInfo.swift` (AnyCPU shown as 32-bit and refused; ".NET runtime isn't installed" text) | not started | |
| Device test commands | not written yet: nothing is staged, so there is nothing to test on the phone | |
| Wine changes | none so far; no `vendor/wine-dotnet` worktree, no branch `winios/dotnet` | |

## 2. Wine Mono release

- This Wine wants **Wine Mono 11.3.0**: `WINE_MONO_VERSION` in `dlls/mscoree/mscoree_private.h`,
  `MONO_VERSION` in `dlls/appwiz.cpl/addons.c`. `bootstrap-wine-mono.sh` fails if `vendor/wine`
  ever disagrees with the pinned version.
- Source: `https://dl.winehq.org/wine/wine-mono/11.3.0/`. WineHQ publishes no checksum for the
  tarballs (`addons.c` only has the `.msi` ones), so the pinned values are those of the files as
  downloaded over HTTPS on 2026-12-21.

| File | sha256 | Unpacked | Used |
|---|---|---|---|
| `wine-mono-11.3.0-x86.tar.xz` (37.6 MB) | `54a1b0111c3fe4b785eae688af94d27e64995707ad648b6fee8000381b80d298` | `vendor/wine-mono-11.3.0` (225 MB, 3400 files) | yes, default |
| `wine-mono-11.3.0-arm64.tar.xz` (40.8 MB) | `227cbeef943c71d9bbcbd9d00ea026decbc4ecfb758346f13d2a34a7fd8ecfcf` | `vendor/wine-mono-11.3.0-arm64` (239 MB), only with `--arm64` | experiments only |

Measured differences between the two (machine types read with `llvm-readobj`):

| | x86 tarball | arm64 tarball |
|---|---|---|
| `bin/libmono-2.0-x86_64.dll` (4.1 MB) | x86-64 | identical file |
| `bin/libmono-2.0-x86.dll` (3.7 MB) | 32-bit x86 | identical |
| `bin/libmono-2.0-arm64.dll` (3.8 MB) | absent | native ARM64 |
| `lib/x86_64/*.dll` (SDL3, FNA3D, FAudio, FNAMF, btls, monodx, wpfgfx, ...) | plain x86-64 | **ARM64EC** builds (except `MonoPosixHelper.dll`) |
| `lib/arm64/*.dll` | absent | native ARM64 |
| `lib/mono` (managed assemblies, 193 MB), `etc`, `lib/x86` | | identical |

Why the x86 tarball is the default: everything native in it is x86-64 code, which Box64 runs with
and without a debugger. The ARM64EC helper DLLs of the arm64 tarball are native code that is not
part of the app's signed code (cannot load without a debugger unless packed by
`scripts/make-signed-dll-code.py`, and they have 4 KB section alignment) and, being prebuilt,
read the TEB through register x18, which iOS zeroes (only emulated under a debugger). Not tested.

Directory sizes in `vendor/wine-mono-11.3.0`: `bin` 7.9 MB (both runtimes), `lib/mono` 193 MB,
`lib/x86_64` 12 MB, `lib/x86` 11 MB, `etc` 0.7 MB, `support` 1.5 MB. What can be left out is
still to be measured (32-bit half, `*-api` reference assemblies, `msbuild`/`xbuild`, `lldb`).

Licences: to be listed here for the acknowledgements screen (not done yet). Known so far: the
runtime is Mono (MIT), Wine Mono's own parts are LGPL-2.1 (`support/dotnetfakedlls.inf` header);
the tarball bundles FNA, SDL3, FAudio, FNA3D, BoringSSL (btls) and others, each to be checked.

## 3. How mscoree finds Mono (read in `dlls/mscoree/metahost.c`, not run yet)

`get_mono_path()` tries, in this order:

1. `C:\windows\mono\mono-2.0` (`get_mono_path_local`, where the `.msi` installs),
2. `HKCU\Software\Wine\Mono` value `RuntimePath`,
3. `%WINEDATADIR%\mono\wine-mono-11.3.0` (`get_mono_path_datadir`): only if `WINEDATADIR` is a
   DOS path (`\??\X:\...`). It gives up when the variable starts with `\??\unix`,
4. `\\?\unix<INSTALL_DATADIR>/wine/mono/wine-mono-11.3.0`, `/usr/share/wine/mono/...`,
   `/opt/wine/mono/...`: each needs a DOS drive for the result as well
   (`GetFinalPathNameByHandleW(VOLUME_NAME_DOS)`, `buffer[5] != ':'` fails otherwise).

In each directory it looks for `bin\libmono-2.0-x86_64.dll` in an x86-64 process (the arm64ec
half of `mscoree.dll` is compiled with `__x86_64__`) and for `bin\libmono-2.0-arm64.dll` in a
native ARM64 process.

Consequence for WiniOS: the bottles have no `Z:` drive, so the app bundle has no DOS path and
methods 3 and 4 cannot work as they are. **Plan (not implemented yet):** ship Mono once in the
app bundle (`wine/share/wine/mono/wine-mono-11.3.0`) and, at every launch, make
`<prefix>/drive_c/windows/mono/mono-2.0` a symbolic link to it (a top-up in `wi_wine.c` next to
`refresh_shared_drive`; the bundle path changes with every install, so it has to be checked at
each launch anyway). Method 1 then finds it in old and new bottles alike, with no Wine change and
no copy per bottle. To be proven on the Mac host Wine first. Fallback if a link inside `drive_c`
misbehaves: a drive letter for the bundle's `share/wine`, which makes method 3 work.

Registry and files a normal install adds through `support/winemono-support.msi` (run by wineboot
via `mscoree`'s `install_wine_mono()`): the `.NETFramework` and `NET Framework Setup\NDP` keys and
the fake `C:\windows\Microsoft.NET\Framework{,64}\v*` files of `support/dotnetfakedlls.inf`.
**Next step:** install that MSI in a template prefix with the Mac host Wine, diff registry and
files, and decide what goes into `scripts/build-prefix-template.sh` and what the launch-time
top-up writes for old bottles.

## 4. Which kind of process a .NET program becomes (read in the source, not run yet)

- `server/mapping.c`: an IL-only PE32 image without the "32-bit required" flag gets
  `ComPlusNativeReady`, and the process machine becomes AMD64 on a 64-bit host
  (`is_machine_64bit(native_machine) ? IMAGE_FILE_MACHINE_AMD64 : native_machine`). So AnyCPU
  programs, and also "AnyCPU, prefer 32-bit" ones (that flag is recorded but used nowhere),
  run as **x86-64 processes**: arm64ec `mscoree.dll` (native, signed) plus x86-64 Mono under Box64.
- IL-only images get their entry point from `mscoree.dll` `_CorExeMain`
  (`dlls/ntdll/loader.c` `fixup_imports_ilonly`).
- `App/Models/PEInfo.swift` calls every PE32 file "32-bit x86" and refuses it; AnyCPU .NET
  programs need an exception there (to do), and the ".NET runtime isn't installed" warning has to
  depend on whether Mono is in the bundle.
- Programs marked 32-bit required (x86) still cannot run (no memory below 4 GB).

## 5. Building the test programs (planned, not done)

No `mcs`, `csc` or `mono` on this Mac; `dotnet` 11.0.100 is installed (Homebrew). Plan: its
Roslyn compiler (`.../sdk/11.0.100/Roslyn/bincore/csc.dll`) with `-nostdlib -noconfig
-deterministic` against Wine Mono's own reference assemblies (`vendor/wine-mono-11.3.0/lib/mono/4.8-api`),
which yields real .NET Framework 4.x programs with nothing installed globally. The tarball also
has `lib/mono/4.5/mcs.exe` and `csc.exe`, which could compile under the host Wine as a fallback.

Sources in `tests/pe-dotnet/`: `dnhello.cs` (console: runtime version, arithmetic, formatting,
`List<T>` sort, exceptions including null reference and divide by zero, file I/O in the temp
folder, threads plus garbage collection, thread pool, optional `DNHELLO_BENCH_MS`; ends with
`[dotnet] ok`), `dnforms.cs` (Windows Forms window with a button; `[winforms] shown`; closes
itself after `DNFORMS_CLOSE_MS`), `dnxna.cs` (FNA load check; `DNXNA_RUN=1` tries one frame).

## 6. Files changed in the main repository so far

| File | Kind |
|---|---|
| `scripts/bootstrap-wine-mono.sh` | new |
| `tests/pe-dotnet/dnhello.cs`, `dnforms.cs`, `dnxna.cs` | new |
| `docs/m4/dotnet.md` | new (this file) |

No shared file has been touched yet. Planned shared edits: `scripts/stage-wine-runtime.sh`
(one line for `dotnet.txt`, and an output-directory override so nothing is staged into
`build/wine-runtime`), `scripts/stage-all.sh` (an option for the Mono files), `App/Runtime/wi_wine.c`
(the launch-time top-up), `scripts/build-prefix-template.sh` (registry and fake files).

## 7. Device test commands

None yet. Nothing of this workstream is staged or built into the app; do not run a .NET test on
the phone on the basis of this file until section 1 says the staging exists.

## 8. Open questions to answer next (in this order)

1. Does the console test run on the Mac host Wine with host box64ec (dynarec and interpreter),
   with Mono reached through the `C:\windows\mono\mono-2.0` link?
2. What does Mono need from virtual memory (executable allocations, guard pages, faults for null
   checks, thread suspension for the garbage collector) and does Box64 cope in both modes?
3. `MONO_ENV_OPTIONS=--interpreter`: faster or more robust under Box64's interpreter?
4. Native ARM64 runtime (`libmono-2.0-arm64.dll` exists in the arm64 tarball): usable under JIT?
5. Does Mono start helper processes (the app has one Windows process)?
6. Sizes added to the app, and what can be left out.
