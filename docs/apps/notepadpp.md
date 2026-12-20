# Notepad++ on WiniOS

Target program for the first "real application" runs: Notepad++ 8.9.9.1 portable x64
(`npp.8.9.9.1.portable.x64.zip` from the project's GitHub releases; unpacked in `build/apps/npp`,
not in git).

## How it is run today (from the Mac)

```sh
U=00008160-001529522180000A; B=dev.winios.app.46656N78RW
scripts/stage-all.sh --x64 --apps && scripts/device-build.sh $U 46656N78RW
xcrun devicectl device copy to --device $U --domain-type appDataContainer --domain-identifier $B \
  --source build/apps/npp --destination Documents/npp          # once
scripts/device-jit-test.sh $U $B -wine-hello -wine-fresh -wine-gui -wine-scale=2 \
  -wine-app=npp -wine-exe=notepad++.exe -wine-timeout=30 -wine-shot=15
```

`-wine-app=<folder in Documents>` links that folder as `C:\app` and runs `C:\app\<-wine-exe>`.
`-wine-scale=2` gives an 804 x 1556 desktop scaled into the view.

## Log

| When | Result |
|---|---|
| 2026-12-20, run 1 | Program loaded, plugins loaded, main window created, nothing on screen. The first window call came from a DllMain of an import; the in-process desktop thread could not start under the loader lock. |
| 2026-12-20, run 2 | With `patches/wine/apps/0001`: **window on screen 0.36 s after the driver starts** (menus, toolbar, tab bar, editor, status bar). `notepadpp-first-run.png`. JIT attached (Mac lldb), 32 MB code cache. |
| 2026-12-20, run 3 | Typing (synthetic keys) and the File menu (tap) work: status bar counts the characters, the menu opens. |
| 2026-12-20, run 4 | **No debugger** (signed Wine code, Box64 interpreter): window, typing and the File menu work too. |
| 2026-12-20, run 5 | File > Save As opens Wine's file dialog (folder tree, list, name field). |
| 2026-12-20, run 6 | With `patches/wine/apps/0002` the main window is maximized to the 804 x 1556 desktop (it was 1100 wide and hung over the right edge). First window on screen 0.9 s after the display driver starts, 1.3 s after Wine starts; the lldb priming of the 32 MB code cache adds 2.0 s before that. |

## What it needs

- DLL set: `scripts/dll-sets/apps.txt` (103 Wine modules: the import closure of notepad++.exe and
  its plugins from `scripts/dll-closure.py`, plus modules programs load by name). Staged with
  `stage-wine-runtime.sh --apps`; 105 signed images, 37.5 MB of code.
- Unix modules staged with them: crypt32, dnsapi, dwrite, netapi32, secur32, winspool, ws2_32.

## Crash behaviour (tests/pe-crash, 2026-12-20, ARM64, no debugger)

`-wine-exe=crash-aarch64-64k.exe -wine-env=WINIOS_CRASH=<mode>`

| Mode | Result |
|---|---|
| null, thread (unhandled NULL write, main or second thread) | Wine prints `Unhandled page fault ...`, can't start winedbg, the process ends at once |
| gui (window first, then NULL write) | same, the app ends |
| abort, exit3 (ExitProcess on a second thread), term (TerminateProcess) | process ends at once |
| seh (vectored handler catches the fault) | handler runs, clean exit |

Abnormal ends go through `_exit()`, which skips the app's exit handlers: ntdll now writes
`winios: Windows process terminated, status 0x...` to the log first (`patches/wine/apps/0003`).

## From a bottle (the app's own flow), 2026-12-20

```sh
scripts/device-jit-test.sh $U $B [--no-debugger] -run-bottle=npp -import-from-documents=npp \
  -run-exe='Programs\npp\notepad++.exe' '-run-args=C:\Programs\npp\langs.model.xml' \
  -run-screen=fit-landscape -wine-scale=2 -wine-shot=10
```

