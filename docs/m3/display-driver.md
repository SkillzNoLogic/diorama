# M3 phase 1: display driver and input

Goal: a windowed Windows program draws on the iPhone screen inside WiniOS and gets taps.

**Status (2026-12-20):** everything is written, builds, is staged and is in the signed app
bundle, with the fonts and signed-code branches integrated (Wine branch `winios/m3`). On the Mac, the driver runs end to end under the
host Wine (real win32u, user32, wineserver, real Windows programs): a MessageBox and a GDI
test window are drawn with text, clicks, drags, wheel and keys reach the program, a tap on
OK dismisses the MessageBox (§7; pictures: `host-wine-msgbox.png`, `host-wine-wingui-2.png`).
**Nothing here has run on the phone yet**: the phone was unplugged before the first run with
the driver. The last device run is the baseline without a driver (§8). §9 lists the exact
commands for the first device session; the whole device plan, with the JIT, font and
signed-code runs, is `docs/m3/device-test-plan.md`. The template bug this work found (148 px
title bars) is fixed (§10).

Contents: 1 architecture, 2 what replaces explorer / rpcss / services, 3 driver ↔ app
interface, 4 app side, 5 input, 6 build / stage / patches, 7 host-side test, 8 timings,
9 device checklist, 10 known gaps.

## 1. Architecture

```
 Windows program (x64 via box64ec, or ARM64)          iOS app (Swift / C)
 ─────────────────────────────────────────           ───────────────────────────────
 user32 / gdi32 / win32u.dll  (PE, JIT-primed)        WineSession      one run per process
        │ syscalls                                    DesktopScreen    full-screen cover
 win32u.so  ── window_surface (DIB per top-level)     WineDesktopUIView  CALayer + touches
        │ flush(dirty rect)                                  ▲ CGImage         │ pointer/key
 wineuikit.so                                                │                 ▼
   front buffer per window (premultiplied BGRA)       wi_display.c  (front copy, lock, stats)
   compositor: Z order → one desktop image  ── present(pixels, dirty rect) ──▶ │
   event pipe ◀── __wine_uikit_pointer_event / __wine_uikit_key_event ─────────┘
        │ queue fd of the desktop thread
   NtUserSendHardwareInput → wineserver → the program's message queue
```

`wineuikit.drv` is a Wine user driver modelled on `wineandroid.drv`, in **virtual-desktop
mode**: there is no host window manager and one host view, so the driver composes all
top-level windows itself.

- **Surfaces.** Every top-level window and the desktop window get a win32u window surface
  (32-bit top-down DIB). The wineserver does not clip top-level windows against each other
  (`server/window.c`: that is "up to the native windowing system"), so each surface holds
  the window's full content.
- **Front buffers.** On `flush` the dirty rectangle is converted into a per-window front
  buffer: alpha forced to 255, or the layered-window attributes applied (constant alpha,
  colour key, per-pixel alpha, 1-bpp shape). The front buffer survives a move, so moving a
  window needs no repaint by the program.
- **Compositor.** For a damaged rectangle: start at the highest opaque window covering all
  of it (or the fill colour plus the desktop window), then blend the windows above it
  bottom to top. Z order is not mirrored from `WindowPosChanged` (its `insert_after` is the
  request, not the result); it is re-read from the server with `NtUserBuildHwndList` on
  every `WindowPosChanged`.
- **Display.** One GPU, one source, one monitor of the size the app gave, one 32-bpp 60 Hz
  mode, 96 dpi. `ChangeDisplaySettings` reports success and changes nothing.
- **Size.** Desktop size = desktop view size in points × scale (default 1 Windows pixel per
  point: about 402 × 780 on the iPhone in portrait). The view magnifies with
  nearest-neighbour. The size is fixed when Wine starts.

Files (vendor/wine, branch `winios/m3-display`):

| File | Side | What |
|---|---|---|
| `include/wine/winios_display.h` | both | driver ↔ app interface, plain C |
| `dlls/wineuikit.drv/dllmain.c` | PE | desktop thread (the explorer replacement) |
| `dlls/wineuikit.drv/init.c` | Unix | host table, display devices, driver table |
| `dlls/wineuikit.drv/window.c` | Unix | front buffers, compositor, surfaces, input events |
| `dlls/win32u/winstation.c` | Unix | `start_inproc_desktop()` instead of spawning explorer |

