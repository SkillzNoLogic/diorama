# M3: device test plan

Everything in M3 (display driver, fonts, signed code, the integrated app) is built and
tested on the Mac only. This is the one ordered list of runs for when the phone is back.
Written 2026-12-20 by App-Integrator; sources: `display-driver.md` §9, `fonts.md` §9,
`signed-dlls.md` §8, `docs/m2/jit-protocol.md` §6.

Part 1 needs the phone plugged in and unlocked, nobody touching it. Part 2 needs somebody
at the phone (StikDebug has to be confirmed by hand). Stop at the first failing step: each
one is the base of the next.

## 0. Setup

```sh
cd /Users/aarav/winios
U=00008160-001529522180000A; B=dev.winios.app.46656N78RW
scripts/stage-all.sh --x64                 # only if Wine, the template or a test program changed
scripts/device-build.sh $U 46656N78RW      # build/DeviceData is already built from this tree
J() { scripts/device-jit-test.sh $U $B "$@"; }      # Mac lldb attaches = JIT
N() { WAIT=${WAIT:-60} scripts/device-jit-test.sh $U $B --no-debugger "$@"; }   # nothing attaches
```

Logs land in `build/selftest.txt` and `build/wine.log`. `device-jit-test.sh` now prints the
launch mode after the log, and a `WARNING` when a run that was meant to have JIT started
without it. That matters more than before: a launch without a debugger no longer fails, it
runs in the no-JIT mode, so **read the `mode:` line of every run**. lldb still misses the
attach about one time in ten; run again.

| Mode line in `wine.log` | Meaning |
|---|---|
| `mode: jit attached (8 MB code cache for the Box64 dynarec; native code is primed on demand)` | debugger attached, dynarec on |
| `mode: no-jit signed-only (no debugger attached; requested jit mode N ignored)` | no debugger: signed code only, `BOX64_DYNAREC=0` |

## Part 1: from the Mac, unattended

### 1. Signed code with the debugger attached (signed test A)

First run of the new ntdll code (`virtual.c` signed mapping has never executed anywhere).

```sh
J -wine-hello -wine-fresh -wine-jit-mb=8 -wine-exe=hello-aarch64-64k.exe
```

| Expect in `build/wine.log` | |
|---|---|
| `mode: jit attached (8 MB code cache …` | |
| `signed: 19 images, … KB of code in 1 dylib(s) loaded in … ms` | note the ms |
| `hooks: installed (version 3, signed code for 19 images)` | |
| `ntdll[…]: host hooks v3: jit_alloc yes, jit_available yes, exec limit 0x1000000000, signed code yes` | |
| `ntdll[…]: signed code: … at 0x7…, N range(s), … bytes (total … KB)` | one per module: ntdll.dll, kernel32.dll, kernelbase.dll, ucrtbase.dll, hello.exe. Addresses at or above `0x70_0000_0000` |
| `hello from aarch64` then `exit() called: the Windows process ended` | note the time stamp of the exit line |

`build/lldb.log` should show the `prepare` of the 8 MB code cache and none for these
modules (their code is not primed any more). Failure signatures: `signed code:
mapping … failed` or `vm_remap … failed` (the kernel refuses to remap a dylib's `__TEXT`
there); a crash at the first instruction of ntdll.dll (the remapped pages are not
executable); `refused to make signed code at … writable` (something patches code);
`__wine_winios_set_host_hooks returned -1` (stale `ntdll.so` in the bundle: rerun step 0).

### 2. The same without signed code (A2), then x86-64 with the dynarec

```sh
J -wine-hello -wine-fresh -wine-jit-mb=8 -wine-exe=hello-aarch64-64k.exe -wine-env=WINIOS_SIGNED=0
J -wine-hello -wine-fresh -wine-jit-mb=8 -wine-exe=hello-x86_64.exe
```

- A2: `signed: disabled (WINIOS_SIGNED=0)`, `signed code for 0 images`, no `signed code:`
  lines, `hello from aarch64`. This is the M2 path on the new ntdll. Compare with step 1:
  time of the exit line, and `footprint` in the `vm (before __wine_main)` line.
- x64: `mode: jit attached`, `env: … BOX64_DYNAREC=(unset: dynarec on)`, a `signed code:`
  line for `xtajit64.dll` / `box64ec.dll` (4.7 MB that is no longer primed), `hello from
  x86_64`. M2 took about 1.25 to 1.6 s to the exit; it should be faster now.

### 3. No debugger at all (signed tests B and C)

```sh
N -wine-hello -wine-fresh -wine-exe=hello-aarch64-64k.exe      # B: native ARM64
N -wine-hello -wine-fresh -wine-exe=hello-x86_64.exe           # C: x86-64, Box64 interpreter
```

