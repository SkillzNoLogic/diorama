# Celeste as a 64-bit Windows program (Celeste-64, 2026-12-21)

Goal: run the owner's Celeste (Steam, Windows build 1.4.0.0) in WiniOS as a 64-bit .NET program,
because 32-bit programs are not supported yet. Rules: work on a copy in `build/celeste64`
(git-ignored), no game file or third-party binary in the repository, nothing that pretends Steam
is running or that the game is owned.

## 1. State

| Step | State | How it was checked |
|---|---|---|
| Copy + inspection (headers, P/Invokes, Steam path, content, save paths) | **done** | `scripts/corflags.py`, ILSpy (`ilspycmd` 11.3, scratch tool, output kept off the repository) |
| 32-bit flags cleared in the copy (`Celeste.exe`, `Steamworks.NET.dll`) | **done**, `scripts/prepare-celeste64.sh` | the copy loads as a 64-bit process under the Mac host Wine (section 4) |
| **Steam** | **STOP: the Steam build cannot start without a running Steam client** (section 2) | read in the IL; reproduced on the Mac |
| 64-bit FMOD 1.10.14, FNA natives | not fetched (pointless while the Steam check ends the program; section 5 says what is needed) | - |
| Mac host run | **runs to the Steam check and ends there**: Mono x86-64, XNA mapped to FNA, `DllNotFoundException: CSteamworks`, error log written, exit | section 4 |
| Phone | not run (main session owns the phone); optional commands in section 6 would show the same end | - |

## 2. The blocker: Celeste.Main requires Steam

`Celeste.Celeste.Main` (Celeste.exe 1.4.0.0, decompiled; the first thing the program does after
reading its settings):

```csharp
Settings.Initialize();
if (SteamAPI.RestartAppIfNecessary(SteamID))   // SteamID = 504230
    return;
if (!SteamAPI.Init()) {
    ErrorLog.Write("Steam not found!");
    ErrorLog.Open();
    return;
}
...
celeste = new Celeste();      // window, graphics, FMOD, content: all after this line
```

The whole block sits in a `try`; any exception is written to `error_log.txt` and Main returns.
`Steamworks.NET` (10.0, 864 P/Invokes into `CSteamworks`, 8 into `sdkencryptedappticket`)
passes both calls straight to the native library (`InteropHelp.TestIfPlatformSupported()` is
empty). What happens therefore, in every case that is allowed:

| Situation | Outcome |
|---|---|
| PC, Steam closed, Valve's `steam_api.dll` | `RestartAppIfNecessary` returns true (it asks Steam to start the game) and Main returns; with a `steam_appid.txt` next to the exe, `Init()` returns false: "Steam not found!", exit |
| Real 64-bit Valve libraries (`steam_api64.dll` + a 64-bit `CSteamworks`) in WiniOS | the same: there is no Steam client inside WiniOS (and none for iOS) for `Init()` to reach. Also, the Steamworks SDK download needs a Steamworks partner login (not allowed here) |
| Steamworks absent (this copy) | `DllNotFoundException: CSteamworks` at `RestartAppIfNecessary`, caught, error log, exit (verified, section 4) |
| 32-bit route (WoW64, when it exists) | the same Steam check: the blocker does not depend on 32 or 64 bit |

