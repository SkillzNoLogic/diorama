# M4 graphics: Vulkan through MoltenVK, Direct3D on the GPU

Workstream Graphics-Vulkan of `docs/m4/plan.md`. Goal: Windows Direct3D -> Wine's Direct3D ->
Vulkan -> MoltenVK -> Metal -> the iPhone's GPU. The bitmap compositor of `wineuikit.drv`
stays as it is for ordinary programs.

**This file is the hand-over.** It is updated after every finished step. Last update:
2026-12-21, checkpoint 1 (early: steps 1 and the build switch are done, the driver is not
written yet).

## 1. State

| Step | What | State | Verified how |
|---|---|---|---|
| 1 | MoltenVK 1.4.2 for iOS pinned and fetched (`scripts/bootstrap-moltenvk.sh`, `vendor/MoltenVK`) | done | script run; SHA-256 matches the digests GitHub publishes; framework is arm64, iOS 15.0+, install name `@rpath/MoltenVK.framework/MoltenVK`, exports `vkGetInstanceProcAddr` and `vkCreateMetalSurfaceEXT` |
| 1 | Wine finds it: `SONAME_LIBVULKAN` on iOS | done in `winios/graphics` | configure run in `build/wine-ios-graphics`: `include/config.h` has `#define SONAME_LIBVULKAN "@rpath/MoltenVK.framework/MoltenVK"`. **Not compiled yet** |
| 1 | Embedding MoltenVK in the app (`project.yml`) | not started | |
| 2 | Vulkan driver functions in `wineuikit.drv` (`vulkan.c`), `winios_display.h` extension | not started (design in §4) | |
| 3 | App side: Metal layer host | not started (design in §4) | |
| 4 | Test programs `tests/pe-gfx/` | not started | |
| 5 | wined3d Vulkan renderer as iOS default, `scripts/dll-sets/graphics.txt` | not started | |
| 6 | DXVK / vkd3d evaluation | not started | |

Nothing has run on a device. Nothing has run on the Mac yet either.

## 2. What exists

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
  headers (Apache-2.0 / MIT). Not added to `AcknowledgementsView.swift` yet.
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

Build directory `build/wine-ios-graphics`: an APFS clone (`cp -Rc`) of `build/wine-ios` made
2026-12-21, source file times in the worktree set to those of `vendor/wine` so that only what
differs is rebuilt, then configured with the script (below). `make` has not been run in it yet.

```
WINE_SRC=$PWD/vendor/wine-graphics WINE_OUT=$PWD/build/wine-ios-graphics scripts/build-wine-ios.sh -j4
```
(The paths must be absolute: the script changes into the build directory before it uses `WINE_SRC`.)

## 3. Files changed in the main repository

| File | Shared? | Change |
|---|---|---|
| `scripts/bootstrap-moltenvk.sh` | new | fetches MoltenVK (above) |
| `scripts/build-wine-ios.sh` | **shared** | `--without-vulkan` became `"${VK_ARG}"`: `--with-vulkan` only when the tree's `configure` contains `MoltenVK.framework` (branch `winios/graphics`), otherwise `--without-vulkan` as before. Other branches get the same configure line as before |
| `docs/m4/graphics.md` | new | this file |

Not touched yet: `project.yml`, `winios_display.h`, `wi_display.c`, `DesktopView.swift`, the stage scripts.

## 4. Design for the next steps (what was found in the code)

How Vulkan works in Wine 12.0-rc3 (`dlls/win32u/vulkan.c`, `dlls/win32u/window.c`,
`include/wine/vulkan_driver.h`, `include/wine/gdi_driver.h`; model: `dlls/winemac.drv/vulkan.c`
and the client surface part of `dlls/winemac.drv/window.c`):