| Run | Result |
|---|---|
| lldb, 1024x768 | bottle created (0.56 s), 228 files imported (0.07 s), window up in landscape |
| no debugger, fit-landscape (1500x764) | first window 0.43 to 0.46 s after the driver starts; the 585 KB `langs.model.xml` is open with syntax colouring by the 2 s screenshot |
| no debugger, switch to Settings for 15 s and back | iOS suspends the app, it resumes intact, keys still arrive |

Known: when Notepad++ restores a saved window size that fits the desktop it is not maximized
(`WINIOS_AUTO_MAXIMIZE=1` forces it).

## On-screen keyboard and the shared folder, 2026-12-21

`D:` is the app's Documents folder (the WiniOS folder in the Files app). Test, no debugger:

```sh
scripts/device-jit-test.sh $U $B --no-debugger -run-bottle=npp -run-exe='Programs\npp\notepad++.exe' \
  '-run-args=D:\shared-test.txt' -run-screen=fit -wine-scale=2 \
  '-wine-type=Typed on iOS: Hello, World! (1+2=3)\nsecond line\b\bNE@6' '-wine-chord=ctrl+s@10' \
  -wine-keyboard=12 -wine-shot=9,11,16
```

| Check | Result |
|---|---|
| Notepad++ opens `D:\shared-test.txt` put there from the Mac | yes |
| Text through the on-screen keyboard's code path (WM_CHAR), Return, Backspace | arrives exactly as typed |
| Ctrl+S through the key bar's modifier path | file saved; pulled back from Documents with the new text |
| iOS keyboard with the Esc/Tab/Ctrl/Alt/Shift bar (`notepadpp-keyboard.png`) | shows; the desktop is shrunk to fit above it (240 pt wide: too small to read, open) |

Not checked by a person yet: typing on the real keyboard keys, the latching modifiers by finger.

## ARM64 build (native code, needs JIT), 2026-12-21

`npp.8.9.9.1.portable.arm64.zip` in bottle `npp-arm64`, Mac lldb attached. MSVC-built ARM64 code
does two things Wine's own code never does, both now emulated in ntdll's fault handler
(`patches/wine/apps/0006`):

| What the program does | Why it faults on iOS | Now |
|---|---|---|
| Reads `KUSER_SHARED_DATA` at 0x7ffe0000 (the C runtime checks processor features at startup) | nothing can be mapped below 4 GB; the page lives at 0x70_7ffe_0000 | the load is done from the real page |
| Reads the TEB through x18 (`__chkstk`, thread-local storage) | iOS gives a thread no x18: it reads as 0 and a value set by a signal handler does not stay | the access is done with the TEB as base; `mov xN, x18` followed by a load is fixed up |

Result: the program starts, and since `patches/wine/apps/0009` with all its plugins (bottle
`npp-arm64`, first window 12.1 s after the driver starts under USB lldb, complete window with
status bar at 95 s, no error dialogs).

The plugin failure ("Cannot load ARM64 plugin" for each DLL) was found with
`tests/pe-crash/mapimg.c`, which repeats Notepad++'s check step by step: it maps the DLL as an
image to read its machine type, unmaps it, then loads it. On iOS the pages that held
debugger-prepared code can never be mapped again once unmapped (MAP_FIXED fails with EPERM), and
Wine's allocator stopped at the first refusal instead of looking further, so the load right after
the check failed with "not enough memory". Now the allocator skips refused pages; each unload of
such a DLL costs its code size in address space below 64 GB (about 80 to 130 KB per plugin).
With no debugger the check itself still fails (an ARM64 image view needs JIT), which does not
matter because imported ARM64 programs need JIT anyway.

Since `patches/wine/apps/0010` (the fault port, `docs/perf/results.md`) the ARM64 build is also
fast under JIT: launch to first window 2.4 s instead of 17.9 s, the complete window within 10 s,
typed text arrives. It is now the faster of the two builds when JIT is on, and still cannot run
without JIT.

