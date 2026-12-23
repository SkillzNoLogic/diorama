# M4 graphics: Vulkan through MoltenVK, Direct3D on the GPU

Workstream Graphics-Vulkan of `docs/m4/plan.md`. Goal: Windows Direct3D -> Wine's Direct3D
(wined3d) -> Vulkan (winevulkan / win32u) -> MoltenVK -> Metal -> the iPhone's GPU. The bitmap
compositor of `wineuikit.drv` stays as it is for ordinary programs.

**This file is the hand-over.** It is updated after every finished step. Last update:
2026-12-21 21:10, checkpoint 6 (CSMT hang of x64 games: root cause found, fixed in
`winios/graphics2` 7f7c465, built, not run; `texstream` test). Before that: checkpoint 5 (first device run by the main session: Vulkan, D3D11 and D3D9
triangles drawn by the GPU with and without JIT; the "Vulkan before any window" hang found and
fixed, fix compiled only; re-test commands in section 5).

## 1. State

| Step | What | State | Verified how |
|---|---|---|---|
| 1 | MoltenVK 1.4.2 for iOS pinned and fetched (`scripts/bootstrap-moltenvk.sh`, `vendor/MoltenVK`) | done | script run; SHA-256 matches the digests GitHub publishes; framework is arm64, iOS 15.0+, install name `@rpath/MoltenVK.framework/MoltenVK`, exports `vkGetInstanceProcAddr` and `vkCreateMetalSurfaceEXT` |
| 1 | Wine with Vulkan: `SONAME_LIBVULKAN` = `@rpath/MoltenVK.framework/MoltenVK` on iOS | done (d75a094) | `build/wine-ios-graphics` compiled and linked (`make` ok, no warnings in the changed files): `win32u.so` contains the name; `winevulkan.dll/.so`, `vulkan-1.dll`, `wined3d.dll/.so` built. dlopen of `@rpath/...` from a dlopen'ed dylib whose own rpath is only `@loader_path/` resolves through the main executable's `@executable_path/Frameworks` (3-file test on the Mac) |
| 1 | MoltenVK embedded in the app (`project.yml`, run-script phase "Embed MoltenVK") | done | `xcodebuild -derivedDataPath build/DD-graphics` (generic iOS, free-team signing): `WiniOS.app/Frameworks/MoltenVK.framework` present, signed with team 46656N78RW, `codesign --verify --deep --strict` of the app ok, app has `LC_RPATH @executable_path/Frameworks` |
| 2 | Vulkan driver functions in `wineuikit.drv` (`vulkan.c`), `winios_display.h` grown by 4 optional host functions; layer hidden while a window above overlaps it | done (59b5ce8, c9643ff, fe44ed8, dc03cce) | **ran on the phone** (vktri/d3d11tri/d3d9tri drawn, see device results); fe44ed8/dc03cce compiled only |
| 3 | App side: `App/Runtime/wi_vulkan.{h,m}` (core), `App/Views/MetalLayerHost.swift` (UIKit), 1 line in `DesktopView.swift`, 3 lines in `wi_display.c` | done | app compiles and links. **The core ran on the Mac** with MoltenVK for macOS (`tests/gfx-host/run.sh`, PASSED: frames reach the layer, the debug read-back checksum equals the one computed for the clear colour, pausing holds the rendering thread, a resize is followed with 1-2 `VK_SUBOPTIMAL_KHR`, destroy removes the layer). **Ran on the phone**: frames counted and read back from presented drawables (device results). Rotation, keyboard slide and background not yet exercised there |
| 4 | Test programs `tests/pe-gfx/` (vkinfo, vktri, d3d11tri, d3d9tri; x86_64 + aarch64; `GFX_EARLY=1` variants) | done | **ran on the phone** (device results below); the `GFX_EARLY` variants compiled only. `vkinfo` also built for macOS and run against MoltenVK macOS: `docs/m4/graphics-vkinfo-mac.txt` |
| 5 | wined3d: Vulkan renderer by default on iOS (55ab909), feature level 10/11 without geometry shaders (21598eb); `scripts/dll-sets/graphics.txt` staged with `--apps` for Vulkan builds | done | **ran on the phone**: d3d11tri FL 11_0, d3d9tri fixed function (70ae254 compiled only); staging checked: `WINE_RUNTIME=build/DD-graphics/runtime-check WINE_BUILD=build/wine-ios-graphics scripts/stage-wine-runtime.sh --x64 --apps` ok (no header warning, 18 D3D/Vulkan DLLs + `wined3d.so`, `winevulkan.so`, `opengl32.so` + the 8 test programs staged) |
| 6 | What wined3d-Vulkan cannot do, DXVK, vkd3d | written (section 7), from the sources and the Mac `vkinfo`; DXVK not built (it cannot run on MoltenVK, see there) | |

### Device results (iPhone 18 Pro, main session, 2026-12-21; logs `build/gfx-*.log`, `build/gfx-*.out`)

Build: `build/wine-ios-graphics` at c9643ff staged with `stage-all.sh --x64 --apps`, app = HEAD +
this workstream's app files + DotNet's.

| Program | Mode | Result |
|---|---|---|
| `vktri-aarch64.exe` | no debugger | **PASS** `ok, 600 frames, 120.0 fps`; swapchain 402x752 (window auto-maximized on the 402x778 desktop); read-back crc changes every frame (spinning), `mean b,g,r 39,25,23 lit 100.0%` |
| `d3d11tri-aarch64.exe` | no debugger | **PASS** `ok, 600 frames, 119.2 fps`, feature level 11_0 (with 21598eb), device created in 454 ms |
| `d3d9tri-aarch64.exe` | no debugger | **PASS** `ok, 119.7 fps`; fixed function through wined3d's generated HLSL draws |
| `d3d11tri-x86_64.exe` | lldb (JIT) / no debugger (interpreter) | **PASS** 119.2 / 120.5 fps; identical read-back crc `0x69db30d2` at frame 240 in both modes (same pixels) |
| Notepad++ | | still starts on this build (bitmap path unaffected) |
| `vkinfo-aarch64.exe` | no debugger | **FAIL**: hang before any output, `err:uikit:DllMain the desktop thread did not come up` after 20 s, `err:win:start_inproc_desktop the in-process desktop didn't start`. Cause and fix below (fe44ed8), **fix compiled only** |

