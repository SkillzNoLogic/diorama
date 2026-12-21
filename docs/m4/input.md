# M4 Input-System: state and handover

Workstream "Input-System" of `docs/m4/plan.md`. This file is kept current after every finished
step; read it instead of waiting for a final report.

**Last update: 2026-12-21, checkpoint 1 (design fixed, interface header committed, nothing
else implemented yet).**

## 1. State in one table

| Part | State | Verified how |
|---|---|---|
| Reading of the existing input path (app + `wineuikit.drv` + xinput) | done | - |
| Wine worktree `vendor/wine-input`, branch `winios/input` | created from `winios/apps` (af60c16) | - |
| Base Wine build `build/wine-ios-input` | **running** (`build/wine-ios-input-first.log`, `build/wine-ios-input/build.log`); first try died because `scripts/build-wine-ios.sh` was edited by somebody while bash was reading it, restarted | not finished |
| `include/wine/winios_input.h` (interface: mouse event, cursor state, gamepad block) | written, committed (a39e2b7, WIP) | not compiled by anything yet |
| Wine: `__wine_uikit_mouse_event`, cursor state, XInput backend | **not started** | - |
| App: input hub, touch controls, builder, keyboards, GameController sources, settings | **not started** | - |
| Host tests `tests/input/run.sh` | **not started** | - |
| Windows test program `tests/pe-input/inputcheck` | **not started** | - |
| Launch arguments (`-input-script=` etc.) | designed (section 4), **not implemented** | - |
| Device test commands | cannot be given yet: nothing to run | - |

Nothing in this workstream has run anywhere yet. No file of the main repository has been
changed except this one.

## 2. Wine worktree

| Item | Value |
|---|---|
| Worktree | `vendor/wine-input` |
| Branch | `winios/input` (from `winios/apps` af60c16) |
| Build dir | `build/wine-ios-input` (`WINE_SRC=$PWD/vendor/wine-input WINE_OUT=$PWD/build/wine-ios-input scripts/build-wine-ios.sh -j4`) |
| Commits | a39e2b7 `WINIOS: include: Add the input interface header (work in progress, nothing uses it yet).` |

## 3. Design decisions (fixed, with the reason)