## 2. What runs in-process instead of explorer, rpcss and services

iOS gives one Unix process: no fork/exec/posix_spawn. Stock Wine starts `explorer.exe
/desktop` from `get_desktop_window()` the first time a process needs the desktop window;
explorer creates the desktop window, loads the graphics driver and runs the desktop's
message loop.

**explorer → a thread of the program's process.**

1. `get_desktop_window()` in win32u (under `__WINIOS__`) calls `start_inproc_desktop()`:
   once per process it loads `wineuikit.drv` through the normal `NtUserLoadDriver`
   user-mode callback, then polls the server (5 ms steps, up to 5 s) until the desktop
   window and the message window exist.
2. The driver's `DllMain` makes the `init` Unix call, which registers the user driver with
   `__wine_set_user_driver` (ntdll calls `__wine_unix_lib_init` only for libraries without
   a call table, so that is not usable here), and starts the **desktop thread**.
3. The desktop thread does what `programs/explorer/desktop.c` does and nothing else:
   publishes `GraphicsDriver = wineuikit.drv` under a volatile
   `HKLM\System\CurrentControlSet\Control\Video\{guid}\0000` key, creates the desktop
   window (class atom 32769, the GUID as create parameter) and the `Message` window that
   parents message-only windows, subclasses the desktop window (ignore close, arrow cursor,
   `PaintDesktop`), attaches the host's input pipe to its message queue (`desktop_init`
   Unix call), sizes and shows the desktop, paints it once (nothing "exposes" it here; Wine
   otherwise only erases the parts a window uncovered), then runs
   `GetMessage`/`DispatchMessage` forever.

Not started, and what that costs:

| Stock Wine process | Here | Consequence |
|---|---|---|
| `explorer.exe /desktop` | desktop thread in `wineuikit.drv` | no systray, no Start menu, no desktop shortcuts, no launcher window |
| `rpcss.exe` | not started | out-of-process COM, the running object table and DCOM fail; in-process COM works. Planned as an in-process thread in M5 |
| `services.exe`, `winedevice.exe`, `plugplay` | not started | no Windows services, no kernel drivers, no HID/raw-input devices |
| `wineboot` | prefix template built on the Mac (docs/m2/prefix-template.md) | registry and system32 come from the template |
| `conhost`, `start.exe` | not started | as in M2 |

Fallback: if the driver cannot load (no desktop size configured, as in console test runs)
or its thread cannot start, win32u asks the server for a thread-less desktop window
(`force = 1`, what service processes get) and Wine uses its null driver, as before.

## 3. Driver ↔ app interface

`include/wine/winios_display.h` (copy in `App/Runtime/winios_display.h`;
`stage-wine-runtime.sh --gui` warns if they differ).

App → driver, once, before `__wine_main`:

```c
struct winios_display_host {
    unsigned int size, version;                        /* WINIOS_DISPLAY_HOST_VERSION 1 */
    int  (*get_display_info)(struct winios_display_info *info);   /* width, height, dpi */
    void (*present)(const void *pixels, int width, int height, int stride,
                    int left, int top, int right, int bottom);
};
int __wine_uikit_set_host(const struct winios_display_host *host);  /* 0, -1 bad, -2 too late */
```

`present` is called on Wine threads with a driver lock held, for every changed rectangle
of the desktop image (BGRA, top-down, alpha byte 255). The pixels belong to the driver and
are only valid during the call: the host copies the rectangle.

App → driver, any thread, any time (they return -1 until the desktop thread is up):

```c
int __wine_uikit_pointer_event(int x, int y, unsigned int flags, int wheel);  /* desktop pixels */
int __wine_uikit_key_event(unsigned int scancode, unsigned int flags);        /* PC set-1 scan code */
int __wine_uikit_is_running(void);
```

Pointer flags have the values of `MOUSEEVENTF_*` (`WINIOS_POINTER_MOVE`, `LEFT_DOWN`, …,
`WHEEL`); key flags are `WINIOS_KEY_UP` and `WINIOS_KEY_EXTENDED`.