| Expect | |
|---|---|
| `mode: no-jit signed-only (no debugger attached; …` | |
| `env: … BOX64_DYNAREC=0` | set by the app, no `-wine-env` needed |
| `host hooks v3: jit_alloc yes, jit_available no now, … signed code yes` | |
| `hello from aarch64` / `hello from x86_64`, then the exit line | B passing = Wine runs with no JIT. C passing = box64ec needs no executable memory with the dynarec off |

Failure signatures: `can't load <dll>: native code needs JIT` (a module is not in the index:
look at `build/wine-runtime/wine/lib/wine/aarch64-unix/winedllcode.txt`, rerun
`scripts/stage-all.sh --x64`); C only: a `STATUS_DYNAMIC_CODE_BLOCKED` or `jit_alloc` line
from box64ec means it still wants executable memory in interpreter mode. Add
`-wine-env=WINIOS_SIGNED_LOG=1` to see every lookup, `-wine-env=BOX64_LOG=2` for Box64.

### 4. Fonts

```sh
J -wine-hello -wine-fresh -wine-jit-mb=16 -wine-exe=fonttest-aarch64.exe -wine-env=WINIOS_FONT_DIAG=1
```

| Output | Meaning |
|---|---|
| `winios: system fonts: N descriptors, F files, 0 unreadable, …, X faces added, T ms` | system fonts work; T is paid at every launch |
| `… F files, F unreadable …` + `can't read /System/Library/Fonts/…` | the sandbox hides them: default `WINIOS_SYSTEM_FONTS=0`, decide on a bundled CJK font |
| `CoreText returned no font list` / `0 descriptors` | the CoreText call does not work as assumed |
| no `winios:` line | `win32u.so` has no FreeType, or GDI never initialised |
| `fonttest: N families enumerated` | 39 = bundled only; a few hundred = system fonts too |
| `fonttest: PASS (0 required check(s) failed)` | every promised Windows font name resolves and draws |
| `font linking from Tahoma to system CJK fonts: Han yes …` | CJK text renders in any font |

### 5. Windows on screen (display driver)

Title bars are 26 px with the fixed template; the coordinates are for a 402 x 780 desktop.

```sh
T() { name=$1; shift; SHOTS="8 12" SHOT_DIR=docs/m3 SHOT_NAME=$name J \
        -wine-hello -wine-fresh -wine-gui -winedebug=+uikit,err+all "$@"; }

# 5a. native ARM64 test window (no box64ec in the way), then the same program in x64
T wingui-arm64 -wine-exe=wingui-aarch64.exe -wine-timeout=20 -wine-shot=2 \
  "-wine-tap=173,189@3;83,310@7" -wine-rtap=273,189@4 -wine-key=1e@5 -wine-shot=6
T wingui-x64   -wine-exe=wingui-x86_64.exe  -wine-timeout=20 -wine-shot=2 \
  "-wine-tap=173,189@3;83,310@7" -wine-rtap=273,189@4 -wine-key=1e@5 -wine-shot=6

# 5b. the MessageBox: Enter, then a tap on OK (about 204,423; look at
#     docs/m3/hello-gui-desktop-1.png from the first run before trusting that)
T hello-gui     -wine-exe=hello-gui-x86_64.exe -wine-timeout=25 -wine-shot=2 -wine-key=1c@8
T hello-gui-tap -wine-exe=hello-gui-x86_64.exe -wine-timeout=25 -wine-shot=2 -wine-tap=204,423@8

# 5c. a window with no debugger: native (64 KB sections, signed), then x64 interpreted
N -wine-hello -wine-fresh -wine-gui -wine-exe=wingui-aarch64-64k.exe -wine-timeout=20 \
  -wine-shot=2 "-wine-tap=173,189@3;83,310@7" -wine-shot=6
N -wine-hello -wine-fresh -wine-gui -wine-exe=wingui-x86_64.exe -wine-timeout=30 \
  -wine-shot=4 "-wine-tap=173,189@6;83,310@12"
```

| Expect in `build/wine.log` | |
|---|---|
| `display: UIKit driver host installed, desktop 402x780 @ 96 dpi` | other size: scale the coordinates |
| `[wingui] window 20,40-376,345 client 350x273 at screen 23,69, screen 402x780` | `350x151 at 23,191` = the old template is in the bundle |
| `[wingui] L down 150 120`, `R down 250 120`, `key down vk 41 scan 1e`, `char 61` | input reaches the program |
| `[wingui] button clicked`, `[wingui] bye`, then the exit line | the tap on Close worked |
| MessageBox runs: the app ends right after the key or the tap | |