- `win32u.so` `dlopen`s `SONAME_LIBVULKAN` and owns surfaces, swapchains and present. A display
  driver provides only:
  - `pVulkanInit(version, vulkan_handle, &driver_funcs)` with `struct vulkan_driver_funcs`:
    `p_vulkan_surface_create(client_surface, instance, &VkSurfaceKHR)`,
    `p_get_physical_device_presentation_support`, `p_map_instance_extensions` (maps
    `VK_KHR_win32_surface` to the host extension: here `VK_EXT_metal_surface`),
    `p_map_device_extensions`;
  - `pCreateClientSurface(hwnd, format, raw)` returning a `struct client_surface` with
    `destroy`, `detach`, `update` (window moved / resized: `monitor_rect` is the client area
    relative to the top-level window's visible rect), `present` (after every `vkQueuePresentKHR`).
    All four are called with win32u's `surfaces_lock` held.
- win32u forces the surface capabilities' extent to the window's client rectangle and returns
  `VK_SUBOPTIMAL_KHR` when the swapchain size differs from it, so a resize is: `update` tells
  the app the new rectangle, the program recreates its swapchain, MoltenVK sets the layer's
  `drawableSize` from the swapchain extent.
- Without a driver function win32u uses `VK_EXT_headless_surface` (MoltenVK has it): rendering
  works, nothing is shown.

Planned (not written):

- `winios_display.h`: version stays 1, the struct grows (`size` tells): new optional host
  functions `metal_surface_create(id, hwnd) -> CAMetalLayer*`, `metal_surface_update(id, rect on
  the desktop, visible)`, `metal_surface_presented(id)` (frame counter; the app may hold the
  rendering thread here while it is in the background), `metal_surface_destroy(id)`.
  `__wine_uikit_set_host` must accept the old, shorter struct (today it rejects `size <
  sizeof`), so an app built with the old header keeps working, and an old driver accepts the
  longer struct already.
- App: one standalone `CAMetalLayer` per Vulkan surface (no view of its own, so MoltenVK needs
  nothing from the main thread), added as a sublayer of the desktop view's layer above the
  bitmap, frame = client rectangle mapped through the same aspect-fit as the bitmap, hidden until
  the first frame. Core in C/Objective-C (`App/Runtime/wi_vulkan.*`, usable from a Mac test),
  UIKit part in `App/Views/MetalLayerHost.swift`, one or two lines in `DesktopView.swift`.
  First supported case: one top-level window; the layer is above all bitmap windows (a dialog
  over the game is hidden behind it): to be said in the report.
- `scripts/stage-wine-runtime.sh` compares `App/Runtime/winios_display.h` with
  `vendor/wine/include/wine/winios_display.h` (the main checkout, not the build that is staged)
  and `stage-all.sh` fails on a difference. Once the header is extended this needs the smallest
  possible change there (compare with the header of the tree the staged build was made from).
  **Until `winios/graphics` is merged, a changed app header makes `stage-all.sh` of other
  branches end with the header error**: plan the merge of the header first.
- Mac test path found: `tests/pe-gui/host/run-wine.sh` runs the real driver under a macOS Wine
  (`build/wine-host-fonts`, built with `-D__WINIOS__`) with ARM64 Windows programs. The same can
  run `vktri` / `d3d11tri` against `vendor/MoltenVK/macos/libMoltenVK.dylib` with a clone of
  that build (`build/wine-host-graphics`): planned as `tests/gfx-host/run.sh`.
- wined3d: `dlls/wined3d/wined3d_main.c` `wined3d_get_renderer()` and `directx.c`
  `wined3d_adapter_create()` treat "auto" as OpenGL; the registry value
  `HKCU\Software\Wine\Direct3D\renderer` = `vulkan` selects Vulkan. Plan: "auto" = Vulkan under
  `__WINIOS__` (defined for the PE side too). `wined3d.dll` imports `opengl32.dll` statically,
  so `opengl32.dll` and `opengl32.so` have to be staged although OpenGL is not available.

## 5. Device test commands

None yet: there is nothing to stage. They will be listed here as the test programs appear
(`WINE_BUILD=build/wine-ios-graphics scripts/stage-all.sh --x64 --apps`, `scripts/device-build.sh`,
`scripts/device-jit-test.sh ... -wine-hello -wine-gui -wine-exe=vktri-aarch64.exe ...`).

## 6. Next steps, in order

1. `make` in `build/wine-ios-graphics` (win32u.so with Vulkan), check `winevulkan.so`, `win32u.so` link.
2. `winios_display.h` + `dlls/wineuikit.drv/vulkan.c`, commit.
3. App side + `project.yml` (embed MoltenVK.framework), `xcodebuild` with `-derivedDataPath build/DD-graphics`.
4. `tests/pe-gfx/` (vkinfo, vktri, d3d11tri, d3d9tri), Mac run under the host Wine.
5. wined3d default, `scripts/dll-sets/graphics.txt`, staging.
6. DXVK / vkd3d notes.