Before those two fixes, with the plugins folder emptied (bottle `npp-arm64b`) the main window came up, but
slowly: first window 10.7 s after the driver starts, still drawing its toolbar at 69 s. The log
counts 4096 emulated x18 accesses in the first 40 s, and under USB lldb every one of them (and
every emulated store on a mixed code and data page) is a round trip through the debugger, several
milliseconds each. The x64 build stays the one to use; `docs/IDEAS.md` section 8 has the idea
that would fix this (handle expected faults on a thread-level exception port, without the debugger).

Crash tests (`tests/pe-crash`, null and seh, ARM64 and x64, no debugger) were re-run after this
change and behave as before.

## A scripted session, 2026-12-21 (x64, no debugger, 1206 x 2334 at 200 %)

```sh
scripts/device-jit-test.sh $U $B --no-debugger -run-bottle=npp -run-exe='Programs\npp\notepad++.exe' -run-screen=fit \
  '-wine-chord=ctrl+n@6;ctrl+f@9;esc@12;alt+f@13;esc@15.5;esc@16;ctrl+alt+s@17;alt+f4@27' \
  '-wine-type=Written on the phone.\nSecond line.@7;phone@10;D:\\from-phone.txt\n@20' -wine-shot=11,14.5,19,24,31
```

| Step | Result |
|---|---|
| Ctrl+N, type two lines | new tab with the text |
| Ctrl+F, type | Find dialog with "phone" in the field |
| Alt+F | File menu opens |
| Ctrl+Alt+S, type a name, Enter | Save As dialog; file written to `D:`. In this run the typed name went in front of the suggested one (`from-phone.txtnew 2.txt`); fixed since by `patches/wine/apps/0008` (the dialog selects the suggested name as Windows does): a later run saved `D:\sel-test.txt` with the right content |
| Alt+F4 | Notepad++ closes; the iOS app ends with it |
| 60 Page Down at 20 per second in a 2 MB C file | every page drawn |

## Dialog tour, 2026-12-21 (x64, no debugger, Wine rebuilt for A12)

Driven with `-wine-chord`, one screenshot per step, ended with Alt+F4 (clean exit each time).

| Step | Keys | Result |
|---|---|---|
| About | F1 | opens, Esc closes |
| Open | Ctrl+O | file list of the program folder, Esc closes |
| Replace | Ctrl+H | opens, Esc closes |
| Go to | Ctrl+G | opens, Esc closes |
| Settings menu | Alt+T | menu drops; Enter opens Preferences |
| Preferences, portrait (`fit`) | Alt+T, Enter | opens but is **cut off on both sides**: the dialog is 1746 px wide at 200 %, the portrait desktop is 1206 px, and Notepad++ centres it at x = -270 |
| Preferences, landscape (`fit-landscape`, 2250 x 960) | same | fits completely (`shots/npp-preferences-landscape.png`) |

More of the same, in landscape, all without a crash and with a clean exit:

| Step | Result |
|---|---|
| Style Configurator (Settings, second entry) | opens complete |
| Plugins Admin (Plugins menu) | opens, lists the available plugins from the bundled list |
| Print (Ctrl+P) | Wine's "you need to install a printer" message, OK closes it |
| Open `D:\edit-me.txt` by typing the path in the Open dialog | file opens in a new tab |
| Replace All (Ctrl+H, "alpha", Alt+L, "OMEGA", Alt+A), Ctrl+S | file on the Mac afterwards has all 3 replacements |
| 3 minutes: a 70 character line every 20 s, Find and Open dialogs in between, Save As at the end | memory 202 MB at start, 215 MB at the end; 20.5 s of CPU in 186 s (about 15 ms of CPU per typed character); all 9 lines in the saved file |

So: for wide dialogs use the bottle's landscape screen setting. What to do about windows wider
than the portrait desktop in general (pan, zoom, lower scale, turn automatically) belongs to the
input and display discussion; nothing was changed in the driver for it.

Typed letters do not pick a menu entry (Alt+T then "p" left the menu open; Enter and the arrow
keys work). Menu mnemonics need key presses that the menu loop sees; open item for the input work.

