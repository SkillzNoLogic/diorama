# Diorama

**Run Windows programs and games on iPhone and iPad, CrossOver-style, with no virtual machine.**

Diorama is a sideloaded iOS 27+ app. It puts a port of **Wine 12** (ARM64EC) and **Box64's
x86-64 translator** (`box64ec.dll`) into one app. Windows programs live in **bottles**, separate
Windows environments that each have their own `C:` drive, like CrossOver on the Mac.

> **Status: early and experimental.** Real x64 programs and a first game run on an iPhone 18 Pro
> (iOS 27.0.1). Expect rough edges, and expect most programs not to run yet.
>
> This README marks every feature honestly:
>
> | Mark | Meaning |
> |---|---|
> | ✅ | Ran on a real iPhone |
> | 🧪 | Built and tested on the Mac only, or compiled only; not run on a phone yet |
> | 🔜 | Planned or in progress |

---

## Contents

1. [Features](#features)
2. [Upcoming features](#upcoming-features)
3. [What you need](#what-you-need)
4. [Installing](#installing)
5. [Turning on JIT (fast mode)](#turning-on-jit-fast-mode)
6. [Usage guide](#usage-guide)
7. [Controls and input](#controls-and-input)
8. [Example: play Doom (Freedoom)](#example-play-doom-freedoom)
   and [Steam](#example-steam)
9. [Performance](#performance)
10. [Limitations](#limitations)
11. [Troubleshooting](#troubleshooting)
12. [Building from source (developers)](#building-from-source-developers)
13. [Project layout and docs](#project-layout-and-docs)
14. [Rules and legal](#rules-and-legal)
15. [License](#license)

---

## Features

### Running Windows programs

| Feature | Status |
|---|---|
| **64-bit x86 (x64) Windows programs** through Box64, with JIT (fast) or without it (interpreter, slower) | ✅ |
| **ARM64 Windows programs** (needs JIT for programs you import) | ✅ |
| Windowed Win32 programs on a virtual Windows desktop | ✅ |
| Fonts: bundled fonts plus the iOS system fonts | ✅ |
| Visual C++ 2010–2022 runtimes in every bottle | ✅ |
| **.NET programs** (Wine Mono) | ✅ |
| Wine's own accessories built in: Notepad, WordPad, Minesweeper, File Manager, regedit, winecfg, Task Manager. They run at full speed with no JIT | ✅ |
| The app stays open with an end screen when a program closes or crashes | ✅ |
| **Several Windows programs at once** and programs that start other programs (up to 6) | ✅ |
| **Another program after the first**, without restarting the app | ✅ |
| **Steam** (the official client): sign in, store and library, start an installed game. Tested with one game ([how](#example-steam)) | ✅ experimental |
| Program runs that worked on the phone include Notepad++ x64, PuTTY x64, SumatraPDF x64 and Crispy Doom x64 | ✅ |

### Graphics and sound

| Feature | Status |
|---|---|
| **Vulkan** on the GPU through MoltenVK and Metal | ✅ |
| **Direct3D 9 / 10 / 11** through wined3d on Vulkan | ✅ |
| **Sound:** WASAPI, waveOut, DirectSound and XAudio2 through CoreAudio; handles interruptions such as calls | ✅ |
| Frame-pacing options for games stuck at half the refresh rate | 🧪 |

### Bottles and files

| Feature | Status |
|---|---|
| Create, open and delete bottles; each bottle is about 50 MB | ✅ |
| Import a single `.exe`, a folder, or a `.zip` of a folder, from the Files app | ✅ |
| Per-program **arguments** | ✅ |
| Per-bottle **Windows version**: 11, 10, 7 or XP | ✅ |
| Per-bottle **desktop size**: fit to the screen in portrait or landscape (Windows scaling 200 % on iPhone), or a fixed size | ✅ |
| `D:` drive is the app's **Documents** folder, which appears as the Diorama folder in the Files app | ✅ |
| **Logs** of every run, with a Last run summary and sharing | ✅ |
| Per-game speed profiles for Box64 (for example, Doom gets faster settings automatically) | 🧪 |
| Root certificates (Mozilla's set) in every bottle, so programs can check HTTPS certificates | ✅ |
| HTTPS from Windows programs through GnuTLS | ✅ |

### Input

Everything below is wired through one input hub. Playing by touch with real fingers works on the phone
(Doom, and joysticks made in the Input Builder). "Scripted" means tested with scripted touches only.

| Feature | Status |
|---|---|
| **Tap, drag and long-press** on the desktop act as the mouse; two-finger drag is the wheel | ✅ |
| **iOS keyboard with a key bar:** Esc, Tab, Ctrl, Alt, Shift and the arrows | ✅ |
| **Full PC keyboard** on screen, with F-keys, numpad and several keys held at once | ✅ scripted |
| **Touch controls:** buttons, 4-way, 8-way or analogue joysticks, and a mouse-look area | ✅ |
| **Ready-made Doom controls**, picked automatically for Doom programs | ✅ |
| **Input Builder:** design your own on-screen layout, save it as a profile, and assign it to a program | ✅ |
| **Crosshair** over any game, from the ⋯ menu | ✅ drawn on the phone; the menu itself 🧪 |
| Profile **import and export** as `.winios-profile.json` | 🧪 |
| **Bluetooth keyboard** (122 keys, left and right modifiers, key repeat) | 🧪 |
| **Mouse**: moves, 5 buttons, scroll, mouse capture for games (pointer lock on iPad) | 🧪 |
| **Controllers**: Xbox, PlayStation, MFi and others. Up to 4 as XInput pads, with custom mapping and rumble | 🧪 |

---

## Upcoming features

Rough order of priority. Nothing here works yet unless marked 🧪.

| Feature | Where it stands |
|---|---|
| **More Steam games** | Only Deepest Sword has been tried. No Steam overlay |
| **steamcmd downloads** of games you own, with login and Steam Guard screens in the app | steamcmd runs and downloads on the phone; the app screens are not built |
| Native ARM builds of common game libraries (SDL2 first), so less code needs translating | 🔜 SDL2 built, not measured |
| **Installers**: `.msi` and `setup.exe` | 🔜 Programs can start other programs now; installers have not been tried |
| Component recipes: DirectX extras, core fonts, more runtimes (like winetricks) | 🔜 |
| **32-bit Windows programs** (WoW64) | 🔜 Experimental. A 32-bit console program ran on the phone; windowed programs need weeks of work. Hard on iOS because nothing can be mapped below 4 GB |
| DirectInput controllers (older games) | 🔜 XInput works; DirectInput needs its own backend |
| Input Builder extras: undo, snapping, alignment guides | 🔜 |
| Faster Direct3D through DXVK or DXMT | 🔜 |
| Code cache kept across launches, faster start-up | 🔜 |
| iPad Stage Manager and external displays | 🔜 |

---

## What you need

| | |
|---|---|
| Device | iPhone or iPad on **iOS / iPadOS 27 or later**. Tested on an iPhone 18 Pro (iOS 27.0.1). An A12 chip or newer is required |
| To install | **Sideloadly** with your Apple ID, or **Xcode** with a free or paid developer team |
| For fast x64 (recommended) | **StikDebug**, plus Developer Mode on the device (see [JIT](#turning-on-jit-fast-mode)) |
| To build | A Mac with Apple Silicon and Xcode (iOS 27 SDK). Homebrew `xcodegen`, `bison`, `flex` and `autoconf`. About **40 GB** free disk for a full build |

A pre-built, unsigned IPA is on the [Releases page](https://github.com/SkillzNoLogic/diorama/releases)
(you need access to this private repository). You can also build it yourself
([Building from source](#building-from-source-developers)).

---

## Installing

### With Sideloadly (for users)

1. Download `Diorama-<version>.ipa` from the [Releases page](https://github.com/SkillzNoLogic/diorama/releases),
   or build it (see [Building from source](#building-from-source-developers)).
2. Open **Sideloadly** and connect the iPhone or iPad. Drag in the IPA, enter your
   Apple ID and press Start.
3. On the device, trust the developer: **Settings → General → VPN & Device Management**.
4. Turn on **Developer Mode** (**Settings → Privacy & Security → Developer Mode**) and restart.
   JIT needs it.

| Account | Notes |
|---|---|
| Free Apple ID | The app expires after **7 days**; sign it again with Sideloadly. Some memory entitlements (`extended-virtual-addressing`) are dropped. Diorama works without them |
| Paid developer account | Lasts a year and keeps the larger-memory entitlements |

### With Xcode (for development)

```sh
scripts/device-build.sh <device-UDID> <your-team-ID>   # builds, signs with your team and installs
```
With a free team the bundle id becomes `dev.winios.app.<team-ID>` and the app uses
`App/Resources/WiniOS-FreeTeam.entitlements`.

---

## Turning on JIT (fast mode)

x64 programs are translated to ARM code while they run. iOS only lets a sideloaded app run
freshly made code **while a debugger is attached**. That is what "JIT" means here.

| Mode | What runs | Speed |
|---|---|---|
| **JIT on** | Everything: x64 and ARM64 programs | x64 code runs at about **half of native** speed |
| **JIT off** | x64 programs through the Box64 interpreter, plus Diorama's own signed code (Wine, the accessories) | Several times slower for x64 code. Fine for light programs. ARM64 programs you import can't start |

**Using StikDebug:**
1. Install StikDebug and pair it with the device (follow StikDebug's own guide).
2. In Diorama, tap the **JIT** banner at the top of the main screen, then **Enable JIT via StikDebug**. Or open StikDebug and
   enable JIT for Diorama (script `universal.js`).
3. Back in Diorama, **Debugger attached** should say **Yes**.
4. Do this **every time** you open Diorama.

> ✅ JIT through StikDebug alone, with no Mac, works on the phone. The owner tested it on
> 2026-12-21/22. Timing comparisons with the Mac debugger have not been made yet.

The JIT screen also has a **JIT test** and the **Run hello (ARM64 / x64)** test programs.

---

## Usage guide

### 1. Create a bottle

A bottle is a separate Windows environment with its own `C:` drive and settings.

1. On the main screen, tap **+ New Bottle**.
2. Give it a name and tap **Create**. It takes about 50 MB.
3. Open the bottle. When it says **Ready**, it is set up. If it shows **Set Up Now**, tap that.

### 2. Get your program onto the device

Programs must be **portable or already installed**: a folder with the `.exe` and its files.
Installers don't run yet (see [Limitations](#limitations)).

1. On the Mac or PC, put the program's folder, or a `.zip` of it, into the **Diorama** folder in
   the iOS **Files** app. Use AirDrop, iCloud Drive or the Finder's Files tab.
2. In the bottle, tap **Import** and choose one of:
   - **Program or Zip Archive…**: a single `.exe` or a `.zip`
   - **Folder…**: a folder containing the program
3. Diorama copies it to `C:\Programs\<name>` and lists every `.exe` it found. Pick the ones to
   add to the bottle's **Programs** list.
   - If a folder with that name already exists, choose **Keep Both** or **Replace**.
     **Replace** deletes the program's saved files in that folder.

### 3. Set up the program (optional)

| Setting | Where | What it does |
|---|---|---|
| **Arguments** | Swipe a program or long-press it, then **Arguments…** | Text passed to the program at every start. Put double quotes around arguments with spaces |
| **Desktop size** | Bottle → **Screen** | **Fit to device:** portrait, sharp, large text. **Fit to device (landscape):** turns the screen, best for games. **Fixed size:** for example 1280 × 720, scaled down |
| **Windows version** | Bottle → **Bottle** | What programs are told: Windows 11, 10, 7 or XP. Applies from the next run |
| **Controls** | While running: gamepad button → **Profiles and settings…** | Choose a touch-control profile for this program; it is remembered |

### 4. Run it

1. Turn on JIT first if you want speed (see above).
2. Tap **Run** next to the program. The Windows desktop opens with the program on it.
3. Use it:
   - **Tap** to click and **drag** to move the mouse.
   - **Long-press** to right-click.
   - **Two-finger drag** to scroll.
4. Two small floating capsules sit on the desktop. Drag them anywhere.
   - **Keyboard / ⋯ capsule:** shows the iOS keyboard. **⋯** offers:
     - **Close Window**: sends Alt+F4
     - **Hide Desktop**: back to the bottle while the program keeps running
     - **End Session…**
   - **Gamepad capsule (Controls):**
     - touch controls on or off
     - profile
     - PC keyboard
     - **Edit controls…**
     - **Profiles and settings…**
     - mouse: pointer or captured
5. After **Hide Desktop**, **Running now → Show …** in the bottle returns you to the program.
6. **End Session…** stops the program at once, and unsaved work is lost.

> When a program ends you can run another one without restarting the app.

### 5. Files and saving

| Path | Where it lives |
|---|---|
| `D:\` inside Windows | The app's **Documents** folder (**Files → On My iPhone → Diorama**). Save documents there to reach them from other apps |
| `C:\` | Private to the bottle |
| `C:\Programs\` | Your imported programs |

### 6. When something goes wrong

- Reopen Diorama: **Last run** shows how the run ended and the end of its log.
- **Logs** in the bottle keeps one log per run. **Share Log** sends it.
- Logs are also in Documents (`wine.log`, `selftest.txt`) and visible in the Files app.

---

## Controls and input

### Touch controls and profiles

A **profile** is a layout of on-screen controls:
- **Buttons** that press one or more keys, mouse buttons or controller buttons. Each can hold or
  toggle.
- **Joysticks:** 4-way, 8-way (W+D-style diagonals) or analogue. Each can drive keys, a
  controller stick or the mouse.
- **Mouse-look areas.**

Built-in profiles:

| Profile | For |
|---|---|
| Mouse and keys (desktop) | Default: touch acts as the mouse |
| WASD + mouse | First-person PC games |
| Arrows + Z/X/C | Older arcade-style games |
| Gamepad | Games that support controllers: two sticks, d-pad, ABXY, shoulders and triggers as a virtual Xbox pad |
| Doom | Chosen **automatically** for `crispy-doom.exe`, `crispy-doom-truecolor.exe`, `chocolate-doom.exe`, `doom.exe` and `doom2.exe` |

**Making your own with the Input Builder:**
1. While the game runs, tap the gamepad capsule → **Edit controls…**. The game stays visible
   behind the editor.
2. Edit the layout:
   - **Drag** a control to move it.
   - Use the **corner handle** to resize it.
   - **Tap** it to open the inspector: what it presses (with a key picker and search), toggle,
     joystick mode, dead zone, sensitivity, label, shape, colour, opacity.
   - **Add** a button, joystick or mouse-look area. **Duplicate** or **Delete** controls.
3. Tap **Save**.
4. In **Profiles and settings…**, choose **Profile for <program>**. It is picked automatically
   next time.

**Sharing profiles:**
- **Export** shares a `<name>.winios-profile.json` file.
- **Import** reads one from Files. Damaged files are rejected with the reason.
- The file format is in [`docs/m4/input.md`](docs/m4/input.md#44-profile-json-import--export).

### Keyboards, mouse and controllers

| Device | How |
|---|---|
| iOS keyboard | Session menu or key bar. Typed text plus the Esc/Tab/Ctrl/Alt/Shift/arrow bar |
| PC keyboard (on screen) | Session menu → PC keyboard. Two pages: main keys, then navigation and numpad. Hold several keys at once |
| Bluetooth keyboard | Just connect it. Keys are sent by position, so a non-US keyboard types what a US keyboard has at that place |
| Mouse or trackpad | Connect it. Games that hide the cursor get relative movement (**mouse capture**). On iPad, pointer lock works in full screen. On iPhone it is untested |
| Controllers | Connect up to 4. They appear to games as Xbox (XInput) controllers. Mapping, dead zones, sticks-to-mouse or keys and rumble are in **Settings → Controllers** |

The **Settings** gear on the main screen holds:
- key repeat, mouse speed and capture mode;
- controller mapping;
- a list of which features this build includes, with a reason for any that are missing.

---

## Example: play Doom (Freedoom)

Crispy Doom (GPL) with Freedoom (BSD) is a free, legal x64 test game. It needs no original Doom
files.

1. On the Mac, run `scripts/prepare-doom.sh`. It downloads both with pinned checksums into
   `build/games/doom`.
2. Copy that `doom` folder into **Files → Diorama** on the device.
3. In a bottle, choose **Import → Folder…**, pick `doom`, and add `crispy-doom.exe`.
4. Set **Arguments** to `-iwad freedoom2.wad`. Set **Screen** to **Fit to device (landscape)**.
5. Turn on JIT, then tap **Run**. The Doom controls appear by themselves:

| Control | Does |
|---|---|
| Left joystick | Walk and turn (arrow keys) |
| Fire (big red) | Ctrl |
| Use | Space: doors and switches |
| ◀ Strafe / Strafe ▶ | `,` / `.` |
| Run | Shift, as a toggle |
| Top row | Menu (Esc), Enter, Yes (Y), Map (Tab) |
| 1–7 | Weapons |

On the phone this runs at a steady 35 fps with JIT, which is Doom's own speed limit.

---

## Example: Steam

Experimental. Only Deepest Sword has been tried. JIT must be on.

1. Install Steam on a Windows PC, start it once so that it updates, then exit it.
2. Zip the whole `Steam` folder and put the zip into **Files → Diorama**. If you were signed in on
   that PC the folder can hold your login, so don't share the zip, and delete it after the import.
3. In a bottle, **Import → Program or Zip Archive…**, choose the zip, and add `steam.exe`.
4. Set **Arguments** to `-noverifyfiles` and **Screen** to a fixed size of 1280 × 800.
5. Turn on JIT, tap **Run**, and sign in in Steam's own window. Be patient: the start takes up to a minute.

Steam's browser is closed while a game runs, which frees about 1 GB of memory, and comes back afterwards.

---

## Performance

| Measurement (iPhone 18 Pro unless noted) | Result |
|---|---|
| x64 code with JIT, benchmark suite | ~46 % of native ARM speed. 49.5 % with the newest patches on the Mac 🧪 |
| x64 code without JIT (interpreter) | Much slower. Newest patches halve Doom's CPU use on the Mac 🧪 |
| Crispy Doom | steady 35 fps with JIT when playing (the game's own limit). Timed demo: 58 fps with JIT, 45 without |
| Deepest Sword through Steam | about 60 fps with JIT |
| Wine's own code (accessories, system DLLs) | Native speed, signed code, no JIT needed |

Tips:
- Turn on JIT for anything heavier than a text editor.
- Use **Fit to device (landscape)** for games.
- Close other apps; Diorama can use about 6 GB of memory.

Measurements and ideas:
[`docs/perf/results.md`](docs/perf/results.md), [`docs/perf/`](docs/perf/), [`docs/IDEAS.md`](docs/IDEAS.md).

---

## Limitations

| Limitation | Why |
|---|---|
| At most 6 Windows processes at once | iOS apps can't start other processes, so Diorama runs them all inside one app |
| Deepest Sword sometimes starts with the sword stuck in the ground | Not understood yet. If the tip is in the ground on the title screen, restart the game |
| No Steam overlay | It puts code into other programs, which can't work when they share one app |
| JIT needs a debugger at every launch | iOS rule for sideloaded apps. Without JIT, x64 code uses the slower interpreter |
| No 32-bit programs yet | iOS reserves all memory below 4 GB, where 32-bit programs must live. Experimental work exists |
| No DirectInput controllers | Wine's controller stack needs driver processes. XInput works |
| Pause/Break can't be sent | Wine's driver interface lacks that key's prefix |
| Prebuilt ARM64 Windows programs are partly supported | iOS clears register x18, which Windows ARM64 code relies on. Diorama emulates it, at some speed cost |
| Old bottles keep their original setup | A new Diorama version doesn't change an existing bottle's `C:` drive. Make a new bottle for new defaults |

---

## Troubleshooting

| Problem | Try |
|---|---|
| JIT screen says no debugger is attached | Re-enable JIT in StikDebug; check Developer Mode is on and the device is unlocked |
| App won't open after a week | Free Apple ID signatures last 7 days: sign again with Sideloadly |
| A program is refused as 32-bit x86 | Look for its 64-bit version; 32-bit support is upcoming |
| Program window wider than the screen | Set **Screen → Fit to device (landscape)** or a fixed size |
| Nothing happens after Run | Reopen Diorama → **Last run** and the log; share it in an issue |
| ARM64 program won't start | Needs JIT |

---

## Building from source (developers)

The first full build downloads and compiles Wine, Box64 and the toolchains. It needs about 40 GB
of disk and takes a while.

```sh
brew install xcodegen bison flex autoconf

# toolchains and sources (into vendor/, git-ignored)
scripts/bootstrap-toolchain.sh      # llvm-mingw
scripts/bootstrap-wine.sh           # Wine 12.0-rc3 + patches/wine
scripts/bootstrap-box64.sh          # Box64 + patches/box64
scripts/bootstrap-moltenvk.sh       # Vulkan on Metal
scripts/bootstrap-wine-mono.sh      # .NET

# builds (into build/, git-ignored)
scripts/build-wine-tools.sh
scripts/build-wine-ios.sh           # WINE_GNUTLS=1 for HTTPS support
scripts/build-box64-ios.sh
scripts/build-prefix-template.sh

# stage into the app and package
WINE_SLOTS=6 scripts/stage-all.sh --x64 --apps --dotnet
scripts/package-ipa.sh              # → build/Diorama.ipa
xcodegen generate && open WiniOS.xcodeproj
```

**Test loop on a device.** The Mac's lldb acts as the JIT debugger:
```sh
U=<device-UDID>; B=dev.winios.app.<team-ID>
scripts/device-build.sh $U <team-ID>
scripts/device-jit-test.sh $U $B -wine-hello -wine-fresh -wine-exe=hello-x86_64.exe   # output: build/wine.log
scripts/device-jit-test.sh $U $B --no-debugger ...                                    # no-JIT mode
```
- Launch arguments for scripted runs, taps, keys and input scripts are in
  `App/WiniOSApp.swift`, `App/RunHook.swift` and [`docs/m4/input.md`](docs/m4/input.md).
- Changes to Wine and Box64 live as patch series in `patches/`. `vendor/` and `build/` are never
  committed.
- Host tests live under `tests/`. Examples: `tests/input/run.sh`, `tests/perf/host-run.sh`,
  `tests/mp0/run.sh`.

---

## Project layout and docs

| Path | What |
|---|---|
| `App/` | SwiftUI app: bottles, import, desktop view, input system (`App/Input`), C runtime (`App/Runtime`: JIT, Wine launch, Vulkan/Metal) |
| `patches/wine/`, `patches/box64/` | The iOS port of Wine and Box64, as patch series |
| `scripts/` | Bootstrap, build, stage, package and device-test scripts |
| `tests/` | Windows test programs (`pe-*`) and Mac host tests |
| `shared/` | Headers shared by the app, Wine and Box64 |
| `docs/` | Design and results, below |

Docs to read:
- [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md): how it fits together and the iOS constraints.
- [`docs/ROADMAP.md`](docs/ROADMAP.md): milestones.
- [`HANDOFF.md`](HANDOFF.md): current state and next steps.
- [`docs/IDEAS.md`](docs/IDEAS.md): workarounds and speed ideas.
- Results on the phone: [`docs/m3/device-results.md`](docs/m3/device-results.md),
  [`docs/m4/device-results.md`](docs/m4/device-results.md).
- Per area:
  - programs: [`docs/apps/`](docs/apps/)
  - graphics, audio, input, .NET, 32-bit: [`docs/m4/`](docs/m4/)
  - Steam, multi-process, TLS: [`docs/m5/`](docs/m5/)
  - speed: [`docs/perf/`](docs/perf/)

---

## Rules and legal

- Diorama ships **no Windows programs or games**. Use only software you have the right to run.
- **Steam:** Diorama will only ever use Valve's official client and steamcmd. It contains and
  supports **no Steam emulators or ownership bypasses**.
- Never commit game files, third-party binaries or credentials to this repository.
- Built on:
  - [Wine](https://www.winehq.org/) (LGPL-2.1+)
  - [Box64](https://github.com/ptitSeb/box64) (MIT)
  - [MoltenVK](https://github.com/KhronosGroup/MoltenVK) (Apache-2.0)
  - [Wine Mono](https://github.com/wine-mono/wine-mono)
  - [GnuTLS](https://www.gnutls.org/) (LGPL-2.1+)
  - [FreeType](https://freetype.org/)
  - [llvm-mingw](https://github.com/mstorsjo/llvm-mingw)

  The app's **About** screen lists the licences. Windows is a trademark of Microsoft; Diorama is
  not affiliated with Microsoft, Valve, CodeWeavers or Apple.

## License

Diorama is free software, licensed under the **GNU General Public License v3.0 or later**
([`LICENSE`](LICENSE)). You may use, change and share it. If you share a changed version, or an
app built from it, you must share its source under the same licence. It comes with **no
warranty**.

Some parts keep the licence of the project they change or come from:

| Part | Licence | Notice |
|---|---|---|
| Everything not listed below: `App/`, `scripts/`, `tests/`, `docs/` | GPL-3.0-or-later | [`LICENSE`](LICENSE) |
| `patches/wine/` (changes to Wine) | LGPL-2.1-or-later | [`patches/wine/LICENSE.md`](patches/wine/LICENSE.md) |
| `patches/box64/`, `patches/box64-wow64/` (changes to Box64) | MIT | [`patches/box64/LICENSE.md`](patches/box64/LICENSE.md) |
| `patches/openal-soft/` (changes to OpenAL Soft) | LGPL-2.0-or-later | [`patches/openal-soft/LICENSE.md`](patches/openal-soft/LICENSE.md) |
| `shared/` (headers used by the app, Wine and Box64) | MIT | [`shared/LICENSE.md`](shared/LICENSE.md) |
| `App/Runtime/winios_{host,display,input}.h` (copies of Wine headers) | LGPL-2.1-or-later | header of each file |
| `scripts/root-certs/cacert-*.pem` (Mozilla's root certificates) | MPL-2.0 | [`scripts/root-certs/LICENSE.md`](scripts/root-certs/LICENSE.md) |

The app's **About** screen shows Diorama's licence and every bundled component's licence.

Anyone who gives others a built Diorama app must also offer the matching source: this repository,
plus Wine 12.0-rc3 and Box64 with the patches here.

Contributions are accepted under the licence of the folder they change.
