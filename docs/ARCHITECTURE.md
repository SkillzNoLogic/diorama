# WiniOS — Architecture Overview

A sideloadable iOS 27+ app that runs Windows programs the way CrossOver does on a Mac:
no Windows install, no virtual machine. Windows programs run directly, their Windows API
calls are answered by **Wine**, and their x86 code is translated to ARM64 by a
**translator** (CrossOver uses Apple's Rosetta 2 for this; iOS has no Rosetta, so we bring
our own).

Distribution: unsigned `.ipa` built by `scripts/package-ipa.sh`, signed and installed
with **Sideloadly**. JIT is enabled per launch with a debugger-attach tool (StikDebug or
similar).

---

## 1. The stack

```
┌──────────────────────────────────────────────────────────────┐
│  WiniOS app (SwiftUI)                                        │
│  Bottles · Programs · Import .exe · Settings · JIT status     │
├──────────────────────────────────────────────────────────────┤
│  Host bridge (C, App/Runtime)                                │
│  JIT detection & executable memory · launch · logging        │
├──────────────────────────────────────────────────────────────┤
│  Wine                                                        │
│   PE side (Windows DLLs: kernel32, user32, d3d…)  ← llvm-mingw│
│   Unix side (ntdll.so, win32u.so, drivers)        ← iOS dylibs│
│   wineserver  → runs as a thread inside the app, not a process│
├───────────────┬──────────────────────┬───────────────────────┤
│ Translator    │ Display / input      │ Graphics / audio      │
│ x64 → ARM64EC │ new UIKit+Metal      │ DXVK → Vulkan →       │
│  emulator DLL │ Wine driver, touch → │ MoltenVK → Metal      │
│ x86 → WoW64   │ mouse, HW keyboard/  │ CoreAudio driver      │
│  emulator DLL │ mouse, controllers   │                       │
└───────────────┴──────────────────────┴───────────────────────┘
                         iOS (XNU, 16 KB pages, Metal)
```

### 1.1 App shell (Swift) — *started*
- **Bottles**: an isolated Wine prefix (its own `C:` drive and registry), as in CrossOver.
  Stored at `Application Support/Bottles/<uuid>/{bottle.json, prefix/drive_c/…}`.
- **Programs**: `.exe` files imported via the Files picker. Each is inspected (PE header)
  to show architecture (x86 / x64 / ARM64), windowed vs console, and .NET.
- **JIT status**: reads the process's code-signing flags (`CS_DEBUGGED`) and offers a
  manual self-test that generates and runs a tiny ARM64 function.
- Later: installers, component recipes (VC++ runtimes, .NET, fonts), per-bottle settings,
  logs, shortcuts, controller mapping.

### 1.2 Host bridge (C) — *started*
`App/Runtime/winios_runtime.{h,c}`. The single C API the Swift app calls into: JIT
probes now, later `wi_runtime_launch()` which boots Wine for a bottle and runs an exe.

### 1.3 Wine
Wine is split into two halves, and both need work for iOS:

| Half | What it is | How we build it |
|---|---|---|
| PE side | Windows-format DLLs (kernel32, user32, gdi32, d3d…) | `llvm-mingw`, targets `aarch64` + `arm64ec` (+ `i386` for 32-bit) |
| Unix side | `ntdll.so`, `win32u.so`, drivers — talk to the host OS | Apple clang for `arm64-apple-ios27`, shipped as signed dylibs in `Frameworks/` |

Main iOS changes:
- **wineserver in-process.** iOS forbids `fork`/`exec`/`posix_spawn`. wineserver runs as a
  thread and the Wine↔server pipe becomes an in-process socket pair.
- **One Windows process at a time (initially).** Wine assumes each Windows process is a
  separate Unix process. Phase 1 supports a single Windows process per launch; child
  processes (installers, launchers) are a later, hard milestone.
- **macOS → iOS port of the Darwin code paths** (Wine already builds for macOS; AppKit
  pieces are replaced).

