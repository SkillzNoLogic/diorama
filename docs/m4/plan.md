# M4: input, graphics, sound, 32-bit, .NET

Date: 2026-12-21. Request: a usable Windows gaming environment (configurable touch controls,
Bluetooth keyboard/mouse, controllers, Direct3D on the GPU, sound, 32-bit programs, .NET,
one settings area). This is the plan and the contract between the people (agents) working on it.

## 1. What exists (the eight points the request asks for)

| # | Area | Today |
|---|---|---|
| 1 | Architecture | SwiftUI app -> C launcher (`App/Runtime/wi_wine.c`) -> Wine 12.0-rc3 in the app's own process -> in-process wineserver. **One Windows process per app launch** (iOS has no fork/exec). |
| 2 | Wine | PE side ARM64X (aarch64 + arm64ec) built with llvm-mingw; Unix side iOS dylibs. Branch `winios/apps` in `vendor/wine`, exported to `patches/wine/`. No services, no driver stack (`winedevice`, `plugplay`, `winebus.sys` do not run). |
| 3 | Box64 | `box64ec.dll` (ARM64EC x86-64 translator) staged as `xtajit64.dll`. Dynarec only with a debugger attached (Mac lldb or StikDebug), interpreter otherwise. |
| 4 | Display | `wineuikit.drv`: every window is a bitmap, composited in the driver, handed to the app through `winios_display.h` (`present`). No Vulkan, no OpenGL. |
| 5 | Input | Touch -> absolute pointer events, on-screen keyboard and key bar -> scancodes or WM_CHAR, through `__wine_uikit_pointer_event` / `__wine_uikit_key_event`. No relative mouse, no hardware keyboard handling, no controllers. |
| 6 | Bottles | A bottle is a copy of a prefix template built on the Mac (`scripts/build-prefix-template.sh`); programs are imported into `C:\Programs\<name>`. Wine's DLLs are loaded from the app bundle, not from the bottle. |
| 7 | Build | `scripts/build-wine-ios.sh` (`WINE_SRC`, `WINE_OUT`), `build-box64-ios.sh`, `stage-all.sh`, `device-build.sh`, XcodeGen `project.yml`. `vendor/` and `build/` are not in git. |
| 8 | iOS limits | Free-team signing, no extra entitlements. No JIT without a debugger. 16 KB pages. **Nothing can be mapped below 4 GB** (measured, `docs/spikes/M1-results.md`). Only signed code from the bundle runs natively without JIT. |

## 2. Limits that shape the plan

| Limit | Consequence |
|---|---|
| Nothing below 4 GB | 32-bit Windows code cannot sit at its own addresses. 32-bit needs a translator that adds a base to every guest address, and Wine's 32-to-64 layer has to do the same. This is research, not integration. |
| One Windows process, no driver stack | Controllers cannot go through Wine's HID stack (`winebus.sys`). XInput gets its own backend inside `xinput*.dll`; DirectInput pads are a later step. Installers that start other programs still do not work. |
| No JIT without a debugger | Games are interpreted (about 7 % of native) unless StikDebug or the Mac is attached. Wine's own code (Direct3D, sound mixing) is native either way. |
| iPhone and pointer lock | UIKit's pointer lock is an iPad feature. On the iPhone relative mouse input has to come from `GCMouse`; to be measured. |

## 3. Workstreams

| Name | Goal | First proof on the phone | Wine branch / build dir |
|---|---|---|---|
| Graphics-Vulkan | Vulkan through MoltenVK, a Metal layer in the display driver, Wine's Direct3D (wined3d Vulkan renderer first; DXVK and vkd3d evaluated) | a Vulkan triangle, then a Direct3D 11 triangle, drawn by the GPU | `winios/graphics`, `build/wine-ios-graphics` |
| Audio-Driver | Wine audio driver on RemoteIO + AVAudioSession; mmdevapi, winmm, dsound, xaudio2 staged | a tone played through WASAPI, waveOut, DirectSound and XAudio2; level measured at the output | `winios/audio`, `build/wine-ios-audio` |
| Input-System | One input hub for touch controls, joysticks, on-screen keyboard, hardware keyboard, mouse, controllers; Input Builder editor; profiles; XInput backend; settings area | a Windows test program logs the keys, mouse deltas and XInput state it receives while the Mac drives the hub | `winios/input`, `build/wine-ios-input` |
| WoW64-32bit | Find out what 32-bit needs given the 4 GB limit; build the 32-bit Windows side of Wine and `wowbox64.dll`; design and prototype guest address offsetting | a 32-bit console hello, or a written, measured reason why not yet | `winios/wow64`, `build/wine-ios-wow64` |
| DotNet-Mono | Wine Mono available to every bottle (shared install in the app, no installer run), `mscoree` staged | a 64-bit .NET Framework console program and a WinForms window | `winios/dotnet` if Wine changes are needed |

Order of integration on the phone: Audio and Input first (small Wine changes), then Graphics,
then .NET, then whatever 32-bit yields. Each is tested alone, then merged into `winios/apps`.

## 4. Rules for everybody working on this

- The phone and the iPad belong to the main session. No `devicectl`, `device-build.sh`,
  `device-jit-test.sh`. Hand over exact test commands and expected log lines instead.
- `vendor/wine` (branch `winios/apps`), `build/wine-ios` and `build/wine-runtime` belong to the
  main session. Wine work happens in your own worktree and build directory (table above):
  `git -C vendor/wine worktree add "$PWD/vendor/wine-<name>" -b winios/<name> winios/apps`, then
  `WINE_SRC=vendor/wine-<name> WINE_OUT=build/wine-ios-<name> scripts/build-wine-ios.sh -j4 ...`.
  Commit there (`-c user.name=WiniOS -c user.email=noreply@winios.invalid`, subject starts with
  `WINIOS: `), iOS-only code under `__WINIOS__`.
- In the main repository: no commit, push, stash or checkout. Edit only your own files; prefer new
  files. Shared files (`project.yml`, `WiniOSApp.swift`, `DesktopView.swift`, `RunHook.swift`,
  `wi_wine.c`, `wi_display.c`, `winios_display.h`, `winios_host.h`, the stage scripts): smallest
  possible edit, listed in your report. Never revert somebody else's change.
- App builds use your own derived data (`-derivedDataPath build/DD-<name>`), builds use `-j4`.
- Interfaces between Wine's Unix side and the app: everything is one process, so a Unix library
  may look an app function up with `dlsym(RTLD_DEFAULT, "wi_...")`. Do not add fields to
  `winios_host.h` for this. `winios_display.h` is owned by Graphics-Vulkan; Input-System adds
  its entry points as new exported functions of `wineuikit.so`, not as struct fields.
- `wineuikit.drv/window.c`: Graphics-Vulkan stays out of the "input events" section,
  Input-System stays out of everything else. New code goes into new files where possible.
- Every feature needs a test the main session can run from the Mac and read from the log, with
  nobody touching the phone: a Windows test program under `tests/pe-<name>/` plus launch
  arguments (`App/RunHook.swift`). Logic that can be tested on the Mac gets host tests under
  `tests/<name>/run.sh`.
- Do not say something works unless it ran. Say "compiled only" when that is the case.
- Third-party code: public sources only, version pinned with a checksum in a `scripts/bootstrap-*.sh`,
  into `vendor/` (not in git), licence noted for the acknowledgements screen.
- Notes go to `docs/m4/<name>.md`: what was built, how to build it, how to test it, what is open.
