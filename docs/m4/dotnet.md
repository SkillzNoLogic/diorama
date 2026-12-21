# M4 .NET: Wine Mono in every bottle (workstream DotNet-Mono)

Status file, kept current after every finished step. Last update: 2026-12-21 19:05, checkpoint 3.
Everything below ran on the Mac (host Wine + host box64ec) or was compiled only; **nothing of
this has run on the phone yet** (rule: the phone belongs to the main session). Section 7 has the
device commands.

## 1. State in one table

| Step | State | Verified how and where |
|---|---|---|
| Wine Mono version and download | done: 11.3.0, `scripts/bootstrap-wine-mono.sh`, checksums pinned | Mac |
| Test programs `tests/pe-dotnet/` | **compiled**, reproducible (`build.sh`, `-deterministic`): `dnhello` (console), `dnforms` (Windows Forms), `dnxna` (FNA), each as x64, AnyCPU, ARM64; plus `dnhello-x86` and `dnhello-anycpu32` for the refusal rules | compile on the Mac (Roslyn 5.12 of the Homebrew `dotnet` SDK against Wine Mono's `4.8-api`) |
| Console test, x64 | **runs**: `[dotnet] ok` (runtime, arithmetic, formatting, sort, exceptions incl. null reference and divide by zero, file I/O, 4 threads + 7 GCs, thread pool) with box64ec dynarec and with the Box64 interpreter | Mac host Wine (`tests/pe-dotnet/host-run.sh`) |
| Console test, AnyCPU | **runs** as a 64-bit process, after a 6-line Wine change (section 4) | Mac host Wine with the same change (`build/wine-host-dotnet`) |
| Mono found in every bottle | `C:\windows\mono\mono-2.0` is a symbolic link to the app's Wine Mono, made at every launch by `refresh_mono()` in `App/Runtime/wi_wine.c` | the real C function on the Mac (`tests/pe-dotnet/topup-test.sh`): link, keys once, files; link follows a moved bundle; console test then runs in that bottle |
| Registry keys + `C:\windows\Microsoft.NET` | template change (`scripts/build-prefix-template.sh` runs `add-dotnet.py`) + launch-time top-up for old bottles (same function) | template built with `PREFIX_OUT=build/prefix-template-dotnet` (Mac); top-up test on the old and the new template |
| Staging | `scripts/dll-sets/dotnet.txt` (with `--apps`), `scripts/stage-wine-mono.sh`, `stage-all.sh --dotnet`, `WINE_RUNTIME=<dir>` override | staged into `build/wine-runtime-dotnet` (Mac); the trimmed Mono runs the tests on the host |
| App rules (`PEInfo.swift`, `Runtime.swift`, `ImportSheet.swift`) | x64 and AnyCPU .NET run (JIT: ready; no JIT: warning, interpreter); x86-only, "prefer 32-bit" and ARM64-only .NET refused with a reason | `tests/app-flow/run.sh`: 333 checks pass (24 new) |
| Windows Forms | Mono gets as far as creating the window; the Mac host has no display driver for x86-64 processes, so the window itself can only be seen on the phone | Mac host Wine: `Error creating window handle` (expected there) |
| FNA (XNA replacement) | managed FNA loads from Mono's GAC (`WineMono.FNA 26.8`); a game window fails on the host (no display); FAudio/FNAMF need Media Foundation, not staged | Mac host Wine (`dnxna-x64`) |
| Native ARM64 Mono (arm64 tarball) | does not start: `libmono-2.0-arm64.dll` DllMain returns FALSE (prebuilt, x18 TEB); not pursued | Mac host Wine (`dnhello-arm64`) |
| App build with all this | **not built** (Xcode build is the main session's); `wi_wine.c` passes `clang -fsyntax-only` for iOS, the Swift files compile in the host test | compile only |
| Device | not run | |

## 2. Wine Mono release

- This Wine wants **Wine Mono 11.3.0** (`WINE_MONO_VERSION` in `dlls/mscoree/mscoree_private.h`).
  `bootstrap-wine-mono.sh` fails if `vendor/wine` ever disagrees with the pinned version.
- Source: `https://dl.winehq.org/wine/wine-mono/11.3.0/`; WineHQ publishes no checksum for the
  tarballs, so the pinned values are those of the files as downloaded over HTTPS on 2026-12-21.

| File | sha256 | Unpacked | Used |
|---|---|---|---|
| `wine-mono-11.3.0-x86.tar.xz` (37.6 MB) | `54a1b0111c3fe4b785eae688af94d27e64995707ad648b6fee8000381b80d298` | `vendor/wine-mono-11.3.0` (225 MB, 2791 files) | yes |
| `wine-mono-11.3.0-arm64.tar.xz` (40.8 MB) | `227cbeef943c71d9bbcbd9d00ea026decbc4ecfb758346f13d2a34a7fd8ecfcf` | `vendor/wine-mono-11.3.0-arm64` (239 MB), only with `--arm64` | experiments only (does not start, section 6) |

The x86 tarball is the right one: all its native code is x86-64 (`bin/libmono-2.0-x86_64.dll`,
`lib/x86_64/*.dll`), which Box64 runs with and without a debugger. The arm64 tarball's ARM64/ARM64EC
DLLs are prebuilt native code (not signed by the app, x18 TEB access, 4 KB sections).

Licences (for the acknowledgements screen, still to be completed by whoever does that screen):
Mono runtime and class libraries MIT; Wine Mono's own parts LGPL-2.1 (`support/dotnetfakedlls.inf`
header); bundled FNA (Ms-PL), SDL3 (zlib), FAudio (zlib), FNA3D (zlib), BoringSSL in
`libmono-btls-shared.dll` (OpenSSL/ISC style). Not checked file by file.

## 3. How mscoree finds Mono, and what WiniOS does (verified on the Mac)

`get_mono_path()` (`dlls/mscoree/metahost.c`) tries `C:\windows\mono\mono-2.0` first, then
`HKCU\Software\Wine\Mono RuntimePath`, then `WINEDATADIR` and fixed Unix paths, which all need a
DOS drive for the result (bottles have no `Z:`). In an x86-64 process it wants
`bin\libmono-2.0-x86_64.dll`.

**WiniOS:** Mono is in the app bundle once, `wine/share/wine/mono/wine-mono-11.3.0`, and at
every launch `refresh_mono()` (`App/Runtime/wi_wine.c`, called next to `refresh_shared_drive`)
makes `<prefix>/drive_c/windows/mono/mono-2.0` a symbolic link to it (the bundle path changes
with every install). A real folder at that place (a Mono installed by hand) is left alone. Wine
follows the link like any directory; Mono then reads its assemblies as
`C:\windows\mono\mono-2.0\lib\mono\4.5\mscorlib.dll` (seen in the test output). No Wine change and
no copy per bottle for this part.

**Registry and files.** What Wine Mono's `support/winemono-support.msi` installs was measured by
installing it into a copy of the template on the Mac host Wine and diffing (64-bit half; its
32-bit custom action cannot run there). Kept, without the MSI's own product records:

- `scripts/prefix-template/dotnet-system.reg`: 36 keys in system.reg format: `.NETFramework`
  (`InstallRoot` = `C:\windows\Microsoft.NET\Framework64\`, `policy\v1.0..v4.0`),
  `NET Framework Setup\NDP\v1.1.4322, v2.0.50727, v3.0, v3.5, v4\Client, v4\Full` (`Release` =
  0x82348, `Version` 4.7.03190), Active Setup entries, `XNA\Framework\v4.0` (`Installed` = 1),
  and the same under `Wow6432Node`. Without `InstallRoot`, mscoree logs
  `LoadLibraryShim error reading registry key for installroot` (seen before the change).
- `C:\windows\Microsoft.NET\Framework64\v1.1.4322 ... v4.0.30319`: the cab's files
  (`machine.config`, stub `mscorlib.dll`, `csc.exe`, ...) plus "Wine placeholder DLL" stubs of
  `fusion.dll`, `ngen.exe`, `diasymreader.dll`, `mscorwks.dll`, ... (`[FakeDlls64]` of
  `dotnetfakedlls.inf`), made from the Wine build's builtins. `LoadLibraryShim("fusion.dll")`
  loads `Framework64\v4.0.30319\fusion.dll`. 2.2 MB. The 32-bit `Framework` half is left out.

`scripts/prefix-template/add-dotnet.py` makes that "prefix part" (`overlay`) and applies it to a
prefix (`apply`: copies missing files, appends the keys unless `NDP\v4\Full` is there).
New bottles: `build-prefix-template.sh` applies it to the template. Old bottles:
`refresh_mono()` appends `wine/share/wine/mono/prefix/system.reg.add` to `system.reg` and merges
`prefix/drive_c` when `system.reg` lacks the `NDP\v4\Full` key (checked with one `mmap`+`memmem`
per launch), before Wine starts.

## 4. Which programs can run (verified on the Mac, rules in `App/Models/PEInfo.swift`)

| Program (csc `/platform:`) | PE / CLR flags | In Wine | In WiniOS now |
|---|---|---|---|
| x64 | PE32+ AMD64, `ILONLY` (0x1) | x86-64 process | runs (Mac: `[dotnet] ok`, dynarec and interpreter) |
| anycpu | PE32 i386, `ILONLY` (0x1) | x86-64 process (`server/mapping.c` ComPlusNativeReady) | runs **with the Wine change below** |
| anycpu32bitpreferred | PE32 i386, `ILONLY\|32BITREQUIRED\|32BITPREFERRED` (0x20003) | 32-bit process (the preference comes with "32-bit required") | refused: "set to prefer 32-bit ... 32-bit programs aren't supported yet" |
| x86 | PE32 i386, `ILONLY\|32BITREQUIRED` (0x3) | 32-bit process | refused: "32-bit .NET program (built for x86 only)" |
| arm64 | PE32+ ARM64 | native ARM64 process, wants `libmono-2.0-arm64.dll` | refused: "built for ARM64 only" |
| mixed mode (no `ILONLY`) | PE32 | 32-bit | refused like x86 |

The earlier note that "prefer 32-bit" programs run as 64-bit was wrong: csc writes 0x20003 for
them, and Wine only makes PE32 images 64-bit when `32BITREQUIRED` is clear. Visual Studio 2012
and later default to "prefer 32-bit" for programs, so many real .NET programs fall in this row.
Ways to run them later: WoW64 (the 32-bit workstream), or treating 0x20003 like AnyCPU under
`__WINIOS__` (a server change in `vendor/wine-server-wt`, which is built without `__WINIOS__`
today), or clearing the flag in the imported copy (what `CorFlags /32BITREQ- /32BITPREF-` does).

**Wine change (needed for AnyCPU):** an AnyCPU EXE is PE32 with base 0x400000, and
`virtual_map_main_module()` limits every non-64-bit main image to the low 2 GB, where iOS (and
macOS) have nothing: the process failed with `c0000017` (`map_fixed_area out of memory for
0x400000`, `try_map_free_area ... range 0x10000-...`). Under `__WINIOS__` the limit is dropped for
images with `ComPlusNativeReady`; the image is then placed anywhere and the PE loader converts its
header (`convert_to_pe64`). Worktree `vendor/wine-dotnet`, branch `winios/dotnet`, commit
`1b3bfe8` "WINIOS: ntdll: Map AnyCPU .NET programs above 4 GB." (`dlls/ntdll/unix/virtual.c`,
+6 lines). `build/wine-ios-dotnet` is an APFS clone of `build/wine-ios` (= `winios/apps` af60c16)
with only `virtual.o`/`ntdll.so` rebuilt from the worktree (equivalent to a full build: no other
file differs). To merge: cherry-pick `1b3bfe8` onto `winios/apps`, rebuild `build/wine-ios`
(only ntdll.so changes), export the patch to `patches/wine/apps/`.
Mac equivalent for testing: `build/wine-host-dotnet` (APFS clone of `build/wine-host-display`,
`ntdll.so` relinked with the same 3 lines applied to `vendor/wine-host-wt`'s virtual.c).

App side: `PEInfo` now records the CLR flags (`corFlags`, read from the CLR header through the
section table) and derives `dotNetTarget` and `processMachine`; the summary line says
"Any CPU (runs as 64-bit)", "Any CPU, prefers 32-bit" or "32-bit x86 only". `runnability(...,
dotNet:)` needs `Runtime.hasDotNet` (the bundle has `wine/share/wine/mono/wine-mono-*/bin/
libmono-2.0-x86_64.dll`); without Mono in the bundle a .NET program is refused with "this build
of WiniOS has no .NET runtime". x64/AnyCPU .NET with JIT: ready; without JIT: warning
(interpreter); neither JIT nor signed code: refused, as for other x64 programs. Program records
saved by an older WiniOS have no CLR flags: a 32-bit .NET one is refused with "add it again"
(x64 ones are unaffected). `RunCoordinator.swift` needed no change (it asks `Runtime.runnability`).

## 5. Mono under Box64 (open questions answered on the Mac)

Mac host Wine, box64ec `build/box64-host-perf` (host KUSER address), `DNHELLO_BENCH_MS=3000`
(xorshift + `Math.Sqrt` loop). **Sanity numbers only, not comparable with the phone.**

| Box64 | Mono | Whole test (program clock) | Loop rate |
|---|---|---|---|
| dynarec | JIT (default) | 1.3 s without the loop | 37.9 M it/s |
| dynarec | interpreter (`WINE_MONO_AOT=interp`) | | 27.9 M it/s |
| interpreter (`BOX64_DYNAREC=0`) | JIT | 5.9 s without the loop | 1.27 M it/s |
| interpreter | interpreter (`WINE_MONO_AOT=interp`) | | 0.50 M it/s |

- `MONO_ENV_OPTIONS=--interpreter` has **no effect** (37.6 M it/s): Mono embedded through mscoree
  does not read it. The switch that works is Wine's own **`WINE_MONO_AOT=interp`** (mscoree
  calls `mono_jit_set_aot_mode(INTERP_ONLY)`; `WINE_MONO_VERBOSE=1` shows `interp_in` wrappers).
  It is slower in both Box64 modes, but it generates almost no x86 code at run time, so it is the
  fallback if Box64's handling of Mono's self-written code fails on the phone.
- What Mono needs, and what passed on the Mac in both Box64 modes: executable memory for its own
  JIT output (it writes x86-64 code into `VirtualAlloc(PAGE_EXECUTE_READWRITE)` memory, which Box64
  translates; to iOS that memory is plain data, so no JIT pages are needed for it); null checks
  through access violations (`NullReferenceException` test), x86 divide faults
  (`DivideByZeroException`), managed exceptions through several frames, thread suspension for
  the garbage collector (`SuspendThread`/`GetThreadContext`; 4 threads + 7 collections), thread
  pool. **Not known for the phone:** self-modifying-code detection in box64ec on 16 KB pages
  (HANDOFF lists the box64ec fault paths as untested on device) and thread suspension with the
  in-process server. Section 7 says what to look for.
- Helper processes: none. With `+process`, only the Mac's `start.exe` creates processes; the
  .NET process (console and Windows Forms) creates none. Mono's compilers (`csc.exe`, `mcs.exe`,
  CodeDom) would need a child process; they are not staged.
- Native ARM64 Mono (arm64 tarball, `dnhello-arm64.exe`): `libmono-2.0-arm64.dll` loads but its
  DllMain returns FALSE on the Mac host Wine ("Could not load Mono into this process"), most
  likely its x18 TEB access (the port keeps the TEB in TSD slot 6). On the phone it could at best
  work under a debugger (fault port), and its JIT would need native executable memory. Not pursued.
- Startup: the first `[dotnet]` line comes 70 ms (dynarec) / 380 ms (interpreter) after the
  program starts; Mono's init including `mscorlib` takes about 1 s on the Mac with the dynarec.

## 6. Sizes and what is left out

| Item | Size |
|---|---|
| Wine Mono as unpacked | 230 MB, 2791 files |
| **Staged (trimmed, default)** `wine/share/wine/mono/wine-mono-11.3.0` | **85.2 MB, 349 files** (bin 4.0, etc 0.7, lib/mono 68.5, lib/x86_64 12.0 MB) |
| the same, zip -9 (estimate of what the IPA grows by) | 45.0 MB |
| prefix part (`wine/share/wine/mono/prefix`) | 2.2 MB in the bundle; the template grows 50 -> 53 MB, so each new bottle by ~2.2 MB |
| Wine DLLs added by `dotnet.txt` (mscoree, fusion, diasymreader, wsock32, mswsock) | 4.5 MB staged; signed code +0.46 MB (50.43 vs 49.97 MB dylib) |
| staged runtime, `--x64 --apps` vs `--x64 --apps --dotnet` | 316 MB vs 406 MB |

Left out by `stage-wine-mono.sh` (each measured): reference assemblies `lib/mono/*-api` 105.0 MB
(never loaded, only for compilers); compilers and tools (`lib/mono/4.5/*.exe`, Roslyn
`Microsoft.CodeAnalysis.*`, xbuild, msbuild, lldb) 23.8 MB (need child processes); the 32-bit half
`bin/libmono-2.0-x86.dll` + `lib/x86` 14.7 MB (`--keep-32bit` keeps it); `support/` 1.4 MB.
`--full` stages everything. Could still go (not done, rarely used, each would break the programs
that use it): WPF (`PresentationFramework`, `PresentationCore`, `WindowsBase`, Ribbon, ...) plus
`wpfgfx_cor3.dll` 6.3 MB, `System.Web*`, `System.Data.Entity*`, `System.ServiceModel*`,
`System.Windows.Forms.DataVisualization`: about 28.6 MB together. WPF cannot draw without
Direct3D anyway.

## 7. Device test commands (for the main session; nothing here has run on the phone)

```sh
U=00008160-001529522180000A; B=dev.winios.app.46656N78RW
tests/pe-dotnet/build.sh                                            # needs the Homebrew dotnet SDK
WINE_BUILD=build/wine-ios-dotnet scripts/stage-all.sh --x64 --apps --dotnet   # AnyCPU needs this ntdll.so
#   (after cherry-picking 1b3bfe8 into vendor/wine and rebuilding build/wine-ios: drop WINE_BUILD=)
#   optional, for new bottles to get the keys from the template: scripts/build-prefix-template.sh --no-build
scripts/device-build.sh $U 46656N78RW
for f in dnhello-x64 dnhello-anycpu dnforms-anycpu dnhello-x86 dnhello-anycpu32; do
  xcrun devicectl device copy to --device $U --domain-type appDataContainer --domain-identifier $B \
    --source tests/pe-dotnet/build/$f.exe --destination Documents/$f.exe; done
```

Runs (add `--no-debugger` right after `$B` for the run without JIT; then add `WAIT=300` before the script):

| What | Arguments after `$U $B` |
|---|---|
| existing bottle (made before this build), console x64, JIT | `-run-bottle=npp -import-from-documents=dnhello-x64.exe -winedebug=+loaddll` |
| existing bottle, AnyCPU, no debugger | `--no-debugger -run-bottle=npp -import-from-documents=dnhello-anycpu.exe` |
| new bottle, AnyCPU, JIT | `-run-bottle=dotnet -run-fresh -import-from-documents=dnhello-anycpu.exe -wine-env=DNHELLO_BENCH_MS=3000` |
| Windows Forms window, JIT | `-run-bottle=dotnet -import-from-documents=dnforms-anycpu.exe -wine-env=DNFORMS_CLOSE_MS=8000 -wine-shot=6` (`SHOTS="5"` for a device screenshot) |
| Mono interpreter (if the JIT path misbehaves) | add `-wine-env=WINE_MONO_AOT=interp` |
| refusals | `-run-bottle=dotnet -import-from-documents=dnhello-x86.exe`, then `dnhello-anycpu32.exe` |

Expected in `build/wine.log`, in this order (`refresh_mono`, then Wine, then the program's stdout):

```
[winios ...] prefix: C:\windows\mono\mono-2.0 is the app's wine-mono-11.3.0 (.NET)      (first run of each bottle; after every reinstall)
[winios ...] prefix: .NET registry keys added, C:\windows\Microsoft.NET files added    (only in a bottle without them: npp; not in a new bottle from a rebuilt template)
... Loaded L"C:\\windows\\system32\\mscoree.dll" ... builtin                               (with +loaddll)
... Loaded L"C:\\windows\\mono\\mono-2.0\\bin\\libmono-2.0-x86_64.dll" ... builtin
[dotnet]     NN ms  start: Mono 6.13.0 (tarball)
[dotnet]     NN ms  CLR 4.0.30319.42000, 64-bit process, OS Microsoft Windows NT ..., PROCESSOR_ARCHITECTURE=AMD64
[dotnet]     NN ms  corlib: C:\windows\mono\mono-2.0\lib\mono\4.5\mscorlib.dll
...
[dotnet]     NN ms  threads + GC: 4 threads done, N collections, ...
[dotnet] ok
```
and in `selftest.txt` `RESULT run: the program ended ...`. Windows Forms: `[winforms] start`,
`[winforms] shown ...`, a window with a button on the desktop image, then `[winforms] closed`.
Refusals: `RESULT run: can't start: 32-bit .NET program (built for x86 only): ...` and
`... set to "prefer 32-bit": ...`. Without JIT the bottle page says ".NET program: runs through
Wine Mono without JIT, in the Box64 interpreter (slow)".

What a failure would point to: no `mono-2.0` line: the bundle has no `wine/share/wine/mono`
(staged without `--dotnet`); `err:mscoree:CLRRuntimeInfo_GetRuntimeHost Wine Mono is not
installed`: the link is wrong; `c0000017` for the AnyCPU program: the app was staged from a
Wine build without `1b3bfe8`; a hang at "threads + GC": thread suspension; a crash in JIT output
or `EXCEPTION_ILLEGAL_INSTRUCTION` in Mono-generated code: box64ec's self-modifying-code path:
retry with `WINE_MONO_AOT=interp`.

## 8. Celeste (owner's test game; inspected read-only, nothing run or copied)

The files are at `~/Downloads/Celeste` (the path `~/Downloads/Celeste-SteamRIP.com/Celeste` given
in the task does not exist). Read with `System.Reflection.Metadata` (a scratch script) and
`llvm-readobj`:

| File | What |
|---|---|
| `Celeste.exe` (2.5 MB) | .NET, **PE32 i386, CLR flags `ILONLY \| 32BITREQUIRED` (0x3) = x86 only**, GUI, base 0x400000. References `mscorlib`, `System`, `System.Core`, `System.Xml` 4.0, **`Microsoft.Xna.Framework`, `.Graphics`, `.Game` 4.0.0.0** (the real XNA 4.0, not FNA), `Steamworks.NET` 10.0. P/Invokes `fmod`, `fmodstudio`. |
| `Celeste.exe.config` | `<supportedRuntime version="v4.0" sku=".NETFramework,Version=v4.5"/>` |
| `Steamworks.NET.dll` | .NET, x86 only (0x3); P/Invokes `CSteamworks`, `sdkencryptedappticket` |
| `fmod.dll`, `fmodstudio.dll` | **32-bit x86**, FMOD Studio **1.10.14** (build 102821); import ws2_32, winmm, msacm32, kernel32, user32, advapi32, ole32 |
| `CSteamworks.dll`, `steam_api.dll` | 32-bit x86 (`steam_api.dll` is not Valve's: it imports iphlpapi/ws2_32 and the original is kept as `steam_api.dll.bak`; see HANDOFF about this copy) |
| `Content/` (1.1 GB) | XNB files built for Windows (`XNBw`), effects as XNB, FMOD banks in `Content/FMOD/Desktop`; a "Reach" string in the EXE, no "HiDef" |

Nothing in it is 64-bit. What it needs: XNA 4.0 -> Wine Mono's GAC has `Microsoft.Xna.Framework*`
4.0.0.0 (token 842cf8be1de50553) forwarding to `WineMono.FNA` (FNA), which needs `FNA3D.dll` +
`SDL3.dll` (graphics, and through them Vulkan/Direct3D: the Graphics workstream) and
`FAudio.dll` (XNA audio; Media Foundation imports, not staged); the game's own sound is FMOD
1.10.14 (32-bit DLLs). The `XNA\Framework\v4.0` registry key is in the bottle.

A 64-bit way exists only with changes to the game folder (not done, the owner's call): clear the
32-bit flag of `Celeste.exe` and `Steamworks.NET.dll` (CorFlags; Mono does not check strong-name
signatures of a program), replace `fmod.dll`/`fmodstudio.dll` with the x64 DLLs of the same FMOD
Studio 1.10.14 (FMOD's own download), and `CSteamworks.dll`/`steam_api.dll` with x64 builds (or
leave Steam out). Then it would be an AnyCPU-like XNA program that Wine Mono runs as x86-64, still
waiting for Direct3D/Vulkan and audio. Otherwise it waits for the 32-bit (WoW64) work.

## 9. Files changed in the main repository

| File | Kind |
|---|---|
| `scripts/bootstrap-wine-mono.sh` | new (earlier) |
| `tests/pe-dotnet/dnhello.cs` (expected sum fixed), `dnforms.cs`, `dnxna.cs`, `build.sh` (+x86, +anycpu32) | new |
| `tests/pe-dotnet/host-run.sh` | new: Mac host run with the app's link and top-up |
| `tests/pe-dotnet/topup-test.sh` | new: the real `refresh_mono()` on the Mac, then a run in that bottle |
| `scripts/stage-wine-mono.sh` | new |
| `scripts/dll-sets/dotnet.txt` | new |
| `scripts/prefix-template/add-dotnet.py`, `dotnet-system.reg` | new |
| `scripts/stage-wine-runtime.sh` | **shared**: `dotnet.txt` added to the `--apps` list; `OUT` honours `WINE_RUNTIME` (2 lines) |
| `scripts/stage-all.sh` | **shared**: `--dotnet` (runs `stage-wine-mono.sh`), `WINE_RUNTIME=<dir>` (exported to the steps; logs `<dir>.stage-*.log` then) |
| `scripts/build-prefix-template.sh` | **shared**: runs `add-dotnet.py apply` on the template when `vendor/wine-mono-*` exists (4 lines) |
| `App/Runtime/wi_wine.c` | **shared**: `file_contains()`, `refresh_mono()`, one call after `refresh_shared_drive` |
| `App/Models/PEInfo.swift` | CLR flags, `dotNetTarget`, `processMachine`, .NET rules in `runnability(..., dotNet:)` |
| `App/Runtime/Runtime.swift` | `hasDotNet`, passed to `runnability` (2 places) |
| `App/Views/ImportSheet.swift` | one call passes `dotNet: Runtime.hasDotNet` |
| `tests/app-flow/main.swift` | groups "pe: .NET synthetic" and "pe: .NET test programs" |
| `docs/m4/dotnet.md` | this file |

Shared scripts were edited by writing a temporary file and `mv`-ing it over the old one.
Not edited although stale: `docs/apps/runtimes.md` still says ".NET: no" (owner: main session).
Build outputs of this workstream (git-ignored): `build/wine-ios-dotnet`, `build/wine-host-dotnet`,
`build/wine-runtime-dotnet`, `build/prefix-template-dotnet{,.tar.zst,.manifest}`,
`build/dotnet-host`, `build/dotnet-topup`.

## 10. Open problems and next steps

1. Run section 7 on the phone (existing bottle and new bottle, with and without a debugger).
2. Merge `1b3bfe8` into `winios/apps` (patch file in `patches/wine/apps/`).
3. "Prefer 32-bit" .NET programs (common) are refused: decide between WoW64, a server-side
   `__WINIOS__` rule, or an import-time flag change (section 4).
4. FNA games: stage FAudio/FNAMF's Media Foundation closure and Direct3D/Vulkan with the Graphics
   and Audio workstreams; `DNXNA_RUN=1 dnxna-x64.exe` is the test (opens one frame).
5. Size: 45 MB more in the IPA; WPF and server-side assemblies (28.6 MB) could become optional.
6. Licence list for the acknowledgements screen (section 2) to be completed.
7. Disk: 14 GB free at checkpoint 3 (27 GB at the start; other workstreams were building).