The app `dlopen`s `wineuikit.so` itself to make these calls; when ntdll later loads the
same file as the driver's Unix library, dyld returns the same image.

## 4. App side

| File | What |
|---|---|
| `App/Runtime/wi_display.{h,c}` | host table; keeps a copy of the desktop image under a lock, makes a `CGImage` of it, saves PNGs, forwards input, counts presents |
| `App/Runtime/WineSession.swift` | one run: present the view → learn its size → `wi_display_configure` → `wi_wine_launch_ex` on a background thread |
| `App/Views/DesktopView.swift` | `DesktopScreen` (SwiftUI cover), `WineDesktopUIView` (layer + input), `ScanCode`, `DesktopDiagnostics` |
| `App/Runtime/wi_wine.c` | calls `wi_display_install()` before `__wine_main`; copies `.drv` builtins into system32; merges the prefix template into a bottle that has no registry yet |

The view polls `wi_display_needs_refresh()` from a `CADisplayLink` and, when the image
changed, sets a new `CGImage` as `layer.contents`. That is one 1.25 MB copy per changed
frame at 402 × 780; an IOSurface or `CAMetalLayer` path comes with Direct3D.

Reaching it:

- **Bottle UI**: the Run button in `BottleDetailView` starts a `WineSession` for the
  program; `RootView` presents `DesktopScreen` as a full-screen cover. Without a debugger
  Wine starts in its no-JIT mode (signed code, Box64 interpreter; docs/m3/signed-dlls.md):
  x86-64 programs run slowly, and the Run button refuses ARM64 programs, which need JIT.
- **Diagnostics**: `-wine-hello -wine-gui -wine-exe=<exe>` (plus the M2 arguments), with
  `-wine-scale=<f>` for Windows pixels per point.

A Windows program that exits ends the app (ntdll calls `exit()`), and Wine can start once
per app process.

## 5. Input

Touch → mouse, in `WineDesktopUIView`:

| Gesture | Windows sees |
|---|---|
| finger down | move to the point, left button down |
| drag | moves with the button down |
| finger up | left button up (a tap is a click) |
| hold still 0.6 s (within 10 pt) | left up, then right down + up at that point, with a haptic tick |
| two-finger pan | mouse wheel, one notch per 24 pt |

Hardware keyboard: `UIPress` → HID usage → PC set-1 scan code (`ScanCode` table: letters,
digits, punctuation, F1–F12, navigation, keypad, modifiers) → `KEYEVENTF_SCANCODE` input;
win32u's built-in US layout turns it into virtual keys and characters. No on-screen
keyboard yet.

Path into Wine: events are written to a non-blocking pipe; its read end is the message
queue fd of the desktop thread (`set_queue_fd`), so the server wakes that thread with
`QS_DRIVER` and win32u calls `ProcessEvents`, which injects them with
`NtUserSendHardwareInput` (absolute desktop coordinates; the server picks the window).
After each batch the driver sends an empty `MOUSEEVENTF_MOVE_NOCOALESCE` input: win32u
holds plain pointer motion back until then (without it a drag delivers one `WM_MOUSEMOVE`,
at button-up).

Unattended runs (nobody at the phone, and `devicectl` cannot inject touches):

```
-wine-tap=<x>,<y>@<s>[;…]    left click at desktop pixel x,y, s seconds after the desktop started
-wine-rtap=<x>,<y>@<s>[;…]   right click
-wine-key=<hex scan>@<s>[;…] key press and release (1c = Enter, 01 = Esc)
-wine-shot=<s>[,<s>…]        save the desktop image as Documents/desktop-<n>.png
```

Synthetic clicks enter at `WineDesktopUIView.sendPointer`, so they cover everything after
UIKit's touch delivery; the gesture code itself needs a finger.

## 6. Build, stage, patches

- Branch `winios/m3-display` = `winios/m3-fonts` + 3 commits. Fonts were integrated by
  rebasing the display commits onto the fonts branch rather than with a merge commit, so
  both patch series stay linear (conflict-free; `configure` regenerated identically):
  1. `include: Add the WiniOS display host interface.`
  2. `wineuikit.drv: Add a display driver for iOS.`
  3. `win32u: Start the desktop in-process on iOS instead of explorer.exe.`
