# M4 on the phone: results

iPhone 18 Pro, iOS 27.0.1. Each workstream was first tested on its own Wine build, then all three
together on the merged `winios/apps` (patches `patches/wine/apps/0011` to `0021`). The app was
built from a clean tree with only the finished workstreams' files (Audio and WoW64 were still
being written in the shared tree).

## .NET (DotNet-Mono, `docs/m4/dotnet.md`), 2026-12-21

| Test | Mode | Result |
|---|---|---|
| `dnhello-x64.exe`, bottle made before .NET existed | JIT | `[dotnet] ok`; the launch added the link to Mono and the .NET registry keys; 5.1 s |
| `dnhello-anycpu.exe`, same bottle | no JIT | `[dotnet] ok`, 64-bit process, 2.3 s |
| `dnhello-anycpu.exe`, new bottle | JIT | `[dotnet] ok`, 6.6 s |
| `dnforms-anycpu.exe` (Windows Forms) | no JIT | window shown, button clicked by the program, closed, `[winforms] ok` |
| `dnhello-x86.exe`, `dnhello-anycpu32.exe` | - | refused: "32-bit .NET program (built for x86 only)" / "set to prefer 32-bit" |
| AnyCPU console on the merged build | no JIT | `[dotnet] ok` |

Notes: .NET programs start faster without JIT than with it here (2.3 s against 5 to 6.6 s): Mono
writes fresh x86 code, which the dynarec translates again. Windows Forms comes up at 96 DPI, so
its text is small on the phone (the program is not DPI-aware).

## Graphics (Graphics-Vulkan, `docs/m4/graphics.md`), 2026-12-21

All without JIT unless noted; Wine's Direct3D on Vulkan, MoltenVK 1.4.2, Metal.

