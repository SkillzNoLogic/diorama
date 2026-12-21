# Runtime libraries in every bottle

Date: 2026-12-21. List: `scripts/dll-sets/runtimes.txt` (staged with `--apps`). Test:
`tests/pe-runtimes/` (`rtcheck` loads each library and calls or looks up one function).

Programs often ship "redistributable" installers for the libraries they need. WiniOS does not run
those installers: every one looked at so far is a 32-bit program (also the ones named `x64`), two
only download the real installer, and Wine has its own version of most of what they install.
Instead the libraries are part of the app and every bottle has them, old bottles included (they
are loaded from the app, not copied into the bottle).

| Installer | What it installs | In WiniOS |
|---|---|---|
| `vcredist_2015-2019_x64.exe` | Visual C++ 2015-2022 runtime, 64-bit | in every bottle: `msvcp140*`, `vcruntime140*`, `concrt140`, `vcomp140`, `ucrtbase` |
| `vcredist_x64.exe` (2010) | Visual C++ 2010 runtime, 64-bit | in every bottle: `msvcr100`, `msvcp100`, `vcomp100`, `atl100` |
| (2012, 2013 installers) | Visual C++ 2012 and 2013 runtimes, 64-bit | in every bottle: `msvcr110/120`, `msvcp110/120`, `vcomp110/120`, `atl110` |
| `vcredist_2015-2019_x86.exe`, `vcredist_x86.exe` | the same for 32-bit programs | no: WiniOS runs no 32-bit programs yet |
| `dotNetFx40_Full_setup.exe` | .NET Framework 4 | no: needs Wine Mono (Wine's .NET replacement) in the bottle; not there yet |
| `xnafx40_redist.msi` | XNA 4.0, a 32-bit only game library on top of .NET | no: needs 32-bit, .NET, and Direct3D (Wine Mono brings a replacement, FNA) |
| `dxwebsetup.exe` | DirectX 9 helper libraries (`d3dx9_*`, `xinput1_3`, `xaudio2_7`, ...) | no: Wine has them and they are built, but there is no Direct3D output and no sound yet, so they are not staged |
| `oalinst.exe` | OpenAL (3D sound) | no: Wine has none; needs OpenAL Soft and sound output |

## Checked on the phone (iPhone 18 Pro)

| Run | Result |
|---|---|
| `rtcheck-x86_64.exe`, existing bottle, no JIT, before | 15 of 20 missing |
| the same, after | 20 of 20 ok |
| `rtcheck-aarch64.exe`, with JIT | 19 of 19 ok (`vcruntime140_1.dll` is x64 only and left out) |
| x64 Notepad++ after the change, no JIT | first window 0.4 s, normal exit |

Cost: signed code in the app 40.7 MB before, 47.6 MB now; the staged runtime 288 MB before, 316 MB now.

Not included: Visual C++ 2005 and 2008 (`msvcr80`, `msvcr90`; built, add them to the list when a
program asks), MFC (Wine has no `mfc140`; a program that needs it has to bring the DLL itself).

## What games need beyond this (in the order it should be built)

1. **Direct3D on screen.** Wine's Direct3D needs Vulkan or OpenGL; the display driver draws
   windows as bitmaps only. Plan: MoltenVK (Vulkan on Metal) in the app, Wine's Vulkan loader,
   a Metal layer in `wineuikit.drv`, then Wine's Direct3D on top (or DXVK).
2. **Sound.** No audio driver for iOS yet (`mmdevapi` has nothing to talk to).
3. **32-bit programs.** Wine's WoW64 mode plus Box64's 32-bit translator (`wowbox64.dll`, in
   `vendor/box64/wine/wow64`). Needs the 32-bit Windows side of Wine built as well.
4. **.NET.** Wine Mono into the bottle template; it runs as translated x86 code.
5. Game controllers, full screen and relative mouse input: part of the input work.