- Patches: `patches/wine/m3-display/` (`git format-patch winios/m3-fonts..winios/m3-display`).
  `scripts/build-wine-ios.sh --apply-patches --series=m3-display` (stop at this series) applies
  ios-build → inproc-server → m2-integrate → m3-fonts → m3-display.
- The driver builds only with `--enable-winios` (`enable_wineuikit_drv`).
- `scripts/stage-all.sh --x64` stages everything (it runs the three steps in order). Its
  first step, `scripts/stage-wine-runtime.sh --x64 --gui`, adds user32, gdi32, win32u,
  advapi32, sechost, msvcrt, imm32, version, uxtheme, `wineuikit.drv`, the Unix libs
  `win32u.so` and `wineuikit.so`, and the GUI test programs. Then come
  `scripts/stage-fonts.sh --into build/wine-runtime` (docs/m3/fonts.md) and
  `scripts/stage-signed-dll-code.sh` (docs/m3/signed-dlls.md).
- The signed-code series sits on top: branch `winios/m3` = `winios/m3-display` + 3 commits,
  `patches/wine/m3-signed/`. `scripts/build-wine-ios.sh --apply-patches` applies ios-build →
  inproc-server → m2-integrate → m3-fonts → m3-display → m3-signed.
- The Unix libs are signed by the existing "Bundle Wine runtime" build phase (it signs every
  `*.so` under `wine/`); `project.yml` did not change.
- Test programs: `tests/pe-gui/build.sh` → `wingui-{x86_64,aarch64}.exe`,
  `msgbox-aarch64.exe`, and `wingui-aarch64-64k.exe` (64 KB section alignment: its code is
  in the signed dylib, so it is the native GUI program that can run without a debugger). `wingui` draws with GDI, has a Close button and a 250 ms timer, and
  prints one `[wingui] …` line per event, so a run can be judged from `wine.log`.

## 7. Host-side tests

Two, both on the Mac, neither touches the phone.

### 7a. Compositor against a stub win32u: `tests/pe-gui/host/run.sh`

Compiles the driver's Unix sources for macOS against a stub win32u (`stubs.c`), loads the
result through the app's real `wi_display.c`, and plays what win32u does for several
windows. 39 checks, all passing:

- initial fill, desktop window, opaque window, edges of a surface rounded up to 128 px
- constant-alpha, colour-keyed, per-pixel-alpha and shaped windows
- raise, move without repaint, resize with a new surface
- a window wider than the desktop placed at x = -300 (cropped surface with origin 256)
- hide / show / destroy leave nothing stale
- input: refused before `desktop_init`, then order, clamping, wheel, key flags, motion flush

Snapshots: `docs/m3/host-compositor-{1-windows,2-moved,3-final}.png`.

### 7b. End to end under the host Wine: `tests/pe-gui/host/run-wine.sh`

Works on an APFS clone of the font-enabled host Wine (`build/wine-host-display`, cloned
from `build/wine-host-fonts`; run `tests/fonts/run-host.sh` once first). In the clone,
`win32u.so` is relinked with the branch's `winstation.c` (the host build is compiled with
`-D__WINIOS__`, so it starts the in-process desktop and never explorer), and
`wineuikit.drv` / `wineuikit.so` are built from `vendor/wine` for the host. `shim.c` plus
the app's `wi_display.c` are inserted into the wine process as the "app": it gives the
driver its host table before Wine starts, plays scripted clicks and keys, saves PNGs.

| Run | Checks | Result |
|---|---|---|
| `wingui-aarch64.exe` | window geometry `client 350x273 at screen 23,69` (26 px caption), created, painted, left click at client 150,120, right click at 250,120, 10 `WM_MOUSEMOVE` during a drag, wheel -120, key A (`vk 41 scan 1e`, `char 61`), tap on the Close button → `button clicked`, `bye`, exit 0 | pass |
| `msgbox-aarch64.exe`, Enter | MessageBox on screen with icon, text, OK; Enter ends it, exit 0 | pass |
| `msgbox-aarch64.exe`, tap | tap at 204,423 (the OK button, 177,410-231,435) ends it, exit 0 | pass |