| Topic | Decision | Why |
|---|---|---|
| Where the new Wine/app interface is declared | A new header `include/wine/winios_input.h` (app copy: `App/Runtime/winios_input.h`), **not** a block at the end of `winios_display.h` | `scripts/stage-wine-runtime.sh` compares `App/Runtime/winios_display.h` with the one in `vendor/wine` (the main branch, not `$WINE_BUILD`'s source) and `stage-all.sh` refuses to finish when they differ. A changed `winios_display.h` would break staging for everybody until the merge, and Graphics-Vulkan edits that header too. |
| Mouse | One new export `__wine_uikit_mouse_event(x, y, flags, data)` with the Win32 `MOUSEEVENTF_*` values: relative motion (no `ABSOLUTE`), X buttons, horizontal wheel. `__wine_uikit_pointer_event` is unchanged. Code goes into the "input events" section of `window.c` (it needs the event pipe there). | Smallest change; raw input (`WM_INPUT`) is produced by the server from relative hardware events as on any Wine. |
| Cursor state | Driver callbacks `pClipCursor`, `pSetCursor`, `pSetCursorPos` in a new file `dlls/wineuikit.drv/input.c`; export `__wine_uikit_get_cursor_state`; the driver calls the app's `wi_input_cursor_state_changed` (found with `dlsym(RTLD_DEFAULT)`) after a change. Needs three lines in the driver table in `init.c` and three declarations in `uikitdrv.h` (files Graphics-Vulkan also edits: smallest possible edit). | These callbacks are the only place where ClipCursor / ShowCursor / SetCursorPos of the program are visible to a driver. |
| Mouse capture policy | Automatic by default: relative motion while the program hides the cursor or confines it to less than the desktop; a user toggle (session menu, settings) forces capture on or off. | Follows what the program does, with a manual override for programs that do neither. |
| Gamepads to Windows | A memory block owned by the app (`struct winios_gamepad_block`, 4 slots, seqlock per slot); its address goes into the environment variable `WINIOS_GAMEPAD_BLOCK` before Wine starts; the XInput DLLs (`xinput1_1` ... `1_4`, `xinputuap`, all built from `dlls/xinput1_3/main.c`; `xinput9_1_0` forwards to `1_4`) read it under `__WINIOS__` instead of opening HID devices. Rumble: `XInputSetState` writes the motor speeds into the slot and bumps `rumble_serial`; the app polls it. | XInput is PE code: it cannot call into `wineuikit.so` without a Unix-call table, which would mean a fifth `.so` or an edit of the display driver's call table. One process means one address space: a shared block needs no call at all (`XInputGetState` becomes a few loads, also under Box64), works for console programs without the display driver, and is shared by all the DLLs by construction. |
| Key repeat | The hub generates it (delay 500 ms, 30 per second, both settings): the most recently pressed key that is still down repeats as repeated key-downs. | Neither `GCKeyboard` nor `UIPress` delivers repeats, and Windows programs expect them. |
| On-screen keyboards | The existing `DesktopKeyboard` (iOS keyboard + key bar) stays for typing text (other languages, dictation, paste arrive as `WM_CHAR`); a new full PC keyboard view is added for real key down / up with several fingers. Both go through the hub. | The iOS keyboard cannot report key down / up or two keys at once; the PC keyboard cannot type text of other layouts. |
| Latency path | touch (main thread, where UIKit delivers it) or GameController callback (the hub's own queue, set as `handlerQueue`; no main-thread hop) -> hub (one unfair lock) -> `wi_input.c` -> write to the driver's event pipe -> Windows desktop thread -> `NtUserSendHardwareInput`. | - |
| Layouts | Scan codes are sent; the Windows keyboard layout of the bottle turns them into characters. A non-US hardware keyboard therefore types what a US layout has at that key position until the bottle's layout is changed. | Games bind scan codes / virtual keys by position. |

## 4. Launch arguments (planned, not implemented yet)

```
-input-profile=<name>            use that touch-control profile for the run
-input-log                       log every event the hub emits to Documents/selftest.txt
-input-script=<action>@<s>[;...] timed actions, s seconds after the desktop started:
   stick:<n>:<degrees>[:<0..1>]  joystick n of the profile to that angle (0 = up, clockwise)
   stick:<n>:release
   btn:<label or n>:down|up|tap  a touch button
   key:<name>:down|up|tap        virtual hardware keyboard (same level as the GCKeyboard callback)
   mouse:move:<dx>,<dy>          virtual hardware mouse (same level as the GCMouse callback)
   mouse:btn:<left|right|middle|x1|x2>:down|up
   mouse:wheel:<dy>[,<dx>]
   pad:<slot>:connect|disconnect virtual controller (same level as the GCController callback)
   pad:<slot>:btn:<name>:down|up
   pad:<slot>:axis:<lx|ly|rx|ry|lt|rt>:<-1..1>
   profile:<name>   focus:lost   focus:back   capture:on|off|auto
```

## 5. Files changed in the main repository

| File | Shared | Change |
|---|---|---|
| `docs/m4/input.md` | no (mine) | this file |

## 6. Next steps, in order

1. Wine: `window.c` input section (`__wine_uikit_mouse_event`), `input.c` (cursor state),
   XInput backend in `dlls/xinput1_3/main.c`; build in `build/wine-ios-input`.
2. `tests/pe-input/inputcheck.c` + `build.sh`; run it on the Mac under the host Wine with
   the driver (as `tests/pe-gui/host/run-wine.sh` does) to check the Wine side without a phone.
3. App core without UIKit (`App/Input/Core/`): PC key table, hub, joystick maths, profiles,
   controller mapping, script parser; `tests/input/run.sh`.
4. App UI: touch-control overlay, PC keyboard, Input Builder, profiles, GameController
   sources, settings, `App/Models/Capabilities.swift`; hooks in the shared files.
5. `xcodebuild` for the device with `-derivedDataPath build/DD-input`; screenshots of the
   builder; device test commands and expected log lines here.

## 7. Open problems

- None found yet beyond the build-script race noted above.
