# WiniOS — Roadmap

Ordered so the riskiest unknowns are answered first. **M1 is a go/no-go gate:** if
executable memory or the translator can't work on iOS 27, we learn that before writing
the Wine port. Time ranges are rough guesses for one focused developer.

## M0 — Device foundation  *(in progress)*
Goal: an app on your device that tells us what iOS 27 allows.
- [x] XcodeGen project, iOS 27 target, entitlements
- [x] Bottles: create / delete, prefix skeleton on disk
- [x] Import `.exe`, read PE header (x86 / x64 / ARM64, GUI / console, .NET)
- [x] JIT detection (`CS_DEBUGGED`) + manual JIT self-test
- [x] SwiftUI screens: bottle list, bottle detail, new bottle, JIT status
- [x] `scripts/package-ipa.sh` → unsigned IPA
- [x] **On device:** installed on iPhone 18 Pro / iOS 27.0.1, debugger attached, self-tests run

**Result** ([spikes/M0-jit-results.md](spikes/M0-jit-results.md)): the classic JIT method is blocked even with a
debugger attached. **Debugger-written code does run.** JIT is possible, but code has to be
written through the debugger (5 MB/s, ~25 ms per write over USB).

## M1 — Feasibility spikes  *(go / no-go)*: done, see [spikes/M1-results.md](spikes/M1-results.md)

**Go for 64-bit apps.** Executable code also works at app-chosen addresses (e.g. image base 0x140000000) when
the page is made r-x *before* the debugger primes it. Fast JIT works (debugger-primed region + RW alias, 0.16 µs per rewrite);
~6 GB usable RAM; 64 GB reservations; in-process server IPC works. 32-bit x86 postponed (no memory below
4 GB). 4 KB page protections must be emulated.

Small throwaway experiments inside the app, each answering one question:
0. **Mirror mapping (top priority after M0):** can the app write debugger-allocated
   executable pages through a second RW mapping? Decides how fast JIT can be.
1. **Executable memory at scale** — map a few MB of code, change protections
   repeatedly, run it. (Wine + translators need this constantly.)
2. **Page size & low memory** — can we reserve big ranges, what's below 4 GB,
   how do 4 KB-granular protection requests behave on 16 KB pages?
3. **Translator core** — build Box64's (and/or FEX's) core for iOS, translate and run
   a small x86-64 function on device, measure speed vs the interpreter.
4. **In-process server** — a thread + socketpair + fd passing, the way wineserver will
   run.

Exit: written results in `docs/spikes/`, translator chosen, 32-bit x86 in or out
for v1. *(2–4 weeks)*

## M2 — Wine boots, headless  ✅ *done 2026-12-20 (debugger attached)*: ARM64, ARM64EC and **x64 (Box64 interpreter + JIT)** `hello.exe` print on the iPhone, from the prebuilt prefix template
Groundwork done (details in `docs/m2/`):
- [x] llvm-mingw 20261215 pinned; builds x64 / ARM64 / ARM64EC `.exe`s (`toolchain.md`)
- [x] Wine 12.0-rc3 pinned; Mac host tools built; iOS cross-configure works, 15/22 ntdll unix files compile (`wine-port-map.md`)
- [x] Translator chosen: **Box64 `box64ec.dll`** (ARM64EC x86-64 emulator), FEX as fallback; builds unpatched (`translator-port.md`)
- [x] `wi_jit` runtime: StikDebug-compatible protocol, tested on device via Mac lldb (`jit-protocol.md`)

New risks found:
- **x18**: Windows ARM64 code keeps the TEB in x18; Apple reserves it and iOS lacks the API macOS uses to preserve it. Needs a device test (does iOS clobber x18 on context switch / signals?).
- **KUSER_SHARED_DATA at 0x7ffe0000** (below 4 GB, unmappable on iOS): Wine's own uses can be patched; x64 app code reading it must be redirected by the emulator.
- Pages touched while RW can never become executable; map fresh, then prime, then fill via alias.