The test prefixes are unmodified copies of `build/prefix-template`, the template the app
bundles, so wrong window metrics in the template fail the first check (it did fail with the
template of §10: `client 350x151 at screen 23,191`).

Pictures: `docs/m3/host-wine-wingui-1.png`, `host-wine-wingui-2.png`, `host-wine-msgbox.png`.
Logs: `build/display-test/*.log`. `--trace` adds `+uikit`.

Same as on the phone: driver sources, win32u patch, app display host, prefix template,
bundled fonts. Different: separate wineserver process, ARM64 programs (the host Wine cannot
run x64, so box64ec is not in the picture), no JIT priming, macOS instead of iOS, no UIKit
view.

This test found three bugs that the stub test could not, all fixed:

1. The driver never registered itself: ntdll ignores `__wine_unix_lib_init` when a library
   has a `__wine_unix_call_funcs` table. Now an explicit `init` Unix call from `DllMain`.
2. Nothing was composited: `NtUserBuildHwndList(desktop)` lists that window and its
   siblings, not its children; the top-level list is `NtUserBuildHwndList(0)`.
3. Drags delivered a single mouse move (§5, motion flush).

It also found the template bug in §10.

## 8. Timings

Measured on the iPhone (baseline, no driver, `hello-gui-x86_64.exe`, 8 MB JIT pool, log in
`docs/m3/baseline-nulldrv-hello-gui.log`): launch → user32/gdi32/win32u/advapi32/sechost/
msvcrt/imm32/uxtheme loaded and primed → `CreateWindow` fails for lack of a driver → clean
exit at **2.35 s**. A console hello on the same build takes about 1.25–1.6 s, so the GUI
DLL set costs roughly 0.8–1.1 s of loading and priming.

On the Mac (host Wine, not the phone): the desktop thread is up 0.06 s after the driver
gets its host table; a whole `wingui` session is 31 presents, 1.25 Mpixels, 0.4 ms total
in `present`.

Not measured yet (need the phone): launch → first window on screen, priming cost of
`wineuikit.drv`, cost of FreeType/font enumeration at first text output, `present` time
and frame pacing on the device.

## 9. First device session

Ready: the app in `build/DeviceData` is built from the current tree with the GUI DLL set,
`wineuikit.{drv,so}`, FreeType in `win32u.so`, the fonts, the signed code and the test
programs, with the fixed template (§10): title bars are 26 px, and the coordinates below
are for that. This section is step 4 of `docs/m3/device-test-plan.md`.

```sh
U=00008160-001529522180000A; B=dev.winios.app.46656N78RW
scripts/device-build.sh $U 46656N78RW
T() { name=$1; shift; SHOTS="8 12" SHOT_DIR=docs/m3 SHOT_NAME=$name scripts/device-jit-test.sh $U $B \
        -wine-hello -wine-fresh -wine-gui -winedebug=+uikit,err+all "$@"; }

# 1. Native ARM64 test window (driver without box64ec in the way), then the same in x64.
#    build/wine.log must have "[wingui] window 20,40-376,345 client 350x273 at screen 23,69".
T wingui-arm64 -wine-exe=wingui-aarch64.exe -wine-timeout=20 -wine-shot=2 \
  "-wine-tap=173,189@3;83,310@7" -wine-rtap=273,189@4 -wine-key=1e@5 -wine-shot=6
T wingui-x64   -wine-exe=wingui-x86_64.exe  -wine-timeout=20 -wine-shot=2 \
  "-wine-tap=173,189@3;83,310@7" -wine-rtap=273,189@4 -wine-key=1e@5 -wine-shot=6

# 2. The MessageBox: Enter dismisses it; then a tap on OK. OK is at about 204,423 on a
#    402 x 780 desktop (the box is centred, so it moves with the desktop size); check
#    docs/m3/hello-gui-desktop-1.png before trusting that.
T hello-gui     -wine-exe=hello-gui-x86_64.exe -wine-timeout=25 -wine-shot=2 -wine-key=1c@8
T hello-gui-tap -wine-exe=hello-gui-x86_64.exe -wine-timeout=25 -wine-shot=2 -wine-tap=204,423@8

# 3. Fonts on the device (docs/m3/fonts.md §9)
scripts/device-jit-test.sh $U $B -wine-hello -wine-fresh -wine-jit-mb=16 \
  -wine-exe=fonttest-aarch64.exe -wine-env=WINIOS_FONT_DIAG=1
```