`build/selftest.txt` has `desktop: running, 402x780, first present +… s` (note it).
Pictures: `docs/m3/<name>-8s.png` (device screenshot), `docs/m3/<name>-desktop-<n>.png`
(what the driver composed; compare with `docs/m3/host-wine-wingui-2.png`). Where to look
first when it fails: `display-driver.md` §9, last paragraph. 5c is new ground twice over
(GUI DLL set from signed pages, win32u syscall thunks without relocations); if 5a passes
and 5c fails, compare the `signed code:` lines of the two logs.

## Part 2: with somebody at the phone

### 6. StikDebug: attach from inside the app

Known so far: StikDebug 3.4.0 does attach to WiniOS on iOS 27 (the status row said so after
Refresh). Starting it from the Mac did not work
(`devicectl device process launch --payload-url "stikdebug://enable-jit?bundle-id=…&pid=…&script-name=universal.js" com.stik.stikdebug.46656N78RW`):
StikDebug came to the front, WiniOS went to the background and was frozen, nothing attached.

The app now asks by itself. `JITMonitor.requestJITFromStikDebug()` opens the same link from
inside WiniOS (so the pid is right), and holds a background task so that WiniOS keeps
running while StikDebug is in front. A poll (once a second while no debugger is attached)
notices the attach without any tap.

1. Open WiniOS from the Home screen. Tap the JIT row. `Debugger attached` says `No`.
2. Tap **Enable JIT via StikDebug**. StikDebug opens; confirm there.
3. Come back to WiniOS. Expect, by itself (the Refresh button is gone):
   `Debugger attached: Yes`, `Programs start with: JIT`, and the note
   `Attached N s after asking StikDebug.`

| If | Then |
|---|---|
| `Couldn't open StikDebug (stikdebug:// link)` | StikDebug is not installed, or its URL scheme changed |
| still `No` after coming back | iOS froze WiniOS anyway (the background task was refused or ran out), or StikDebug ignored the link. Enable JIT for WiniOS inside StikDebug by hand and come back: the row must turn to `Yes` within a second |
| `No (was attached, has left)` | StikDebug attached without a script and left. Assign `universal.js` to WiniOS in StikDebug: it has to stay attached |

### 7. JIT test and hello on the phone, with StikDebug

Still on the JIT screen, debugger attached:

1. **JIT test**. Expect `Passed: generated ARM64 code ran and returned 42. 4 MB pool (256
   pages) primed in X s = Y ms per page, by StikDebug (universal.js).` Write down Y: it is
   the first on-device priming speed (USB lldb: about 1.1 ms per page). The old self-test,
   which crashed here, is gone from the UI. Any failure is a sentence, not a crash; `Failed:
   calling the generated code faulted` would mean StikDebug answered but the page is not
   executable.
2. **Run hello (x64)**. WiniOS closes by itself (the Windows program called `exit()`).
   Reopen it, tap the JIT row: **Last run** shows the tail of `wine.log` with
   `hello from x86_64` and the exit line. Then pull the logs and check the mode:

```sh
for f in selftest.txt wine.log; do xcrun devicectl device copy from --device $U \
  --domain-type appDataContainer --domain-identifier $B --source Documents/$f --destination build/$f; done
grep -E 'mode:|jit:|hello from|exit\(\)' build/wine.log
```

   Expect `mode: jit attached (8 MB code cache …` and `jit: 8 MB code cache primed in … s`.
   After the reopen the debugger is gone (new process): the row says `No` again.

### 8. StikDebug from the Mac: the full JIT API test, then Wine

The app is launched with `-stikdebug`: it opens the StikDebug link as soon as it is active
and waits up to 120 s for the debugger. Confirm in StikDebug each time; for the GUI run
switch back to WiniOS right after confirming.

```sh
S() { scripts/device-jit-test.sh $U $B --stikdebug "$@"; }
S -spike=jitapi
S -wine-hello -wine-fresh -wine-jit-mb=8 -wine-exe=hello-x86_64.exe
SHOT_DIR=docs/m3 SHOT_NAME=wingui-stik S -wine-hello -wine-fresh -wine-gui -wine-exe=wingui-x86_64.exe \
  -wine-timeout=40 -wine-shot=4 "-wine-tap=173,189@6;83,310@12"
```

| Expect in `build/selftest.txt` (`-spike=jitapi`) | |
|---|---|
| `stikdebug: opened stikdebug://enable-jit?bundle-id=…&pid=…&script-name=universal.js` | |
| `waited N s for a debugger`, `… attached now: true` | |
| `status …: cs_debugged=1 traced=1 winios_server=0 …` | `winios_server=0` = stock StikDebug |
| `RESULT init: 64 MB ready in X s (debugger prepare … MB/s)` | 4.3 to 4.9 s over USB lldb; expected to be much faster |
| `RESULT blocks: …`, `RESULT threads: … 0 failures`, `RESULT rewrite: …` | |
| `RESULT fixed: pre-written code -> 42 43 44 …`, `new code via alias -> 45` | |
| `RESULT detach: existing code -> 77`, `rewritten via alias -> 78`, `new block after detach -> 79` | |
| `done` | |