Critical path, riskiest first:
1. ~~x18 device test~~ **done:** iOS zeroes x18 on every kernel entry; replacement TEB pointer via `TPIDRRO_EL0`+TSD slot is reliable (2.4 B reads, 0 errors). Patch `NtCurrentTeb` in Wine + box64ec builds. Native ARM64 Windows apps unsupported; x64 apps fine. ([spikes/M2-x18-results.md](spikes/M2-x18-results.md))
2. **Real StikDebug run** on the phone (needs you: install + pair StikDebug), measure priming speed.
3. ~~Wine unix side compiles + links for iOS~~ **done:** 24 unix modules link as iOS dylibs, 593 PE DLLs build; `ntdll.so` dlopens on device; TEB via TSD slot 6 (x18 refs 1373→1). (`m2/wine-ios-build.md`)
4. In-process wineserver: **passes on device** (no task-port send; iOS task ports are immovable); merged as `winios/m2-merge`. Process creation returns NOT_SUPPORTED. Pre-built prefix still to do. (`m2/inproc-server.md`)
5. Hook `wi_jit` into ntdll `virtual.c` (`mprotect_exec` / `map_image_into_view`); move KUSER_SHARED_DATA. *(1–2 wks)*
6. **ARM64 `hello.exe` prints on the iPhone**: ✅ *first success 2026-12-20* ("hello from aarch64", Wine in-app, debugger attached) with two local fixes; clean pass needs: KUSER address 0x70_7FFE_0000, image bases iOS can map, 4 KB-section images (code+IAT in one 16 KB page). (`m2/first-device-run.md`)
7. box64ec: ~~RW/RX split, 16 KB pages, no x18~~ **done** on Box64 main (patches 0001–0004, host-tested); needs Wine exports `__wine_winios_jit_alloc/free/host_page_size` → **x64 `hello.exe`**. (`m2/box64ec-port.md`)

## M3 — Windows on screen  *(on device 2026-12-20: Part 1 passed, `m3/device-results.md`; Part 2 = StikDebug in-app pending)*
Done on the Mac: `wineuikit.drv` virtual-desktop driver with in-process desktop, touch → mouse, keys;
static FreeType + bundled fonts + Windows font substitutes; signed DLL code (Wine's PE code as signed
pages, no debugger needed) with a no-JIT interpreter mode; in-app diagnostics + StikDebug button.

On the device 2026-12-20/21: Notepad++ 8.9.9.1, PuTTY (telnet connection) and SumatraPDF, all
x64, run with JIT and with no debugger (`apps/`); bottles with import and run; native-resolution
desktop at 200 % Windows scaling; on-screen keyboard with a Windows key bar; `D:` = the app's
folder in Files. Left for the exit criterion: a person using it by hand (touch, keyboard, Files
import), StikDebug from inside the app, clipboard bridge, file pickers.

Original plan:
- `wineuikit.drv`: virtual desktop in a `CAMetalLayer`, GDI blits.
- Touch → mouse, on-screen keyboard, hardware keyboard / mouse / trackpad.
- Clipboard, fonts, file pickers bridged to iOS.

Exit: Notepad-class and simple 2D Win32 apps are usable. *(1–2 months)*

## M4 — Games & media
- MoltenVK + DXVK (D3D9/10/11).
- CoreAudio driver on `AVAudioSession`.
- Game controllers → XInput / DirectInput.

Exit: a simple D3D9/D3D11 game runs with sound. *(1–3 months)*

## M5 — CrossOver-style product
- Child processes / multiple Windows processes (needed by installers and launchers).
- Run `.msi` / setup `.exe` installers; auto-detect installed programs and shortcuts.
- Component recipes (VC++ runtimes, .NET, DirectX extras, core fonts) — like CrossTie / winetricks.
- Per-bottle settings: Windows version, DXVK on/off, resolution, input mode, env vars.
- Logs, crash reports, compatibility notes.

## M6 — Performance & polish
- Translator tuning, code-cache persistence across launches.
- Memory pressure handling, backgrounding and state restore.
- Battery / thermal behaviour, iPad Stage Manager & external displays.

## Decisions on record
| Decision | Choice | Why |
|---|---|---|
| Approach | Wine + translator (not a VM) | CrossOver-like speed and UX |
| Min iOS | 27.0 | Your target |
| Install | Sideloadly, unsigned IPA | Your choice; Sideloadly signs |
| Translation design | Emulator as Windows DLL (ARM64EC / WoW64) | Avoids porting Linux-only loader code |
| Display | Virtual desktop first | Much simpler than per-window UIKit mapping |
| D3D | DXVK on MoltenVK | No desktop OpenGL on iOS |