Expect in `build/wine.log`: `display: UIKit driver host installed`, `desktop: running`,
`[wingui] L down 150 120`, `R down 250 120`, `key down vk 41 scan 1e`, `button clicked`,
`bye`; for the MessageBox the app ends (exit) right after the key or tap. `SHOTS` are
device screenshots (`docs/m3/<name>-8s.png`), `-wine-shot` the desktop image as the driver
composed it (`docs/m3/<name>-desktop-<n>.png`). `lldb` misses the attach about one run in
ten (`jit attached` must be in the log). Last, a tap on OK with a real finger.

Likely first failures, in the order I would look: the JIT pool being too small for the
bigger DLL set (`-wine-jit-mb=`), a DLL missing from the staged set (`-winedebug=+loaddll`),
the desktop thread not coming up within 5 s (`the in-process desktop didn't start`), fd
passing of the input pipe to the in-process server (`can't set the queue fd`), SwiftUI not
presenting the cover when the request comes right at launch (no `display:` line at all).

## 10. Known gaps

- **Template bug, fixed** (`scripts/prefix-template/fix-registry.py`): the template's
  `user.reg` had `"CaptionHeight"="147"`, `"SmCaptionHeight"="147"`, `"MenuHeight"="147"`
  under `[Control Panel\\Desktop\\WindowMetrics]`, so every title bar was 148 px tall
  (`wingui` reported `client 350x151 at screen 23,191`). Cause: the host Wine that runs
  wineboot has no FreeType, so no font can be selected; win32u's
  `normalize_nonclientmetrics()` then takes `max(height, 2 + tmHeight)` with `tmHeight` from
  a `TEXTMETRICW` that `NtGdiGetTextMetricsW` never filled in (stack garbage: 147, 114 and
  210 in three wineboot runs), and uxtheme writes what it read back to the registry when it
  activates the theme. The same garbage was in uxtheme's backup of the pre-theme metrics
  (`ThemeManager\\NonClientMetrics`). `fix-registry.py` now puts back what a wineboot with
  fonts writes (checked with the font-enabled host Wine, and the same as a CrossOver
  bottle): caption 25, small caption 17, menu 18 (the theme's `CaptionBarHeight = 25` and
  `SMCaptionBarHeight = 17` from `dlls/aero.msstyles`, win32u's default menu height), and
  18 / 15 / 18 in the backup. It also fails the template build if any window metric or
  metric font is implausible. Nothing else in the registry differs between a font-less and
  a font-enabled wineboot, apart from the font file lists win32u rewrites at every start.
  Title bars are now 26 px (`SM_CYCAPTION`), not the 19 px the first host runs had after
  simply deleting the values; the tap coordinates in §7b and §9 are for 26 px.
  `run-wine.sh` no longer patches its prefixes and checks the window geometry.
- **Not run on the device** (see Status).
- **Loader lock**: if a program's first window call comes from a `DllMain`, the desktop
  thread cannot start in time; after 5 s the process gets a thread-less desktop and the
  null driver, so no windows.
- **No cursor** is drawn (touch does not need one); `SetCursor`/`ClipCursor` do nothing.
- **Fixed size and orientation**: after a rotation the desktop is letterboxed, not resized.
- **No clipboard, no IME, no on-screen keyboard, no drag and drop, no systray.**
- **Keyboard layout** is always US; caps-lock/num-lock state is not synchronised.
- **OpenGL / Vulkan / Direct3D**: no client surfaces (M4, `CAMetalLayer`).
- **Minimised windows**: no taskbar to restore them from; windows moved to -32000 are simply
  off-screen.
- **One process**: programs that start a second process fail (as in M2); rpcss/services are
  not there (§2).
- **Exit**: the Windows program ending ends the app; one run per app launch.
- `present` copies under a lock on the Wine thread and the UI copies again per frame; fine
  for GDI programs, to be replaced for video and games.