| Test | Result |
|---|---|
| `vkinfo-aarch64` (no window at all) | first build: hung at start (desktop thread, a once-guard deadlock in win32u's Vulkan setup); fixed (`0019`): `ok, Apple A20 Pro GPU, Vulkan 1.4.357, 126 device extensions` |
| `vktri-aarch64` | `ok, 600 frames, 120.0 fps`; read-back checksum changes every frame, mean colour differs from the background |
| `vktri-aarch64`, Vulkan before any window | `ok, 300 frames, 120.0 fps` |
| `d3d11tri-aarch64` | feature level 11_0, `ok, 119.2 fps` (merged build: 121.1 fps, also with the device made before any window) |
| `d3d9tri-aarch64` | vertex/pixel shader 3.0, `ok, 119.7 fps` |
| `d3d11tri-x86_64` with JIT / interpreter | `ok`, 119.2 / 120.5 fps; identical checksum 0x69db30d2 at frame 240 in both modes |

The adapter is reported as "Apple A20 Pro GPU" after `0021`. A window over the game (a dialog or
menu) hides the game's layer while they overlap (known, `graphics.md`).

## Input (Input-System, `docs/m4/input.md`), 2026-12-21

`tests/pe-input/inputcheck-x86_64.exe` driven by `-input-script`, profile "WASD + mouse".

| Step | Program received |
|---|---|
| Joystick at 0, 45, 90 ... 315 degrees, release | W; W+D; D; D+S; S; S+A; A; A+W; all up, each with its key-up |
| W held by the keyboard and by the stick | one down, one up only after both let go |
| J held, then focus lost | key repeats (rep 1), one key-up at focus loss, nothing at the later J up |
| Mouse captured by the user, then by the program (ClipCursor + hidden cursor) | raw deltas 40,-10 and 30,5 / -30,-5 |
| X1 button, wheel, horizontal wheel | raw buttons 0040/0080, wheel -120, hwheel 120 |
| Virtual controller: connect, A, left stick, right trigger, disconnect | XInput connect, buttons 1000, lx -32768, rt 255, rumble 40000/20000, disconnect |
| PC keyboard: Shift + A | Shift down, A down, `char 0041`, ups |
| No JIT | diagonal, controller right stick, wheel all arrive |

Host tests: input 657 of 657, app-flow 326. Real fingers, Bluetooth keyboard, mouse and
controller: not tested yet (needs the owner; checklist in `input.md`).

## Sound (Audio-Driver, `docs/m4/audio.md`), 2026-12-21

`winecoreaudio.drv` ported to iOS (RemoteIO, AVAudioSession, own mixer). Each test plays 440 Hz
for 2 s; the level is measured where the samples are handed to iOS.

| Test | Mode | Output measured |
|---|---|---|
| WASAPI (`wasapi-aarch64`) | no JIT | 96000 frames in 2.00 s, peak -18.1 dBFS, ~440 Hz, 0 underruns, IO buffer 256 frames (5.3 ms), output latency 12.3 ms |
| waveOut | no JIT | 44.1 kHz resampled to 48 kHz, peak -6.0 dBFS, ~440 Hz, 0 underruns |
| DirectSound | no JIT | peak -12.0 dBFS, ~440 Hz, 0 underruns |
| XAudio2 | no JIT | first: failed to load (Media Foundation DLLs not staged; 6 added to `audio.txt`); then peak -6.0 dBFS, ~440 Hz, 0 underruns |
| WASAPI, XAudio2 x64 | JIT | ok, same levels (WASAPI: 3 late events, max gap 53.9 ms, no underrun) |
| DirectSound x64 | no JIT (interpreter) | ok, peak -12.0 dBFS, 0 underruns |
| WASAPI with a simulated interruption | no JIT | "session interrupted", streams keep running in silence, "output back after a gap of 0.71 s", program ok |

Route: the phone's speaker. Not tested yet: real calls/Siri, headphones, Bluetooth output (needs the owner).

## Everything merged (`winios/apps` = patches 0011 to 0025), 2026-12-21 19:30

XAudio2 ARM64, WASAPI x64 with JIT, Direct3D 11 x64 without JIT (device before any window, 121 fps),
vkinfo, .NET AnyCPU without JIT, scripted input (7 of 7 events), Notepad++ with and without JIT,
crash test: all pass.

## 32-bit programs (WoW64-32bit, `docs/m4/wow64.md`), 2026-12-21

Experimental, on its own branch (`winios/wow64` = `winios/apps` + `patches/wine/wow64`; Box64
`patches/box64-wow64`); the app still refuses 32-bit programs. `tests/pe-hello32/hello32.exe`,
started through `-wine-hello -wine-app=hello32` with `WINE_WOW64_WINDOW=7000000000`, no JIT.

| Try | Result |
|---|---|
| 1 | `failed to map the shared user data: c0000018` (the window blocked the KUSER page) |
| 2 | image mapped in the window at 0x7000400000; then an allocation at 0x110000, assert in `build_wow64_parameters` (iOS marked guest allocations as native code) |
| 3 | `could not load wow64.dll`: not staged (staging gap; wow64.dll and wow64win.dll added by hand as signed code) |
| 4 | **`hello32: PASS (0 failed)`**: 32-bit x86 process, image at 0x00400000 (real 0x7000400000), stack, TEB, PEB below 4 GB in guest terms, VirtualAlloc, a second thread, file round trip; Box64's 32-bit interpreter (`wowbox64`, guest base 0x7000000000); 0.12 s |

Open from run 4: the program reads `NtMajorVersion=0` from KUSER_SHARED_DATA (the guest sees an
empty page, not Wine's), and two allocations still try below 4 GB first
(`map_fixed_area out of memory for 0x4c0000-0x750000`, `try_map_free_area ... 0x110000-0x3a0000`)
before succeeding elsewhere. Next for 32-bit (estimate from `wow64.md`): window messages and GUI
structures in `wow64win` (about 2 weeks), then the dynarec for 32-bit code.

## First game: Crispy Doom 7.2 x64 with Freedoom (2026-12-21)

`scripts/prepare-doom.sh` (official win64 build, GPL; Freedoom data, BSD), bottle `games`,
`-run-screen=fit-landscape` (2250 x 960), SDL2 renderer on Direct3D through wined3d → Vulkan →
MoltenVK → Metal; sound through SDL on WASAPI; keys through the input hub.

| Step | Found | Fixed by |
|---|---|---|
| Timed demo, CSMT on | after ~300 frames `wined3d_cs_execute_next Invalid opcode ...`, presents stop, game thread spins | Graphics-Vulkan: `ReadAcquire`/`WriteRelease` compiled without barriers for ARM64EC (llvm-mingw defines `__x86_64__` there), so the x64 program's Direct3D command queue raced. Patch `0026` (affects every x64 program: heap, locks, win32u too). Two timed demos and 60 s more with CSMT on: no error |
| Device screenshot while "120 fps" was logged | **screen black: no Metal frame had ever reached the display**, in any earlier test (read-back proved rendering, not display) | Main session, `App/Runtime/wi_vulkan.m`: MoltenVK sets the layer's device, pixel format and drawable size on Wine threads, which have no run loop, so Core Animation never committed them; each setter and each `nextDrawable` now commits (`[CATransaction flush]`). Debug: `WINIOS_VK_TINT=1` paints the layer container red and each layer blue |
| Playing MAP01 | the level on screen at 30 fps presentation; scripted keys walk, turn and fire (ammo 50 → 48) | |
| Timed demo without JIT | 16.9 fps (interpreter; the game ticks at 35) | |
| Ready-made touch controls (built-in profile `doom`, picked by program name) | on screen with nothing set up; Fire ×3: ammo 50 → 47; joystick walks and turns | |

Timed-demo numbers before the display fix (112.6 and 112.9 fps with JIT, 325 fps with SDL's
software renderer) were not limited by the display and are not comparable. With frames shown,
Doom presents at 30 fps on the 60 Hz path; frame pacing is open (`docs/IDEAS.md`).
The barrier fix costs 2 % on the x64 benchmark with JIT (heap and lock tests 94 to 96 %).

## Regression on the merged build

Crash tests (null and SEH, x64 and ARM64, no JIT) as before; Notepad++ x64 without JIT (first
window 0.46 s, typing through the input hub) and with JIT (1.53 s); `rtcheck` 20 of 20.

## Phone test queue of the 2026-12-21/22 night build, 2026-12-22

Box64 with 22 patches ("new") against `0001-0010` ("old"), Wine `ab1322f`. JIT = Mac lldb. Raw logs:
`build/q1222` (not in git).

| Test | Result |
|---|---|
| Hello x64, Notepad++ x64 (first window 0.37 s no JIT, 1.06 s JIT), crash null/seh (no JIT), WASAPI x64 (JIT) | pass |
| .NET AnyCPU | pass in both modes; JIT 6.9 to 7.3 s, old build 6.4 s (one run) |
| Scripted input (stick diagonals, keys, raw mouse, wheel, XInput) | pass |
| `perf-x86_64` | 0 mismatches in 4 runs; geometric mean of native: JIT 46 -> 53 %, no JIT 7 -> 8 %; `ntqpc` 13 -> 68 %, `sort_qsort` 10 -> 15 %, `libm` 24 -> 33 % |
| `calltest`, `tls` (certificates) | pass in both modes |
| Doom timedemo, no JIT, `-noblit` | old 21.4 / 23.8 fps, new 37.2 to 43.0 fps: 1.7 to 2x |
| Doom timedemo, no JIT, drawing, 3 drawables | 30.6 fps (16.9 before) |
| Doom timedemo, JIT, `-noblit` | 942 to 951 fps new, 961 old: no gain; `SAFEFLAGS` 0 or 1 makes no difference |
| Threaded dispatch off | Doom 33.0 to 35.1 fps against 37.2 to 40.1 with it: keep it on |
| Frame pacing | 2 drawables: 30 fps, 33 ms blocked per frame. 3 drawables: 35 fps (the game's rate), 0 ms blocked, latency 33 -> 25 ms; `d3d9tri` 30 -> 62 fps. **3 is now the default** (`wi_vulkan.m`) |
| HTTPS | first `0x80090305`: `schannel.dll` was in no DLL set. Added: WinHTTP, WinINet, schannel pass, TLS 1.2 (both modes) and 1.3 (JIT). GnuTLS is now built in by default when present |
| `exceptions` | all ok up to `suspend_context`: null read without JIT, and with the debugger detached; with JIT and lldb attached lldb stops at box64ec's `brk #0xcafe`. `tcp_owner` fails as expected (no nsiproxy) |
| `atomics`, no JIT | cs, cs-spin, srw, condvar, waitonaddr, cmpxchg16b, slist pass. `initonce` faults at offset 12 (`ldapr` crossing 16). lock16/32/64 lose updates at misaligned offsets **inside** 16 bytes, unlike on the Mac; the old build does too |
| `atomics`, JIT | cs, srw pass; same `initonce` fault; lock32/64 lose far fewer (1 to 119 of 80000); others not run |
| `probe-aarch64` | the chip itself is exact at every offset inside 16 bytes; Wine reports LSE, LSE2 and LRCPC as missing, the probable cause of the lost updates (being checked) |

Measuring notes:
- A timedemo that draws is limited by the display: use `-noblit` for CPU speed.
- The phone throttles after about 10 minutes of tests: native `memcpy_1M` fell from 70 to 46 GB/s.
  Compare builds back to back and use that row as the heat check.
- Runs without any `-wine...` argument need `PASS_SIGNALS=1`, or lldb stops at SIGUSR2.
- Tests that fault thousands of times crawl under lldb (about 28 ms per fault): use `-wine-jit=detach`.

### Follow-up the same day: misaligned `lock` operations and CPU features (Wine 0042, 0043; Box64 0034)

On iOS nothing filled in the CPU part of the user shared data, so every ARM64 feature read as missing
and Box64 used a fallback that loses updates (`docs/m5/misaligned-atomics.md` section 10).

| Test | Result |
|---|---|
| `probe-aarch64 features` | LSE, LSE2, LRCPC, CRYPTO, CRC32 all 1 (LSE, LSE2, LRCPC were 0) |
| `atomics-x86_64 here` (all cases in one process) | **328 of 328**, with JIT and without |
| Regression: `perf-x86_64` both modes, `calltest` both, .NET both, Notepad++ both, Doom, HTTPS | pass; 0 mismatches, same speed; .NET with JIT 5.1 s (one run) |

### Suspending threads (Box64 0040, 0041; `docs/m5/suspend-context.md`)

| Test | Result |
|---|---|
| `suspend_context`, `suspend_state`, `suspend_set`, no JIT | pass: 10000 samples with 0 bad Rsp, 7500 with 0 wrong, 200 of 200 (crashed before) |
| the same with JIT, lldb attached (`EXC_ROUNDS=1500` for the first two) | pass, no `EXC_BREAKPOINT` (lldb stopped at `brk #0xcafe` before). About 9 to 25 ms per suspend, because each is a signal that goes through lldb |
| All of `exceptions`, no JIT | only `tcp_owner` fails (needs nsiproxy) |
| Regression: `perf-x86_64`, `calltest`, `atomics` (328), .NET, Notepad++ in both modes, Doom | pass, 0 mismatches; geometric mean 96 % with JIT at native `memcpy_1M` 96 % (heat), `vm_indirect` 90 % |

.NET with JIT varies between 5.1 and 7.3 s from run to run: no difference between builds can be read from
single runs. 
**With StikDebug 3.4.0 and no Mac debugger** (owner at the phone, 2026-12-22): attached 5.4 s after the
link was opened; `suspend_context` with `EXC_ROUNDS=1500`: 1500 samples, 0 bad Rsp, 12.2 s, clean exit.
StikDebug prepared the 8 MB code cache in 0.017 s (0.22 to 0.38 s with lldb over USB). Suspends cost about
8 ms each here too. `suspend_state` and `suspend_set` were not run with StikDebug.

### Doom with StikDebug and touch; crosshair (2026-12-22)

| Test | Result |
|---|---|
| Doom, StikDebug only, owner playing by touch, 72 s | steady 35 fps, frame interval mean 28.6 max about 30 ms, code cache prepared in 0.014 s, no growth needed (4.1 of 8 MB). Stick, Fire, Strafe logged; Use not pressed |
| Crosshair in Doom (`-crosshair`, lldb) | drawn at the middle of the 3D view (screenshot), 35 fps with 0 ms drawable wait as without it |

The crosshair is an app layer over the picture: the middle of the largest Vulkan surface, else of the desktop,
plus a height per program (Doom starts 8 % up because of its status bar). Not tested on the phone: the menu
entry and the height buttons (need fingers), remembering it between runs, a game in a window.

### steamcmd, memory, and two slot faults (2026-12-22, afternoon)

steamcmd results and the memory table: `docs/m5/steamcmd.md` section 9. The Mac tests found two faults
when several processes start and end at the same time:

| Fault | Seen as | Cause | Fix |
|---|---|---|---|
| A new process crashes while starting (Mac: 3 of 11 stress runs) | `NtCurrentTeb()` is NULL in `init_first_thread` | Closing `winevulkan.so` ran `win32u.so`'s cleanup as well (`dlsym` also looks in linked libraries), so a pthread key was deleted twice; the second time it already belonged to another process | `patches/wine/mp/0022` |
| Cleanup of the wrong process (Mac, `tests/mp0` burst: 5 of 8 runs) | crash in `virtual_mp_teardown` | A freed slot kept its old load address, and the next `ntdll.so` was loaded there. That was in the test launcher; the app had the same fault in a much shorter window, never seen to happen | `mp0_launch.c`, `wi_slots.c` |

After both fixes. Mac: stress 20 of 20, burst 20 of 20, mp0 16 of 16, mp-app 56 of 56. Phone, build with
6 slots, JIT and no JIT: stress 2 of 2, multiproc 37 of 37, orphan 3 of 3; steamcmd download with JIT.
