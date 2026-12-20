# M3: first device results (2026-12-20, iPhone 18 Pro, iOS 27.0.1)

Part 1 of `device-test-plan.md`, run from the Mac. Every step passed. Logs: `build/step*.wine.log`,
`build/wingui-*.wine.log`, `build/hello-gui*.wine.log` (not in git); pictures in this folder.

| Step | Run | Result |
|---|---|---|
| 1 | ARM64 hello, signed code, lldb attached | pass. 19 images / 12.9 MB signed code loaded in 46 ms; modules mapped at 0x70_0055_0000 and up; exit at 0.98 s (of which 0.64 s is waiting for lldb) |
| 2 A2 | same with `WINIOS_SIGNED=0` (priming path) | pass, exit at 1.43 s: signed code saves about 0.45 s of priming |
| 2 | x64 hello, dynarec | pass, exit at 0.94 s (M2: 1.4 to 1.6 s). box64ec.dll code comes from signed pages |
| 3 B | ARM64 hello, **no debugger** | pass, 33 ms from launcher start to exit |
| 3 C | x64 hello, **no debugger**, Box64 interpreter | pass, 44 ms. box64ec needs no executable memory with `BOX64_DYNAREC=0` |
| 4 | fonts | pass. 304 CoreText descriptors, 104 files, 0 unreadable, 255 faces added in 42 ms; 140 families; CJK linking Han/Kana/Hangul yes |
| 5a | wingui ARM64 and x64, lldb attached | pass after a fix (below). Tap, right tap, key, button, close all reach the program. First present 0.24 to 1.0 s after the driver starts |
| 5b | hello-gui-x86_64 MessageBox | pass by Enter key and by tap on OK at 204,423 |
| 5c | wingui ARM64 (64k) and x64 with **no debugger** | pass. x64 interpreted: 50 paints / 48 timer ticks in 12 s, same rate as native |

Facts that were assumptions before this run:

- `vm_remap` of signed code from a dylib in the app bundle (not the main binary) works at
  0x70_0000_0000 and above, with and without a debugger.
- The desktop is 402 x 778 on this phone (not 780); the planned tap coordinates still hit.
- iOS system fonts are readable from the sandbox.
- A missed attach is visible in the `mode:` line; none happened in 12 runs.

Bug found and fixed: the first GUI run showed the window frame with an empty client area and no
input. `imm32` delay-loads `ole32.dll` (`CoRegisterInitializeSpy`) when the first window is
activated; ole32 was not in the bundle (only its placeholder in system32), so the main thread
died in the stub handler and the process stayed alive without it. `stage-wine-runtime.sh` now
stages ole32, combase, rpcrt4 and coml2 with the GUI set (23 signed images, 14.3 MB).

Still open from these runs:

- A thread that dies from an unimplemented-function exception leaves the process running
  (no exit, no message on screen).
- `advapi32` forwards `SystemFunction036` to `cryptbase.dll`, which is not staged.
- lldb priming of the 32 MB code cache costs 2.1 to 2.4 s at every GUI launch.
- Part 2 (StikDebug from inside the app, priming speed, a real finger) is not run yet.