So: the GPU path works on the phone without JIT (MoltenVK needs none, as expected), at the
display's 120 Hz; the triangle programs are GPU-bound at the refresh rate, which says nothing yet
about heavy scenes. Also seen: the adapter/Vulkan device was named "UIKit" (the driver's GPU
name; dc03cce now lets win32u use the Vulkan GPU's name), and 13 `err:d3d:validate_state_table
... should have a representative` lines per D3D device (70ae254, below).

**The hang (fixed in fe44ed8, compiled only).** Not the loader lock (the driver's DllMain released
it completely: "released 1 time(s)" and nothing else held it). A program that uses Vulkan before
it has a window reaches win32u's `__wine_get_vulkan_driver`, which runs `vulkan_init_once` under
a `pthread_once`. That calls the lazy driver's `map_instance_extensions` -> `pVulkanInit` ->
`load_driver()` -> `get_desktop_window()` -> `start_inproc_desktop` -> `wineuikit.drv` DllMain,
which starts the desktop thread and waits for it. The desktop thread fills the display cache
(`update_display_cache` -> `get_vulkan_gpus` -> `get_d3dkmt_vulkan_instance` ->
`vulkan_instance_create` -> `__wine_get_vulkan_driver`) and blocks on the same `pthread_once`,
still held by the waiting thread: deadlock until the 20 s timeout, then the program hangs on.
(Upstream Wine does not hit it because explorer.exe, another process, loads the driver and
fills the display cache.) Fix: under `__WINIOS__`, `__wine_get_vulkan_driver` and
`get_d3dkmt_vulkan_instance` (the D3DKMT one, reached by dxgi/d3d11 before a window) call
`init_display_driver()` before their `pthread_once`; the desktop thread then does the Vulkan
initialisation itself and nothing waits on a once held by another thread. Test variants:
`GFX_EARLY=1` for `vktri` (Vulkan instance + device enumeration before the window) and
`d3d11tri` (a D3D11 device created and released before the window); `vkinfo` never makes a window.

**`validate_state_table` lines (70ae254): harmless, now TRACE on iOS.** `ffp_gl.c`'s table check
expects an entry for every fixed-function render state (lighting, fog, material sources, vertex
blend, ...). With FFP through generated HLSL (`d3d_info->ffp_hlsl`, the Vulkan renderer) those
states are read from the state block when the FFP shaders are built (`stateblock.c`
`changed.ffp_vs_settings`/`ffp_ps_settings`); nothing dispatches them through the state table,
whose Vulkan entries are all `state_nop`. Invalidating such a state dirties representative 0,
which nothing reads. `d3d9tri` (fixed function only) drew correctly with the lines present.

Earlier note kept for context: before this run nothing had run on a phone.

### CSMT "Invalid opcode" hang with Crispy Doom (x64): root cause and fix (7f7c465, branch `winios/graphics2`)

Report (main session, merged `winios/apps`, Crispy Doom 7.2 win64, SDL2-compat on SDL3, JIT,
`build/doom1.log`, `build/doom-vulkan.log`, `build/doom-nocsmt.log`): ~300 frames fine, then
`err:d3d:wined3d_cs_execute_next Invalid opcode 0x7018d4` (another run `0x185c1b60`), presents
stop, the game thread spins at 100 % forever; with `csmt=0` the timedemo completes (112.6 fps).

**Root cause: `ReadAcquire`/`WriteRelease` had no barriers in ARM64EC code.** `include/winnt.h`
has two implementations: an MSVC one and a GCC/clang one (`#elif defined(__GNUC__)`), which is
what llvm-mingw builds use. The GCC one picks the x86 variant with
`#if defined(__x86_64__) || defined(__i386__)`: a plain load/store plus a compiler barrier,
correct on x86 (strong ordering). clang's `arm64ec-w64-mingw32` target defines `__x86_64__`
**and** `__arm64ec__` (checked: `arm64ec-w64-mingw32-clang -dM -E`), so ARM64EC code got the x86
variant. Disassembly of `ReadAcquire`/`WriteRelease` built like Wine's ARM64EC code: `ldr`/`str`
(before), `ldar`/`stlr` (after); `dlls/wined3d/arm64ec-windows/cs.o` contained no `ldar`/`stlr`
at all. aarch64 code was correct (`__aarch64__` path).
An x64 game runs Wine's DLLs through their ARM64EC views (ARM64X), including wined3d. wined3d's
CSMT queue is a single-producer/single-consumer ring: the game thread writes a packet, then
publishes it with `WriteRelease(&queue->head)`; the CS thread `ReadAcquire`s the head, then reads
the packet. Without the barriers the ARM64 CPU may make the head visible before the packet's
bytes, or the CS thread may load the packet before the head: it reads stale bytes as an opcode
("Invalid opcode <garbage>"), `wined3d_cs_execute_next` returns false and **the CS thread exits**;
the game thread then waits forever for queue space (the 100 % spin). Explains why: only x64
programs (my aarch64 tests use the aarch64 view), only with CSMT, and after a while (needs a race
on heavy traffic: SDL's per-frame texture upload + many small draws).
**Fix:** `#if defined(__i386__) || (defined(__x86_64__) && !defined(__arm64ec__))` (the same test
winnt.h already uses for `__fastfail`). This changes every ARM64EC user of these functions, not
only wined3d: `ntdll` (`sync.c`, `heap.c`), `kernelbase`, `win32u` shared-memory reads, `combase`,
`ws2_32`, `msvcp90`/`concrt140` (C++ concurrency runtime), WinRT weak references. So it matters
for every x64 program; it needs the full Wine rebuild (all PE modules).
The fallback (CSMT off on iOS) is not needed if the re-test passes; `-wine-env=WINE_D3D_CONFIG=csmt=0`
turns CSMT off for one run without touching the bottle, to compare.

Test without Doom: `tests/pe-gfx/texstream.c` (`texstream-x86_64.exe` is meant to reproduce it, the aarch64
build is the control; **not run yet**, compiled only): SDL's pattern with D3D11 (Map WRITE_DISCARD / UpdateSubresource of a BGRA
texture every frame, 64 small constant-buffer updates + draws) then D3D9 (LockRect DISCARD /
UpdateTexture, 64 `DrawPrimitiveUP`), texture growing every 30 frames from 320x200 to 2560x1440
(up to 14 MB per upload), present interval 0, CSMT on (default). A watchdog prints
`[texstream] FAIL hang: no frame for 5 s (<api>, frame N, texture WxH)` and exits.
At the end of this session (about 19:15) the shared app tree did not compile because of another
workstream's unfinished edit (`App/Runtime/Runtime.swift:154`), not because of this one; free
disk was 11 GB (the scratch staging check was deleted again).

## 2. How it works

```
Windows program (x64 via box64ec, or ARM64)
  d3d9 / d3d10 / d3d11 / dxgi  ->  wined3d.dll (Vulkan renderer, shaders via vkd3d-shader -> SPIR-V)
  vulkan-1.dll -> winevulkan.dll ==unix call==> win32u.so (owns instances, surfaces, swapchains)
                                                   |  dlopen @rpath/MoltenVK.framework/MoltenVK
  wineuikit.so  vulkan.c: VulkanInit, CreateClientSurface; surface = vkCreateMetalSurfaceEXT(layer)
     |  host->metal_surface_create/update/presented/destroy   (winios_display.h)
  App: wi_vulkan.m  one WIMetalLayer (CAMetalLayer subclass) per surface
     |  wi_vulkan_sync() on the main thread (display link of MetalLayerHost.swift)
  MetalLayerHost.swift: container layer above the desktop image of WineDesktopUIView
```

- **win32u** owns everything Vulkan; a display driver supplies only the host surface
  (`pVulkanInit` with `vulkan_driver_funcs`, `pCreateClientSurface` with `destroy/detach/update/present`,
  the last four called with win32u's surface lock held). win32u forces the surface extent to the
  window's client rectangle and returns `VK_SUBOPTIMAL_KHR` when a swapchain no longer matches it.
- **Driver** (`dlls/wineuikit.drv/vulkan.c`, new): maps `VK_KHR_win32_surface` to
  `VK_EXT_metal_surface`; every Vulkan client surface asks the app for a `CAMetalLayer`;
  `update` sends the client rectangle in desktop-image pixels (top-level visible rect from the
  compositor's window data + `monitor_rect`) and visibility (hidden, minimized, detached);
  `present` reports a frame. Without the host functions or without `vkCreateMetalSurfaceEXT`
  `VulkanInit` says "not implemented" and win32u renders to headless surfaces (nothing shown).
- (Since MP-3 the interface is version 2, driver and app must match, and the compositor is in the app:
  docs/m5/multiprocess.md.)
- **Host interface** (`include/wine/winios_display.h`, version 1, grows by size): four optional
  function pointers at the end of `struct winios_display_host`. `__wine_uikit_set_host` takes
  any table of at least `WINIOS_DISPLAY_HOST_SIZE_V1` bytes (an app built with the old header
  works); the old driver already took longer tables. The header change is additions only, and
  `stage-wine-runtime.sh` now accepts an app header that only adds to the staged tree's header
  ("note: ... (compatible)"), so other workstreams' trees still stage with the new app header.
- **App core** (`App/Runtime/wi_vulkan.m`, Objective-C, QuartzCore + Metal, no UIKit): the layer's
  bounds are the client rectangle in desktop pixels with `contentsScale` 1, so MoltenVK's
  surface size equals the swapchain size Wine asks for; a container layer scales desktop pixels
  to points. Host functions only record state (plus the first size, set at once while the layer
  is not in a tree, so the first swapchain matches); `wi_vulkan_sync()` on the main thread adds,
  moves, shows, hides and removes layers. A layer is hidden until its first frame.
  Background: `nextDrawable` is overridden; while paused (app not active) the rendering thread
  waits there, so no GPU work is submitted from the background (at most the frame in flight).
- **UIKit part** (`App/Views/MetalLayerHost.swift`, new): `MetalLayerHost.attach(to: view)` (the
  one line in `DesktopView.swift`): container layer, aspect-fit like the image
  (`contentsGravity = .resizeAspect`), its own display link, re-layout on bounds changes
  (rotation, keyboard), pause on `willResignActive`, resume on `didBecomeActive`.
- **Debug verification from the Mac** (`-wine-shot` only sees the bitmap compositor): the app
  logs per surface `vulkan: surface N first frame ...`, `vulkan: surface N frame F, X fps,
  drawable WxH` every 60 frames, `shown/hidden`, `at x,y WxH`, `destroyed after F frames`; with
  `-wine-env=WINIOS_VK_READBACK=N` every Nth presented drawable is copied back after it was on
  screen (`addPresentedHandler`) and logged as `vulkan: surface N readback frame F WxH bgra8 crc
  0x... mean b,g,r B,G,R lit P%` (drawables are made non-framebuffer-only for that).
- **wined3d**: "auto" renderer is Vulkan under `__WINIOS__`; `WINE_D3D_CONFIG=renderer=no3d` (or
  the `HKCU\Software\Wine\Direct3D\renderer` value) still overrides. MoltenVK has no geometry
  shaders, pipeline statistics or cull distances, which capped wined3d at feature level 9_3; on
  iOS it now reports 10_0 to 11_0 anyway (logged once as `err:winediag:... Device lacks
  geometryShader ...`), `WINIOS_D3D_STRICT=1` restores the strict check.
- **No JIT needed for graphics**: MoltenVK translates SPIR-V to MSL source and Metal compiles it in
  a system service; no executable memory is created in the app. To be confirmed with the
  `--no-debugger` runs below.

## 3. What exists

### MoltenVK
- `scripts/bootstrap-moltenvk.sh [--macos] [--force]`: downloads the official release
  `MoltenVK-ios.tar` of tag **v1.4.2** (2026-07-24) from
  `github.com/KhronosGroup/MoltenVK/releases`, checks SHA-256
  `b5d947b1660e6e9fed40b9cd2387e160aaab9e80b775c0cef7e14059405178c1`, unpacks to `vendor/MoltenVK/`:
  `ios/MoltenVK.xcframework` (dynamic framework, ios-arm64 only: the release has no simulator
  slice), `ios/libMoltenVK.a` (static, unused), `include/`, `LICENSE`, `VERSION`.
  `--macos` adds `macos/libMoltenVK.dylib` (SHA-256 of `MoltenVK-macos.tar`
  `f95765a6229cb7b915990a2890ce12ebe36a730b021545d3d52ae69ce4c4024e`) for tests on the Mac.
  Both are fetched in this checkout already.
- **Licence: Apache License 2.0** (`vendor/MoltenVK/LICENSE`). For the acknowledgements screen:
  "MoltenVK, Copyright The Brenwill Workshop Ltd. and contributors, Apache License 2.0". MoltenVK
  contains SPIRV-Cross (Apache-2.0), SPIRV-Tools (Apache-2.0), glslang parts and the Vulkan
  headers (Apache-2.0 / MIT). Not added to `AcknowledgementsView.swift` yet (section 4).
- Why the dynamic framework and not the static library: Wine's `win32u.so` loads the Vulkan
  library with `dlopen()` and looks `vkGetInstanceProcAddr` up in it. A framework in
  `WiniOS.app/Frameworks/` is found through the app's `@executable_path/Frameworks` run path, is
  signed like every other embedded framework (Sideloadly re-signs it), and the app binary does
  not have to export Vulkan symbols.
- JIT: MoltenVK translates SPIR-V to Metal Shading Language source and hands it to Metal, which
  compiles it in a system service. No executable memory is created in the app (to be confirmed
  on the device with the no-debugger run of `vktri`).

### Wine (worktree `vendor/wine-graphics`, branch `winios/graphics`, from `winios/apps` af60c16)

| Commit | What |
|---|---|
| d75a094 | `WINIOS: configure: Load MoltenVK by name on iOS (work in progress).` `configure.ac` + regenerated `configure`: with `--enable-winios` and Vulkan not disabled, `SONAME_LIBVULKAN` = `@rpath/MoltenVK.framework/MoltenVK`; no link-time check |
| 59b5ce8 | `WINIOS: wineuikit.drv: Vulkan surfaces on CAMetalLayers of the app (VK_EXT_metal_surface).` New `vulkan.c`; `init.c` (`__wine_uikit_set_host` takes shorter tables, `pCreateClientSurface`, `pVulkanInit`), `uikitdrv.h`, `Makefile.in` (+`vulkan.c`), `window.c` (+`uikit_get_visible_rect`, outside the input section), `include/wine/winios_display.h` (+4 functions, additions only) |
| 55ab909 | `WINIOS: wined3d: Use the Vulkan renderer by default on iOS.` (`wined3d_main.c`, `directx.c`) |
| 21598eb | `WINIOS: wined3d: Report feature level 10 and up without geometry shaders on MoltenVK.` (`adapter_vk.c`, `WINIOS_D3D_STRICT=1` turns it off) |
| c9643ff | `WINIOS: wineuikit.drv: Hide a Vulkan layer while a window above it overlaps it.` (`window.c` +`uikit_is_covered`, outside the input section; `vulkan.c`) |
| fe44ed8 | `WINIOS: win32u: Load the display driver before the Vulkan initialisation, not from inside it.` (`vulkan.c`, `d3dkmt.c`; the "Vulkan before any window" deadlock) |
| 70ae254 | `WINIOS: wined3d: Don't report missing state table entries of FFP render states with FFP through HLSL.` (`ffp_gl.c`) |
| dc03cce | `WINIOS: wineuikit.drv: Name the GPU after the Vulkan device.` (`init.c`: GPU "Wine Adapter", win32u substitutes the Vulkan device name) |

Branch **`winios/graphics2`** (from `winios/apps` 3be16cf, which already contains the commits above as
8e6a5d3..cf972d3):

| Commit | What |
|---|---|
| 7f7c465 | `WINIOS: include: Give ReadAcquire/WriteRelease their barriers on ARM64EC.` (`include/winnt.h`; the CSMT "Invalid opcode" hang, see section 1) |

Merge notes: Input-System (`winios/input`) also edits `wineuikit.drv/init.c` (driver function
table), `uikitdrv.h` and `Makefile.in` (adds `input.c` next to where this adds `vulkan.c`):
expect small textual conflicts there, no logical ones. Merge `winios_display.h` together with
the app's copy (the stage check accepts an app header that only adds to the tree's).

Build (paths absolute; the script changes directory first):
```
WINE_SRC=$PWD/vendor/wine-graphics WINE_OUT=$PWD/build/wine-ios-graphics scripts/build-wine-ios.sh -j4
```
`build/wine-ios-graphics` is an APFS clone of `build/wine-ios` (3.4 GB); it is now fully built from
`winios/graphics2` at 7f7c465 (full rebuild, 21:05; `dlls/wined3d/arm64ec-windows/cs.o` now has
`ldar`/`stlr` like the aarch64 one, before it had none). The worktree is checked out at `winios/graphics2`.

### App (main repository, not committed: rules)
- `App/Runtime/wi_vulkan.h`, `wi_vulkan.m` (new), `App/Views/MetalLayerHost.swift` (new),
  `App/Runtime/WiniOS-Bridging-Header.h` (+1 include), `App/Runtime/wi_display.c` (host table +3 lines),
  `App/Views/DesktopView.swift` (+1 line), `App/Runtime/winios_display.h` (copy of the Wine header,
  first two comment lines kept), `project.yml` (run-script phase "Embed MoltenVK": copies
  `vendor/MoltenVK/ios/MoltenVK.xcframework/ios-arm64/MoltenVK.framework` to `WiniOS.app/Frameworks`
  and signs it, device builds only; without `vendor/MoltenVK` the app builds as before).
- App build check (without installing):
  `xcodegen generate && xcodebuild -project WiniOS.xcodeproj -scheme WiniOS -configuration Debug -destination generic/platform=iOS -derivedDataPath build/DD-graphics -allowProvisioningUpdates DEVELOPMENT_TEAM=46656N78RW CODE_SIGN_STYLE=Automatic WINIOS_ENTITLEMENTS=App/Resources/WiniOS-FreeTeam.entitlements WINIOS_BUNDLE_ID=dev.winios.app.46656N78RW build`.
  At 18:40 the shared tree did not compile because of another workstream's half-done edit
  (`App/Runtime/Runtime.swift:154: argument 'wineOwn' must precede argument 'dotNet'`), so the
  check was run on a snapshot: `git archive HEAD App project.yml` + this workstream's files on top
  (in the scratch directory), same command, same derived data: **BUILD SUCCEEDED**.

### Tests
- `tests/gfx-host/run.sh`: the app core with MoltenVK for macOS, the Mac playing driver and
  program (`metal_host_test.m`). Checks frames, read-back checksum, pause, resize, DPI scaling
  (swapchain 400x300 shown at 800x600: 0 `VK_SUBOPTIMAL_KHR`; without the
  `naturalDrawableSizeMVK` override in `wi_vulkan.m` 241 of 242 calls were suboptimal), destroy.
  Last result: PASSED (both runs, plain and `WINIOS_VK_READBACK=30`).
- `tests/pe-gfx/build.sh [--mac]`: `vkinfo`, `vktri`, `d3d11tri`, `d3d9tri` as `-x86_64.exe` and
  `-aarch64.exe` (aarch64 with 64 KB section alignment: signed-code staging, no debugger needed),
  `--mac` adds `build/vkinfo-mac`. Shaders: `shaders/vktri.{vert,frag}` compiled with `glslc`
  (Homebrew shaderc) into committed `.inc` files. All print `[name] ...` lines to stdout and end
  with `[name] ok, N frames, X fps` or `[name] FAIL <call>: <error>`; `GFX_FRAMES` (default 300).
  - `vkinfo`: instance/device versions, driver, limits, core/1.1/1.2/1.3 features, robustness2,
    transform feedback, ~50 extensions used by wined3d/DXVK/VKD3D-Proton (yes / MISSING), all
    device extensions, memory heaps, BC/D24S8/... formats.
  - `vktri`: Vulkan spinning triangle (push constants), swapchain recreation on resize.
    `GFX_EARLY=1`: Vulkan instance and device enumeration before the window exists.
  - `d3d11tri`: `D3D11CreateDeviceAndSwapChain` (FL 11_0 down to 9_1, `GFX_D3D11_FL=10_0` caps it;
    `GFX_EARLY=1` first creates and releases a D3D11 device with no window),
    logs feature level and adapter name, HLSL compiled at run time by `d3dcompiler_47`.
  - `texstream` (x86_64 reproduces the ARM64EC CSMT bug, aarch64 is the control): SDL's streaming-
    texture pattern in D3D11 then D3D9, texture growing to 2560x1440, watchdog; `GFX_API=d3d11|d3d9|both`,
    `GFX_FRAMES` per API (default 600).
  - `d3d9tri`: fixed function only (FVF XYZ|DIFFUSE, world transform, no lighting): wined3d's
    Vulkan renderer emulates it with generated HLSL (`ffp_hlsl`). Logs adapter identifier and caps.
- Staged into `wine/tests/` by `stage-wine-runtime.sh --gui/--apps`.

## 4. Files changed in the main repository

| File | Shared? | Change |
|---|---|---|
| `scripts/bootstrap-moltenvk.sh` | new | fetches MoltenVK 1.4.2 (iOS framework; `--macos` dylib) with SHA-256 |
| `scripts/build-wine-ios.sh` | **shared** | `--with-vulkan` only when the tree's `configure` knows MoltenVK (earlier session; other trees unchanged) |
| `scripts/stage-wine-runtime.sh` | **shared** (edited by tmp + `mv`) | (1) header check compares with the committed header of the tree `$WB` was built from (its Makefile `srcdir`), and accepts an app header that only adds lines ("note: ... (compatible)"); (2) one line: `graphics.txt` joins the `--apps` set when `$WB/include/config.h` mentions MoltenVK; (3) `tests/pe-gfx/build/*.exe` in the GUI test-program loop |
| `scripts/dll-sets/graphics.txt` | new | the Direct3D/Vulkan DLL set |
| `project.yml` | **shared** | run-script phase "Embed MoltenVK" (17 lines) |
| `App/Runtime/winios_display.h` | **shared** (owned by this workstream) | +4 host functions, `WINIOS_DISPLAY_HOST_SIZE_V1`, `WINIOS_DISPLAY_HOST_HAS` |
| `App/Runtime/wi_display.c` | **shared** | +include, +3 lines in the host table |
| `App/Runtime/WiniOS-Bridging-Header.h` | **shared** | +`#include "wi_vulkan.h"` |
| `App/Views/DesktopView.swift` | **shared** | +1 line `MetalLayerHost.attach(to: self)` in `WineDesktopUIView.init` |
| `App/Runtime/wi_vulkan.h`, `App/Runtime/wi_vulkan.m` | new | Metal layer host core |
| `App/Views/MetalLayerHost.swift` | new | UIKit part |
| `tests/gfx-host/run.sh`, `tests/gfx-host/metal_host_test.m` | new | Mac test of the core |
| `tests/pe-gfx/*` (`build.sh`, `gfxtest.h`, `vkinfo.c`, `vktri.c`, `d3d11tri.c`, `d3d9tri.c`, `texstream.c`, `shaders/*`) | new | Windows test programs |
| `docs/m4/graphics.md`, `docs/m4/graphics-vkinfo-mac.txt` | new | this file, Mac `vkinfo` output |

Not done: MoltenVK in `AcknowledgementsView.swift` (text: "MoltenVK, Copyright The Brenwill
Workshop Ltd. and contributors, Apache License 2.0; contains SPIRV-Cross and SPIRV-Tools
(Apache-2.0) and the Vulkan headers (Apache-2.0 / MIT)"); the stage scripts bundle the Apache
text only inside the framework (`vendor/MoltenVK/LICENSE` is not copied).

## 5. Device test commands (main session)

### Re-test of the CSMT fix (branch `winios/graphics2` = `winios/apps` + 7f7c465)
```
# build/wine-ios-graphics now builds vendor/wine-graphics at winios/graphics2 (full rebuild done)
tests/pe-gfx/build.sh
U=00008160-001529522180000A; B=dev.winios.app.46656N78RW
# (to see the bug reproduced without Doom, stage build/wine-ios (merged winios/apps, before the fix)
#  the same way once: texstream-x86_64 should end with "[texstream] FAIL hang: ...")
P=(-wine-hello -wine-gui -wine-exe=texstream-x86_64.exe -wine-env=GFX_FRAMES=600 -wine-timeout=180)
WINE_BUILD=$PWD/build/wine-ios-graphics scripts/stage-all.sh --x64 --apps
scripts/device-build.sh $U 46656N78RW
scripts/device-jit-test.sh $U $B "${P[@]}"                          # x64 + JIT
scripts/device-jit-test.sh $U $B --no-debugger "${P[@]}"            # x64 interpreter (slow, longer timeout if needed)
P=(-wine-hello -wine-gui -wine-exe=texstream-aarch64.exe -wine-env=GFX_FRAMES=600 -wine-timeout=120)
scripts/device-jit-test.sh $U $B --no-debugger "${P[@]}"            # control: aarch64 view
# CSMT cost/benefit, same program with CSMT off:
P=(-wine-hello -wine-gui -wine-exe=texstream-x86_64.exe -wine-env=GFX_FRAMES=600 -wine-env=WINE_D3D_CONFIG=csmt=0 -wine-timeout=180)
scripts/device-jit-test.sh $U $B "${P[@]}"
# the game (CSMT on, as the bottle had it before the csmt=0 workaround: remove that registry value)
P=(-run-bottle=games '-run-exe=Programs\doom\crispy-doom.exe' '-run-args=-iwad freedoom2.wad -timedemo demo1' -run-screen=fit-landscape)
scripts/device-jit-test.sh $U $B "${P[@]}"
```
Expected for texstream: `d3d11: frame 0, texture 320x200 ...` up to `2560x1440`, the same for
`d3d9`, `frame N, X fps` lines, no `err:d3d:wined3d_cs_execute_next Invalid opcode`, last line
`[texstream] ok, 1200 frames, X fps`. Crispy Doom: the timed demo completes with CSMT on
(compare with 112.6 fps with csmt=0). If it still fails with CSMT on, the fallback is a
one-line default `cs_multithreaded = 0` under `__WINIOS__` in `wined3d_main.c` (not made).

### Re-test after fe44ed8 / 70ae254 / dc03cce (the "before any window" fix)
```
WINE_SRC=$PWD/vendor/wine-graphics WINE_OUT=$PWD/build/wine-ios-graphics scripts/build-wine-ios.sh -j4   # already built at dc03cce
tests/pe-gfx/build.sh                                                                                 # already built (GFX_EARLY variants)
WINE_BUILD=$PWD/build/wine-ios-graphics scripts/stage-all.sh --x64 --apps
scripts/device-build.sh 00008160-001529522180000A 46656N78RW
U=00008160-001529522180000A; B=dev.winios.app.46656N78RW
P=(-wine-hello -wine-gui -wine-exe=vkinfo-aarch64.exe -wine-timeout=60)
scripts/device-jit-test.sh $U $B --no-debugger "${P[@]}"
P=(-wine-hello -wine-gui -wine-exe=vktri-aarch64.exe -wine-env=GFX_EARLY=1 -wine-env=GFX_FRAMES=300 -wine-env=WINIOS_VK_READBACK=120 -wine-timeout=60)
scripts/device-jit-test.sh $U $B --no-debugger "${P[@]}"
P=(-wine-hello -wine-gui -wine-exe=d3d11tri-aarch64.exe -wine-env=GFX_EARLY=1 -wine-env=GFX_FRAMES=300 -wine-env=WINIOS_VK_READBACK=120 -wine-timeout=60)
scripts/device-jit-test.sh $U $B --no-debugger "${P[@]}"
# regression: the window-first runs that passed, and the D3D9 one (no validate_state_table lines expected)
P=(-wine-hello -wine-gui -wine-exe=d3d9tri-aarch64.exe -wine-env=GFX_FRAMES=300 -wine-timeout=60)
scripts/device-jit-test.sh $U $B --no-debugger "${P[@]}"
```
Expected:
- vkinfo: `[vkinfo] instance: Vulkan 1.x...`, `[vkinfo] device 0: Apple A.. GPU, Vulkan 1.x.y, driver MoltenVK 1.4.2 ...`
  (the device name is MoltenVK's, not "UIKit"), feature/extension lines, last line
  `[vkinfo] ok, <GPU>, Vulkan 1.x.y, N device extensions`; no `desktop thread did not come up`.
  Copy its output into section 7.
- vktri early: `[vktri] early: Vulkan instance and 1 device(s) before any window`, then as before,
  `[vktri] ok, 300 frames, ~120 fps`.
- d3d11tri early: `[d3d11tri] early: D3D11 device (feature level 11_0) before any window, N ms`, then
  `device created ... adapter "<the GPU's Vulkan name>"` (was "UIKit"), `[d3d11tri] ok, 300 frames`.
- d3d9tri: `[d3d9tri] adapter "<GPU name>"`, no `err:d3d:validate_state_table` lines, `ok`.

```
# once: MoltenVK, Wine with Vulkan, test programs
scripts/bootstrap-moltenvk.sh
WINE_SRC=$PWD/vendor/wine-graphics WINE_OUT=$PWD/build/wine-ios-graphics scripts/build-wine-ios.sh -j4
tests/pe-gfx/build.sh
# stage this build (Wine runtime + fonts + signed code), build and install the app
WINE_BUILD=$PWD/build/wine-ios-graphics scripts/stage-all.sh --x64 --apps
scripts/device-build.sh 00008160-001529522180000A 46656N78RW
```
Expect from staging: `apps: wined3d.so`, `apps: winevulkan.so`, `apps: opengl32.so`, no
`WARNING` about `winios_display.h`. Expect from the build: `Embed MoltenVK` ran (the app has
`Frameworks/MoltenVK.framework`).

Then, one at a time (zsh: keep the arguments in an array). `--no-debugger` first: it also shows
that MoltenVK needs no JIT (the aarch64 programs and Wine's DLLs run from signed code).

```
U=00008160-001529522180000A; B=dev.winios.app.46656N78RW
P=(-wine-hello -wine-gui -wine-exe=vkinfo-aarch64.exe -wine-timeout=60)
scripts/device-jit-test.sh $U $B --no-debugger "${P[@]}"
P=(-wine-hello -wine-gui -wine-exe=vktri-aarch64.exe -wine-env=GFX_FRAMES=600 -wine-env=WINIOS_VK_READBACK=120 -wine-shot=8 -wine-timeout=90)
scripts/device-jit-test.sh $U $B --no-debugger "${P[@]}"
P=(-wine-hello -wine-gui -wine-exe=d3d11tri-aarch64.exe -wine-env=GFX_FRAMES=600 -wine-env=WINIOS_VK_READBACK=120 -wine-timeout=120)
scripts/device-jit-test.sh $U $B --no-debugger "${P[@]}"
P=(-wine-hello -wine-gui -wine-exe=d3d9tri-aarch64.exe -wine-env=GFX_FRAMES=600 -wine-env=WINIOS_VK_READBACK=120 -wine-timeout=120)
scripts/device-jit-test.sh $U $B --no-debugger "${P[@]}"
# x86-64 versions (box64ec; with lldb = JIT for speed, or --no-debugger = interpreter):
P=(-wine-hello -wine-gui -wine-exe=vktri-x86_64.exe -wine-env=GFX_FRAMES=300 -wine-env=WINIOS_VK_READBACK=60 -wine-timeout=180)
scripts/device-jit-test.sh $U $B "${P[@]}"
```
Output: `build/wine.log`. Lines to expect (vktri):
```
[winios ...] vulkan: surface 1: Metal layer for hwnd 0x... (read-back on)
[winios ...] vulkan: surface 1 at X,Y 640x480          (x2 at 200 % if the program is DPI-unaware)
[vktri] device: Apple A.. GPU, Vulkan 1.4.x
[vktri] pipeline created in N ms
[vktri] swapchain 640x480, 3 images, format 44
[winios ...] vulkan: surface 1 first frame 0.0xx s after creation, drawable 640x480
[winios ...] vulkan: surface 1 shown
[vktri] frame 60, 60.0 fps   ... every 60 frames
[winios ...] vulkan: surface 1 frame 60, 60.0 fps, drawable 640x480
[winios ...] vulkan: surface 1 readback frame 120 640x480 bgra8 crc 0x... mean b,g,r ~45,28,27 lit 100.0%
[vktri] ok, 600 frames, 60.0 fps
[winios ...] vulkan: surface 1 destroyed after 600 frames
```
A triangle on a dark blue background: `mean` is the clear colour (b,g,r 31,13,13) plus about
13 % of triangle (estimate ~45,28,27 for 640x480; it changes a little with the angle); a black or
all-clear image gives exactly 0,0,0 or 31,13,13 (`lit` counts pixels with b+g+r > 24, so the
background counts as lit). d3d11tri adds `[d3d11tri] device created in N
ms: feature level 11_0 (or 10_x), adapter "..."` and `err:winediag:winios_relax_feature_level
Device lacks geometryShader pipelineStatisticsQuery shaderCullDistance: ...`. d3d9tri adds
`[d3d9tri] adapter "...", caps: vertex shader 3.0, pixel shader 3.0 ...`. vkinfo ends with
`[vkinfo] ok, <GPU>, Vulkan 1.x.y, N device extensions`: copy its output into section 7 (the
Mac numbers there are from an M2 Pro, the phone's may differ).

If nothing shows but frames are counted: `-winedebug=+vulkan,+uikit` (driver: `vulkan.c` TRACEs
`layer ... rect ... visible`). If `vkCreateWin32SurfaceKHR` fails or Vulkan has no devices: look
for `Failed to load @rpath/MoltenVK.framework/MoltenVK` in the log (dyld) and check
`WiniOS.app/Frameworks/MoltenVK.framework` in the built app. Fallbacks to narrow problems down:
`-wine-env=WINE_D3D_CONFIG=renderer=no3d` (Direct3D off), `-wine-env=WINIOS_D3D_STRICT=1`
(feature level 9_3), `-wine-env=MVK_CONFIG_LOG_LEVEL=3` (MoltenVK info log).

Not covered by these runs and to watch by hand: the layer's place while the on-screen keyboard
slides the desktop and after a rotation; going to the background and back during `vktri` (log:
`vulkan: rendering paused (app not active)` / `resumed`, the program must continue).

## 6. Open problems

| # | Problem | Note |
|---|---|---|
| 1 | Ran on the phone (window first: PASS); "Vulkan/D3D before any window" fixed in fe44ed8 but not run yet | re-test in section 5; a Mac run of the whole path needs a host Wine with Vulkan (the host build `build/wine-host-fonts` is `--without-vulkan`; a clone reconfigured `--with-vulkan` against `vendor/MoltenVK/macos` would do it: not done, it is another 3.4 GB build dir) |
| 2 | Vulkan layers are above every bitmap window | c9643ff hides the layer while a visible window above the Vulkan window overlaps its client area (checked at every present), so a dialog or menu shows, over the game window's bitmap (usually black). Better later: show bitmap windows that are above in a layer on top of the Vulkan layer |
| 3 | Only the first frame of a size change can be off | MoltenVK no longer reports size mismatches (`naturalDrawableSizeMVK`); Wine reports resizes from the client rectangle. A size change shows the old drawable stretched for a frame |
| 4 | Feature level 10/11 is reported without geometry shaders | a program that creates a geometry shader, uses stream output or pipeline-statistics queries fails at that call (stream output: no `VK_EXT_transform_feedback` on MoltenVK) |
| 5 | Background | rendering threads wait in `nextDrawable` while the app is inactive; a frame already submitted can still reach the GPU after `willResignActive` (iOS logs a GPU-in-background error for it, not fatal in general) |
| 6 | `d3d8` | not built for 64-bit Windows by Wine (i386 only); 64-bit D3D8 programs do not exist in practice, 32-bit ones wait for WoW64 |
| 7 | Exclusive fullscreen / display modes | the driver has one mode (the desktop size); `ChangeDisplaySettings` succeeds without change. Games that switch to 640x480 fullscreen get a desktop-sized window; untested |
| 8 | Memory | MoltenVK + Metal shader compilation on a 6 GB phone; not measured |

## 7. What wined3d's Vulkan renderer, DXVK and vkd3d can do here (step 6)

Evidence: Wine 12.0-rc3 sources (`dlls/wined3d/adapter_vk.c`), DXVK v3.2.1 sources
(`src/dxvk/dxvk_device_info.cpp`, fetched 2026-12-21), MoltenVK 1.4.2 on an M2 Pro
(`docs/m4/graphics-vkinfo-mac.txt`). The phone's `vkinfo` is still to be run; Apple GPUs of the
same family report the same feature set in MoltenVK, so differences are expected in limits only.

MoltenVK 1.4.2 (M2 Pro): Vulkan 1.4, 130 device extensions. **Missing**: `geometryShader`,
`pipelineStatisticsQuery`, `shaderCullDistance`, `logicOp`, `shaderFloat64`, `depthBounds`,
`wideLines`, `variableMultisampleRate`, `samplerFilterMinmax`, robustness2 `robustBufferAccess2`
and `nullDescriptor`, `VK_EXT_transform_feedback`, `VK_EXT_depth_clip_enable`,
`VK_EXT_custom_border_color`, `VK_EXT_graphics_pipeline_library`, `VK_KHR_pipeline_library`,
`VK_EXT_mutable_descriptor_type`, `VK_EXT_descriptor_buffer`, `VK_KHR_draw_indirect_count`,
D24S8. Present: tessellation, BC formats, `dualSrcBlend`, `depthClamp`, `multiDrawIndirect`,
dynamic rendering, synchronization2, timeline semaphores, buffer device address, descriptor
indexing, extended dynamic state 1-3, maintenance5/6.

**wined3d (Vulkan renderer)**
- Feature level from caps (`feature_level_from_caps`): 10_0 needs geometry shaders, pipeline
  statistics and cull distances, so MoltenVK gets **9_3** unpatched. Commit 21598eb reports 10_0
  to 11_0 without them (11_0 also needs tessellation + SM5, which MoltenVK has).
- Direct3D 9 fixed function: implemented for Vulkan through generated HLSL (`ffp_hlsl = true` in
  `adapter_vk.c`), so `d3d9tri` should draw; old programs mixing FFP and shaders are less tested
  upstream than on OpenGL.
- D3D8: no 64-bit d3d8 in Wine. ddraw (64-bit) is built and staged; its 3D (D3D7 and older) goes
  through wined3d FFP like D3D9.
- Stream output (D3D10/11 SO) needs `VK_EXT_transform_feedback`: missing on MoltenVK, so SO fails.
- Upstream Wine treats the Vulkan renderer as less complete and slower than its OpenGL renderer
  (no OpenGL on iOS here, so it is the only option).

**DXVK**: cannot run on MoltenVK. DXVK 3.2.1 refuses a device that lacks any feature it marks
required (`checkDeviceCompatibility`); MoltenVK lacks these required ones: `geometryShader`,
`shaderCullDistance`, `depthClipEnable` (`VK_EXT_depth_clip_enable`), robustness2
`robustBufferAccess2` and `nullDescriptor`. Patching DXVK around Metal's missing geometry
shaders and transform feedback is a fork (the macOS forks of DXVK 1.10 for MoltenVK show the
size of that job), not integration. ARM64EC: DXVK is C++ built with meson for mingw; llvm-mingw
can target arm64ec, so an ARM64EC build (native DXVK for x64 games) is plausible but was not
tried, since it would not get past device creation. **Not built**.

**D3D12**: Wine's `d3d12.dll` uses vkd3d (staged, untested). vkd3d needs Vulkan 1.1+ and uses
descriptor indexing (present). VKD3D-Proton needs `VK_EXT_mutable_descriptor_type` (missing),
`VK_KHR_draw_indirect_count`/`drawIndirectCount` and robustness2 `nullDescriptor` (missing):
not usable on MoltenVK. Wine's vkd3d is the one to try.

**Recommendation**
1. Keep wined3d's Vulkan renderer as the default (this branch) and test `d3d11tri`/`d3d9tri` on
   the phone; fix what breaks there first.
2. For the test game: FNA3D has a Vulkan backend (`FNA3D_FORCE_DRIVER=Vulkan`) and newer FNA3D an
   SDL_GPU backend (Vulkan on Windows). Through `vulkan-1.dll` -> winevulkan -> MoltenVK this skips
   wined3d entirely and is the shortest path to a GPU-drawn FNA game. FNA3D's D3D11 backend asks
   for feature level 10_0 or higher, which needs 21598eb on top of wined3d. Note the hand-over's
   finding that the Steam Windows build of Celeste is 32-bit XNA, not FNA: a 64-bit FNA build is
   needed for the 64-bit path.
3. Not DXVK, not VKD3D-Proton (MoltenVK lacks required features, see above). If wined3d's
   Vulkan renderer proves too slow or incomplete, the next step is a Direct3D -> Metal layer such
   as DXMT (D3D11 on Metal, built for Wine on macOS) rather than DXVK; evaluate its licence and
   whether it builds for iOS (it uses Metal directly, so no MoltenVK limits).

## 8. Next steps, in order

1. Main session: the re-test at the top of section 5 (vkinfo and the `GFX_EARLY` variants).
   Paste `vkinfo` into section 7.
2. Fix what the phone shows (likely candidates: layer placement at 200 % DPI, the
   `VK_KHR_win32_surface` mapping if the instance lacks `VK_EXT_metal_surface`, wined3d Vulkan
   start-up on MoltenVK).
3. Open problem 2, the better way (bitmap windows above a Vulkan window in a layer on top).
4. MoltenVK in the acknowledgements screen.
5. A Mac run of the whole Windows path (host Wine with Vulkan), if a phone is not at hand.
6. FNA3D Vulkan with a 64-bit FNA test program.

## Format lists for render targets on the phone (2026-12-23, iPhone 18 Pro)

Deepest Sword's title, `WINIOS_GFX_LOG=1`, three starts each way in turn, both at 60 fps:

| | GPU time per frame |
|---|---|
| any view format (`WINIOS_NO_FORMAT_LIST=1`, as before) | 1.19 to 1.21 ms |
| listed formats (default now) | 1.02 ms (about 15 % less) |

`viewformats-x86_64.exe` (tests/pe-winefix): 0 failures both ways. `WINIOS_MAX_FPS=30` holds 30.0 fps.