So the Steam build ends before it opens a window, loads FMOD or reads any content. The only ways
past that line are a Steam emulator, a stub that reports success, or an IL patch that removes the
check, all of which the owner's rule excludes. The game folder on this Mac carries such an
emulator (`steam_api.dll` is not Valve's, `steam_settings/`, `steam_interfaces.txt`;
Valve's original is `steam_api.dll.bak`); it was not copied and not used.

What would work legitimately (owner's decision, nothing done):
- A **DRM-free build** of Celeste (sold separately, e.g. on itch.io). Not checked whether that
  build's `Celeste.exe` references Steamworks at all; check with the commands in section 3 before
  buying anything. If it does not, `prepare-celeste64.sh` plus section 5 is the route.
- The Steam beta "opengl" (FNA) build was not looked at; it comes from the same Steam depot and
  very likely has the same check (not verified).

## 3. Inspection of the files (`~/Downloads/Celeste`, read only)

| File | Header (`scripts/corflags.py`) | Notes |
|---|---|---|
| `Celeste.exe` 2.5 MB | i386 PE32 EXE, .NET, flags 0x3 `ILONLY \| 32BITREQUIRED`, no strong name | runtime v4.0, `.config`: `supportedRuntime v4.0, .NETFramework 4.5`. References mscorlib/System/System.Core/System.Xml 4.0, `Microsoft.Xna.Framework`, `.Game`, `.Graphics` 4.0.0.0, `Steamworks.NET`. P/Invokes: 320 into `fmod`, 169 into `fmodstudio` (FMOD's C# wrapper, `DllImport("fmod")` / `("fmodstudio")`) |
| `Steamworks.NET.dll` | i386 PE32 DLL, .NET, flags 0x3, no strong name | P/Invokes `CSteamworks`, `sdkencryptedappticket` |
| `fmod.dll` 1.5 MB, `fmodstudio.dll` 1.1 MB | i386 PE32 DLL native | FMOD Studio 1.10.14 |
| `CSteamworks.dll`, `steam_api.dll`, `steam_api.dll.bak` | i386 PE32 DLL native | see section 2 |
| `Content/` 1.1 GB, 1211 files | `Dialog` (txt), `Effects` (13 XNB), `FMOD/Desktop` (7 banks, 635 MB), `Graphics` (Atlases as `.data`/`.meta`, 454 MB), `Maps` (`.bin`), `Monocle`, `Overworld` (obj/png), `Tutorials` | |
| `_Lena Raine - Celeste (2018)/` 1.4 GB | the soundtrack (mp3s) | not copied |

Paths the game uses, all relative to the **current directory**: `Saves/` (`settings.celeste`,
`<n>.celeste`), `Backups/`, `error_log.txt` (`ErrorLog.Open` then `Process.Start`s it). WiniOS
starts a program with its own folder as the current directory (`App/Runtime/RunCoordinator.swift`
line 105), so these land in `C:\Programs\celeste64\`.

Hashes of the originals the script expects (warns otherwise): `Celeste.exe` `1a1e117a...e80b5`,
`Celeste.exe.config` `8cb08774...939a`, `Steamworks.NET.dll` `6c6b307e...a3085` (full values in
the script and in `build/celeste64.MANIFEST.txt`).

## 4. What ran on the Mac

`scripts/prepare-celeste64.sh` (no options) rebuilds `build/celeste64` in about a second
(APFS clones): `Celeste.exe`, `.config`, `Steamworks.NET.dll` and `Content/`; 1214 files,
1.08 GiB (1,136,768 KB); flags 0x3 -> 0x1 in both assemblies (`Celeste.exe` sha256 after the
change `3a23c63f...1a5c`). Then the copy ran under the Mac host Wine like
`tests/pe-dotnet/host-run.sh` does it (fresh copy of `build/prefix-template`, the Mono link, the
.NET top-up, `build/wine-host-dotnet`, host `box64ec` dynarec), with the whole folder in
`C:\Programs\celeste64` and that folder as the current directory. 2.3 s wall, exit 0.

```
Loaded L"C:\\Programs\\celeste64\\Celeste.exe" at 000000020F000000: native          (above 4 GB: 64-bit process, patch 0011)
Loaded L"C:\\windows\\mono\\mono-2.0\\bin\\libmono-2.0-x86_64.dll" ... builtin
Loaded L"...\\gac\\Microsoft.Xna.Framework.Game\\4.0.0.0__842cf8be1de50553\\Microsoft.Xna.Framework.Game.dll"
Loaded L"...\\gac\\WineMono.FNA\\26.8.0.0__0738eb9f132ed756\\WineMono.FNA.dll"         (XNA 4.0 -> FNA)
Loaded L"...\\gac\\Microsoft.Xna.Framework.Graphics\\4.0.0.0__...", L"...Microsoft.Xna.Framework.dll"
Loaded L"C:\\Programs\\celeste64\\Steamworks.NET.dll" ... native
System.DllNotFoundException: CSteamworks assembly:<unknown assembly> type:<unknown type> member:(null)
  at (wrapper managed-to-native) Steamworks.NativeMethods.SteamAPI_RestartAppIfNecessary(Steamworks.AppId_t)
  at Steamworks.SteamAPI.RestartAppIfNecessary (Steamworks.AppId_t unOwnAppID) [0x00005]
  at Celeste.Celeste.Main (System.String[] args) [0x00014]
Failed to open the log!
```

`error_log.txt` was written in the game folder with the same exception (Monocle error log).
Verified therefore: the flag change makes Wine Mono run the game as x86-64, the XNA references
resolve to Wine Mono's FNA, and the program ends at the Steam check as on a PC without Steam.
Not reached: window, FNA3D, FMOD, content, saves.

## 5. What a 64-bit run would need past the Steam check (for a DRM-free build; not done)

- **XNA / FNA natives: nothing to add.** Wine Mono 11.3.0 ships FNA 26.8 with x86-64 natives in
  `lib/x86_64` (`FNA3D.dll`, `SDL3.dll` = SDL 3.4.14, `FAudio.dll`, `FNAMF.dll`) and maps them in
  `WineMono.FNA.dll.config` (`$mono_libdir\x86_64\...`), so they stay in the staged runtime,
  not in the game folder. FNA3D's drivers in that build: `SDLGPU`, `D3D11`, `OpenGL` (no own
  Vulkan driver any more). Choices on the phone: `FNA3D_FORCE_DRIVER=SDLGPU` with
  `SDL_GPU_DRIVER=vulkan` (SDL_GPU -> `vulkan-1.dll` -> winevulkan -> MoltenVK; SDL would try
  D3D12 first otherwise) or `FNA3D_FORCE_DRIVER=D3D11` (wined3d on Vulkan; FNA3D wants feature
  level 10_0+). OpenGL does not exist on iOS. SDL audio: `SDL_AUDIO_DRIVER=wasapi` (or
  `directsound`), both pass on the phone. FAudio and FNAMF import `mfplat`/`mfreadwrite` (+
  `propsys`): `mfplat`, `mfreadwrite` are in `scripts/dll-sets/audio.txt`, `propsys` in `apps.txt`; Celeste itself plays its sound
  through FMOD, so FAudio matters only if FNA's audio is touched.
- **FMOD Studio 1.10.14 x64** (`fmod64.dll`/`fmodstudio64.dll` in FMOD's own naming, to be put
  in the folder as `fmod.dll` and `fmodstudio.dll`, which is what `DllImport("fmod")` /
  `("fmodstudio")` resolve to). FMOD's download page needs an account (not allowed here).
  Candidate public source: the Everest mod loader's Windows x64 native libraries (MIT for
  Everest; FMOD itself is under FMOD's EULA, redistributable with a game). Not fetched, URL and
  checksum not pinned. FMOD imports ws2_32, winmm, msacm32, ole32 (all staged); its output
  would go through WASAPI.
- **Steamworks:** absent (section 2).

## 6. Phone commands (optional: shows the same end on the phone)

Main session only. Needs an app with Wine Mono staged (`scripts/stage-all.sh --x64 --apps
--dotnet`, as for `docs/m4/dotnet.md`). The import accepts the edited exe:
`PEInfo.dotNetTarget` is `.anyCPU` for `ILONLY` without `32BITREQUIRED`, so the import lists it
as "Any CPU (runs as 64-bit) · Windowed · .NET" (JIT: ready; no JIT: warning, interpreter).

```sh
U=00008160-001529522180000A; B=dev.winios.app.46656N78RW
scripts/prepare-celeste64.sh
xcrun devicectl device copy to --device $U --domain-type appDataContainer --domain-identifier $B \
  --source build/celeste64 --destination Documents/celeste64          # 1.08 GiB, 1214 files; time not measured
scripts/device-jit-test.sh $U $B -run-bottle=celeste -run-fresh -import-from-documents=celeste64 \
  -run-exe='C:\Programs\celeste64\Celeste.exe' -winedebug=err+all,+loaddll -wine-timeout=120
```

Expected in `build/selftest.txt`: `run: imported Documents/celeste64 (folder) as
C:\Programs\celeste64: 1214 files, 1161.5 MB ...`, `* C:\Programs\celeste64\Celeste.exe (Any CPU
(runs as 64-bit) · Windowed · .NET)`, then `RESULT run: the program ended after N s`. In
`build/wine.log`: the `Loaded` lines of section 4 and the `DllNotFoundException: CSteamworks`
stack. Possible other outcomes: `import ... failed: not enough space` (needs ~1.2 GB free on the
phone, plus the Documents copy: delete `Documents/celeste64` after the import); a Mono crash
before Main (then retry with `-wine-env=WINE_MONO_AOT=interp`). Delete the bottle afterwards.
Anything beyond that (window, FNA3D, FMOD) cannot be reached with the Steam build.

## 7. Files

| File | What |
|---|---|
| `scripts/corflags.py` | new: shows/clears CLR header flags (refuses mixed-mode, strong-named, PE32+) |
| `scripts/prepare-celeste64.sh` | new: rebuilds `build/celeste64` from the game folder |
| `docs/m4/celeste64.md` | this file |

Git-ignored outputs: `build/celeste64`, `build/celeste64.MANIFEST.txt`,
`build/celeste64-host/run.log` (Mac run log; the prefix with the game copy was deleted).
No Wine or app change. No download.

## 8. Next steps

1. Owner: decide whether to get a DRM-free build. Check first that its `Celeste.exe` has no
   Steamworks reference (`scripts/corflags.py` for the flags; `strings Celeste.exe | grep -i steam`).
2. With such a build: pin a 64-bit FMOD 1.10.14 source in `prepare-celeste64.sh`
   (section 5), then the Mac run to window creation, then the phone with
   `-wine-env=FNA3D_FORCE_DRIVER=SDLGPU -wine-env=SDL_GPU_DRIVER=vulkan` (or `D3D11`).