The two Wine runs: as steps 2 and 5a, with `mode: jit attached`. They are the first Wine
runs with StikDebug forwarding every signal (the Mac server passes them straight through):
if hello works but is slow, or hangs, that is the place to look.

### 9. On the phone without JIT, and a real finger

1. Close WiniOS (swipe it away), open it again, do not enable JIT. JIT screen:
   `Debugger attached: No`, `Programs start with: No JIT (interpreter)`.
2. **JIT test**: `Skipped: no debugger is attached, so nothing was executed.` No crash.
3. **Run hello (ARM64)**: the app closes. Reopen: Last run has `hello from aarch64`;
   `wine.log` (pull it as in step 7) has `mode: no-jit signed-only`.
4. **Run hello (x64)**: the same with `hello from x86_64`.
5. A finger on a window (needs the Mac to start it):

```sh
J -wine-hello -wine-fresh -wine-gui -wine-exe=wingui-x86_64.exe -wine-timeout=120 -winedebug=+uikit,err+all
```

   Tap inside the window, hold for a right click, drag, pan with two fingers, then tap
   Close. `build/wine.log`: `[wingui] L down x y` where the finger was, `R down`, `move`
   lines during the drag, `wheel`, `button clicked`, `bye`.

### 10. The app's own flow, by hand (added 2026-12-21; everything here passed when driven from the Mac)

No Mac needed, no JIT needed.

1. **New bottle**, any name. It appears in under a second.
2. On the bottle page: **Import**, pick `Notepad++ x64.zip` from the WiniOS folder in Files
   (it was left in the app's Documents folder). Expect about 220 files; `notepad++.exe` is offered.
3. **Run**. The window is there in about half a second. Type with the on-screen keyboard.
4. File, Save As: the name field is selected; type `D:\hand.txt`, Enter. The file shows up in the
   WiniOS folder in the Files app.
5. Settings, Preferences in portrait: the dialog is cut off on both sides (known, see
   `docs/apps/notepadpp.md`). Change the bottle's screen to landscape, run again: it fits.
6. Close the program (X or File, Exit): the end screen appears ("WiniOS has to restart before it
   can run another program."). Its **Close WiniOS** button was never pressed by a finger so far.
7. Bottle page, scroll down to **Included programs**: Notepad, WordPad, Minesweeper, File
   Manager, Registry Editor, Task Manager, Wine Configuration, Clock, Control Panel. Each has its
   first window 0.01 to 0.10 s after the display starts. Scrolling this page was only checked on
   the Mac build.
8. **Windows version** on the bottle page (new, the picker itself was never touched by a finger):
   set Windows 7 and run a program; from the Mac the setting is known to reach the program
   (RtlGetVersion says 6.1 build 7601 for Windows 7, 10.0.22000 for 11, 5.2 for XP).
9. A crash on purpose (needs the Mac): `-wine-env=WINIOS_CRASH=gui -run-stay` with
   `crash-x86_64.exe` shows "The Windows program stopped / It tried to use memory it does not own".

### 11. With JIT from StikDebug (never run; the Mac's debugger was used for all JIT numbers)

1. Enable JIT with StikDebug, run the ARM64 Notepad++ bottle (`npp-arm64`). With the Mac debugger
   the first window takes 2.4 s; the log has `fault port: N faults emulated without the debugger`.
2. If it hangs or crashes at start under StikDebug but not under the Mac debugger, run once with
   `-wine-env=WINIOS_NO_FAULT_PORT=1` (from the Mac) to see whether the fault port is the reason.
3. Run the x64 Notepad++ bottle with JIT enabled: Last run should say dynarec, first window in
   about 1.2 to 1.5 s (it is 0.4 s without JIT: starting is faster interpreted, long work is
   faster with JIT, e.g. loading a 2 MB file 1.9 s against 4.9 s of CPU).

## What to write down

| Number | Step |
|---|---|
| `signed: … loaded in … ms`; exit time with and without signed code; footprint | 1, 2 |
| exit time of x64 hello: dynarec (2) against interpreter (3 C) | 2, 3 |
| system font scan: files, unreadable, ms | 4 |
| launch to `first present`; `present` time in the `desktop: shot` lines | 5 |
| seconds from the StikDebug link to attached; ms per page primed by StikDebug | 6, 7, 8 |
| which of 3 B, 3 C, 5c pass: that decides whether WiniOS can ship a no-debugger mode | 3, 5 |