### 1.4 Translator (x86 → ARM64)
Modern Wine on ARM64 can load the CPU emulator as a **Windows DLL**:
- **x64 apps** → ARM64EC mode, with an emulator DLL (FEX's `libarm64ecfex.dll`).
- **32-bit x86 apps** → WoW64 mode, with an emulator DLL (Box64's `wowbox64.dll` or FEX's).

This is the Hangover project's approach on ARM64 Linux. The big win: the emulator only
talks to Windows APIs (provided by Wine), so the Linux-specific parts don't need
porting. Which emulator is chosen comes out of the M1 spike (see §2: page size, interpreter).

### 1.5 Display & input — new code
Wine's Mac driver (`winemac.drv`) is AppKit-based and can't be used. We write a
UIKit/Metal driver (`wineuikit.drv`):
- Start with **virtual-desktop mode**: the whole Windows desktop renders into one
  `CAMetalLayer` view. Simpler than mapping each Win32 window to a UIKit view.
- Touch → mouse (tap = click, long-press = right-click, two-finger drag = scroll,
  trackpad-style relative mode), on-screen keyboard, `GCKeyboard`/`GCMouse` for hardware,
  `GCController` → XInput.

### 1.6 Graphics & audio
- D3D 9/10/11 → **DXVK** → Vulkan → **MoltenVK** → Metal. (iOS has no desktop OpenGL, so
  wined3d's GL path is out.)
- D3D12 (vkd3d-proton) later; MoltenVK gaps make it uncertain.
- GDI/2D: handled by Wine itself, blitted to the Metal layer.
- Audio: Wine's CoreAudio driver, adapted to iOS `AVAudioSession`.

---

## 2. iOS constraints (where the risk is)

| Constraint | Why it matters | Plan | Risk |
|---|---|---|---|
| **No executable memory without a debugger** | Not just for JIT: Wine maps every Windows DLL/EXE into memory and executes it — that's unsigned code. Even native ARM64 Windows apps need it. | Require JIT enabler at every launch. **Confirmed on iPhone 18 Pro / iOS 27.0.1:** the app can't make pages executable even under a debugger; code the *debugger* writes does run (see docs/spikes/M0-jit-results.md). | **High** — feasible but slow until a faster write path (mirror mapping) is found. |
| **Newer chips with TXM** | On some recent devices a debugger alone isn't enough; the JIT enabler must help map pages. | Follow the JIT-enabler tool's protocol; test on your device. | **High** |
| **16 KB pages** | Windows assumes 4 KB pages. FEX requires 4 KB pages; Box64 has 16 KB support. | Emulate 4 KB protections in software where needed; pick translator in M1. | High |
| **Low 4 GB reserved** | iOS apps get a 4 GB `__PAGEZERO`. 32-bit Windows code must live below 4 GB. | Spike in M1; may need address remapping in the WoW64 emulator, or x86-32 is dropped at first. | High (32-bit only) |
| **No fork/exec** | wineserver, child processes, installers. | wineserver as a thread; single process first. | Medium (big effort, known path) |
| **Only signed dylibs can be `dlopen`ed** | Wine's Unix side. | Ship as signed dylibs in the bundle; Sideloadly re-signs them. | Low |
| **Memory limits** | Wine + translator + app easily exceed defaults. | `increased-memory-limit` + `extended-virtual-addressing` entitlements. | Medium — depends on the Apple ID Sideloadly signs with; a paid developer account is the safe choice. |
| **7-day re-signing (free Apple ID)** | App stops launching. | Sideloadly auto-refresh or paid account. | Low |

## 3. Licences
Wine (LGPL-2.1 — keep it as separate dylibs/DLLs, publish our changes), Box64 (MIT),
FEX (MIT), DXVK (zlib), MoltenVK (Apache-2.0), llvm-mingw (Apache-2.0 + LLVM exception).
All compatible with a free sideloaded app. Our own code: pick a licence before publishing.

## 4. Repo layout
```
project.yml            XcodeGen spec → WiniOS.xcodeproj (generated, not committed)
App/
  WiniOSApp.swift      app entry
  Models/              Bottle, BottleStore, PEInfo
  Views/               SwiftUI screens
  Runtime/             C host bridge (JIT, launch)
  Resources/           Info.plist, entitlements
scripts/
  package-ipa.sh       build unsigned .ipa for Sideloadly
  bootstrap.sh         (M1) fetch Wine / Box64 / FEX / llvm-mingw into vendor/
  build-*.sh           (M1–M2) cross-compile each component for iOS
docs/                  this file, ROADMAP.md, SIDELOADING.md
vendor/                third-party sources (git-ignored)
```
