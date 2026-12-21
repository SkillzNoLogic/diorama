# Frame pacing of Vulkan / Direct3D output (2026-12-21, workstream Frame-pacing)

Problem (`docs/IDEAS.md`, "Frame pacing of Vulkan/Direct3D output"): on the iPhone 18 Pro
(120 Hz ProMotion, iOS 27) Crispy Doom (SDL2 → D3D9 → wined3d → Vulkan → MoltenVK) presents
at exactly 30.0 fps, the Vulkan triangle (`vktri`) at 60. Doom ticks at 35 Hz, so it should
show 35 (or 60 uncapped), not 30. The phone was not available for this session: the cause
below comes from code reading, the phone logs already in `build/`, and Mac runs. Everything
is behind switches: **unset = exactly the old behaviour** (plus more log lines).

## 1. Suspected cause: two drawables for a 2-image swapchain

**Main suspect (strong evidence):** wined3d makes a **2-image** Vulkan swapchain for Doom,
MoltenVK gives the `CAMetalLayer` **2 drawables**, and on iOS a drawable comes back to the
pool only about two refresh periods after the *next* one was presented (the compositor
latches the new drawable at one vsync and releases the old one when the new one is on the
glass). With only two drawables every `nextDrawable` therefore waits until the previous frame
is on screen: one frame per **2 refresh periods** = 30 fps on a 60 Hz screen, whatever the
program does. Doom wants 28.6 ms per frame; the loop gets 33.3 ms per frame and never catches
up, so it locks at exactly 30.0. `vktri` asks for 3 images (minImageCount + 1), gets 3
drawables, and makes the full refresh rate (60).

Evidence:

1. Image counts, from the phone logs: Doom `[mvk-info] Created 2 swapchain images with size
   (2250, 960)` (every Doom log in `build/`, e.g. `build/wine.log`), `vktri` `swapchain
   640x480, 3 images` (graphics.md section 5).
2. Code. wined3d (`dlls/wined3d/swapchain.c`, `wined3d_swapchain_vk_create_vulkan_swapchain`):
   `image_count = desc->backbuffer_count` (1 for SDL's D3D9 renderer, also `d3d9tri`), raised
   to MoltenVK's `minImageCount` = 2. MoltenVK 1.4.2 (`MVKSwapchain.mm`, `initCAMetalLayer`):
   `mtlLayer.maximumDrawableCount = imgCnt`. MoltenVK takes the drawable lazily
   (`MVKPresentableSwapchainImage::getCAMetalDrawable`, when the copy into the swapchain image is
   encoded, i.e. in `vkQueueSubmit` on wined3d's CS thread with the default synchronous submits)
   and keeps it until that image is acquired again (`acquireAndSignalWhenAvailable` →
   `releaseMetalDrawable`). `vkAcquireNextImageKHR` itself never blocks (the image is marked
   available as soon as it is presented); the wait is in `nextDrawable`.
3. Before/after the display fix, same build, same game, same arguments, two minutes apart:
   `build/doom-play2.log` (21:15, frames never reached the screen, screenshot
   `build/shots/doomplay-19s-s.png` black): **35.0 fps**; `build/doom-play3.out` (21:16, the
   `[CATransaction flush]` fix, screenshot `build/shots/doomplay3-23s-s.png` shows the level):
   **30.0 fps**. CPU, CSMT and the game did not change; only "drawables really go to the
   screen" did. Before the fix the 2-image `d3d9tri` also ran at 120.7 fps
   (`build/mg-d3d9.log`): undisplayed drawables come back at once.
4. Mac (`tests/gfx-host/pacing_test.m`, wined3d's present pattern on MoltenVK for macOS, this
   app's `wi_vulkan.m` layer; the Mac's screen was locked, so nothing reached the glass, but the
   drawable pool is still paced by the 120 Hz display):

   | loop | swapchain images | layer drawables | fps | time in `nextDrawable` per frame |
   |---|---|---|---|---|
   | as fast as possible | 2 | 2 | **61.2** (half of 120) | 16.6 ms (2 periods) |
   | as fast as possible | 3 | 3 | **120.3** | 8.3 ms |
   | as fast as possible | 2 | 3 (`WINIOS_VK_DRAWABLES=3`) | **120.3** | 8.3 ms |
   | 35 Hz tick | 2 | 2 | 35.4 | 0.05 ms |
   | 70 Hz tick | 2 | 2 | 70.3 | 0.02 ms |

   The 2-drawable halving reproduces exactly; the switch removes it without changing the
   swapchain. The tick rows did not reproduce the phone's lock-in (on a locked Mac the drawable
   comes back sooner when presents are not back to back), so the 35 Hz case itself still needs
   the phone.

Why it was 30 and not 60/35 although Info.plist now has `CADisableMinimumFrameDurationOnPhone`:
the measurements are from before that key. With the key and the panel at 120 Hz, 2 drawables
cap at 60 and Doom would show ~35 even without a fix; but ProMotion may keep the panel at 60
for this content, and Low Power Mode always caps at 60, so the drawable count matters anyway.

**Second suspect (weak):** the `[CATransaction flush]` in every `nextDrawable` (added by the same
display fix) blocking on the render server. On the Mac it costs 0.02 ms; the pacing line
measures it on the phone, `WINIOS_VK_FLUSH=setters` removes it.

Ruled out by reading: present mode (MoltenVK on iOS offers only FIFO, `presentModeImmediate`
is macOS-only, so wined3d's FIFO/IMMEDIATE choice and a `WINIOS_VK_PRESENT` switch would change
nothing); wined3d's `wined3d_context_vk_wait_command_buffer` (waits for the GPU work of the
frame `image_count` presents ago, not for the display); CSMT's `max_frame_latency` (3 by default,
counts queued presents only); `presentsWithTransaction` (MoltenVK never sets it; it stays NO).

## 2. Switches added

All read from the process environment, so `-wine-env=K=V` sets them for a run.

| Switch | Where | Effect |
|---|---|---|
| `WINIOS_VK_DRAWABLES=3` | `App/Runtime/wi_vulkan.m` | the layer's `maximumDrawableCount` is at least 3, whatever MoltenVK asks for. Only raises: fewer drawables than images would deadlock (each MoltenVK image keeps its drawable until it is acquired again). Logged: `vulkan: surface 1 maximumDrawableCount 3 (WINIOS_VK_DRAWABLES; MoltenVK asked for fewer)` |
| `WINIOS_VK_FLUSH=setters` | `wi_vulkan.m` | no `[CATransaction flush]` in `nextDrawable`, only in the layer setters MoltenVK calls (default `all` = as before). If the screen stays black with it, the per-drawable flush is needed |
| `WINIOS_VK_LINK_HZ=60`, `=120`, `=min:max:preferred` | `App/Views/MetalLayerHost.swift` | `preferredFrameRateRange` of the app's display link (120 → 80...120 preferring 120; 60 → 60...60), a hint ProMotion uses to pick the panel rate. Unset: system default, as before |
| `WINE_D3D_CONFIG=VkSwapchainImages=3` | Wine patch `0027` (wined3d) | wined3d's Vulkan swapchain has at least 3 images (MoltenVK then makes 3 drawables itself). Logged once: `err:winediag:wined3d_dll_init Asking for at least 3 Vulkan swapchain images.` Needs a Wine build with the patch |
| `MVK_CONFIG_SYNCHRONOUS_QUEUE_SUBMITS=0` | MoltenVK (existing) | submissions (and so the blocking `nextDrawable`) move from wined3d's CS thread to a MoltenVK dispatch queue |
| `MVK_CONFIG_PERFORMANCE_TRACKING=1`, `MVK_CONFIG_PERFORMANCE_LOGGING_FRAME_COUNT=300`, `MVK_CONFIG_LOG_LEVEL=3` | MoltenVK (existing) | MoltenVK's own timing of `retrieveCAMetalDrawable` and present-to-presented, as a cross-check |

### The new log line

Every 60 presents, after the existing `vulkan: surface 1 frame 120, 30.0 fps, drawable 2250x960`:

```
vulkan: surface 1 pacing (periods of 120 Hz): presents 4v:60 (mean 33.3 max 34.1 ms);
  shown 4v:59 (mean 33.3 max 33.4 ms, 0 not shown, latency mean 41.0 max 45.2 ms);
  nextDrawable mean 15.80 max 16.90 ms, 58 over 4 ms; flush mean 0.03 max 0.20 ms; drawables 2 (MoltenVK 2)
```
(one line in the log; the values are an illustration of the 2-drawable case, not a measurement.)

- `periods of N Hz`: the unit, `UIScreen.maximumFramesPerSecond` (set by MetalLayerHost through
  the new `wi_vulkan_set_display_rate`); on the iPhone 18 Pro 120, so 30 fps = `4v`, 60 = `2v`,
  35 fps = a mix of `3v` and `4v` (mean 28.6 ms). `0v` = under half a period, `8+v` = 8 or more.
- `presents`: intervals between the program's presents (`wi_vulkan_surface_presented`).
- `shown`: intervals between the frames' real on-screen times (`addPresentedHandler`,
  `presentedTime`), `not shown` = drawables that never reached the glass, `latency` =
  `nextDrawable` returning → on screen.
- `nextDrawable`: time blocked in `[super nextDrawable]` (`over 4 ms` = frames that waited for a
  drawable), `flush`: time in the per-drawable `[CATransaction flush]`.
- `drawables N (MoltenVK M)`: the layer's count and what MoltenVK asked for.

MetalLayerHost also logs `vulkan: host: display link at N Hz (screen up to 120 Hz)` when the
display link's rate changes (at most once a second, only while a surface exists).

Reading it: **2-drawable starvation** = `drawables 2`, `nextDrawable` mean ≈ one period short of
the frame time and nearly every frame `over 4 ms`, presents all `2v` at 60 Hz / `4v` at 120 Hz.
**Flush stall** = `flush` mean in milliseconds. **Panel at 60** = `shown` only even multiples
(`2v`, `4v`) at 120 Hz units.

## 3. Files changed

| File | Change |
|---|---|
| `App/Runtime/wi_vulkan.m` | switches `WINIOS_VK_DRAWABLES`, `WINIOS_VK_FLUSH` (read once, logged when set); per-surface pacing statistics (present and on-screen intervals, latency, `nextDrawable` and flush time, under `g_lock`), logged every 60 presents; `maximumDrawableCount` logged; `wi_vulkan_set_display_rate` |
| `App/Runtime/wi_vulkan.h` | `wi_vulkan_set_display_rate(double hz)`; switch documentation |
| `App/Views/MetalLayerHost.swift` | passes `UIScreen.main.maximumFramesPerSecond`; `WINIOS_VK_LINK_HZ`; logs the display link's rate |
| `tests/gfx-host/pacing_test.m` (new) | Mac test: wined3d's present pattern (per-slot fence wait, acquire, copy, submit, FIFO present) with `PACE_IMAGES`, `PACE_HZ` (absolute tick like Doom, 0 = free-running), `PACE_WORK_MS`, `PACE_SECONDS` |
| `patches/wine/apps/0027-WINIOS-wined3d-Optional-minimum-Vulkan-swapchain-ima.patch` (new) | `VkSwapchainImages` (branch `winios/frame-pacing` in the worktree `build/fp-wine-src`, on top of `winios/apps` 7627b4a) |
| `App/Resources/Info.plist` | not changed |

Verified: `wi_vulkan.m` with `-Wall -Wextra` clean; `tests/gfx-host` `metal_host_test`
PASSED with the changed core (plain and `WINIOS_VK_READBACK=30`); the app **compiled only**
for generic iOS (`xcodebuild ... -destination 'generic/platform=iOS' CODE_SIGNING_ALLOWED=NO`,
derived data `build/fp-DD`, BUILD SUCCEEDED) from a snapshot = `git archive HEAD App
project.yml shared` + the three app files above, because the shared tree did not compile at
that moment (another workstream's untracked `App/Models/PerformanceProfile.swift` is not in the
generated project: `cannot find 'PerformanceProfiles' in scope` in `WineSession.swift`). Wine:
`build/fp-wine-ios` is an APFS clone of `build/wine-ios` (21:21, `winios/apps` 7627b4a) with
the Makefile pointed at `build/fp-wine-src`; only `dlls/wined3d` was rebuilt (aarch64 +
arm64ec, ARM64X `wined3d.dll` 23:29, contains `VkSwapchainImages`). Nothing installed, nothing
committed in the WiniOS tree.

Mac pacing test:
```
xcrun clang -fobjc-arc -O1 -g -Wall -IApp/Runtime -Ivendor/MoltenVK/include -framework Foundation \
  -framework QuartzCore -framework Metal -framework AppKit -o build/fp-gfx-host/pacing_test \
  tests/gfx-host/pacing_test.m App/Runtime/wi_vulkan.m
PACE_IMAGES=2 PACE_HZ=0 build/fp-gfx-host/pacing_test vendor/MoltenVK/macos/libMoltenVK.dylib
PACE_IMAGES=2 PACE_HZ=0 WINIOS_VK_DRAWABLES=3 build/fp-gfx-host/pacing_test vendor/MoltenVK/macos/libMoltenVK.dylib
```
With the Mac unlocked, `shown` and `latency` get real values too (locked: `N not shown`).

## 4. Phone test plan

Build and install the app with these changes (`scripts/device-build.sh` installs; the staged Wine
runtime does not need to change for runs 1-4 and 6-9). For run 5 the Wine runtime needs patch
`0027`, either:
```
# a) the ready clone (= build/wine-ios as of 21:21 + 0027, only wined3d rebuilt)
WINE_BUILD=$PWD/build/fp-wine-ios scripts/stage-all.sh --x64 --apps
# b) or apply it to the main branch and rebuild wined3d there
(cd vendor/wine && git am ../../patches/wine/apps/0027-WINIOS-wined3d-Optional-minimum-Vulkan-swapchain-ima.patch)
scripts/build-wine-ios.sh -j6 dlls/wined3d/all && WINE_BUILD=$PWD/build/wine-ios scripts/stage-all.sh --x64 --apps
scripts/device-build.sh 00008160-001529522180000A 46656N78RW
```
Only run 5 needs 0027; stage it first anyway and all runs work from one install (without the
setting, 0027 changes nothing). `-winedebug=+fps` adds wined3d's own fps lines if wanted.

One launch per line (zsh, keep the arguments in arrays). Doom walks forward for 4 s so frames
differ, ends with Alt+F4:
```
U=00008160-001529522180000A; B=dev.winios.app.46656N78RW
D=(-run-bottle=games '-run-exe=Programs\doom\crispy-doom.exe' '-run-args=-iwad freedoom2.wad -warp 1 -skill 2'
   -run-screen=fit-landscape '-input-script=stick:1:0@10;stick:1:release@14;stick:1:90@15;stick:1:release@16'
   -wine-timeout=36 -wine-chord=alt+f4@30)
g() { grep -E "pacing|surface 1 frame|maximumDrawableCount|display link|switches|screen refreshes|swapchain images|VkSwapchainImages" build/wine.log; }
# 1 baseline (Info.plist key now set): is it still 30?
SHOTS=20 SHOT_NAME=fp1 scripts/device-jit-test.sh $U $B "${D[@]}"; cp build/wine.log build/fp1-doom-base.log; g
# 2 three drawables (the suspected fix, app only)
SHOTS=20 SHOT_NAME=fp2 scripts/device-jit-test.sh $U $B "${D[@]}" -wine-env=WINIOS_VK_DRAWABLES=3; cp build/wine.log build/fp2-doom-drawables3.log; g
# 3 no flush per drawable (second suspect; check the screenshot is not black)
SHOTS=20 SHOT_NAME=fp3 scripts/device-jit-test.sh $U $B "${D[@]}" -wine-env=WINIOS_VK_FLUSH=setters; cp build/wine.log build/fp3-doom-flush.log; g
# 4 panel rate: ask for 120 Hz, then hold 60 Hz (what Low Power Mode does)
scripts/device-jit-test.sh $U $B "${D[@]}" -wine-env=WINIOS_VK_LINK_HZ=120; cp build/wine.log build/fp4a-doom-link120.log; g
scripts/device-jit-test.sh $U $B "${D[@]}" -wine-env=WINIOS_VK_LINK_HZ=60; cp build/wine.log build/fp4b-doom-link60.log; g
scripts/device-jit-test.sh $U $B "${D[@]}" -wine-env=WINIOS_VK_LINK_HZ=60 -wine-env=WINIOS_VK_DRAWABLES=3; cp build/wine.log build/fp4c-doom-link60-d3.log; g
# 5 the Wine-side variant of the fix (needs 0027 staged)
scripts/device-jit-test.sh $U $B "${D[@]}" -wine-env=WINE_D3D_CONFIG=VkSwapchainImages=3; cp build/wine.log build/fp5-doom-images3.log; g
# 6 MoltenVK: asynchronous submits
scripts/device-jit-test.sh $U $B "${D[@]}" -wine-env=MVK_CONFIG_SYNCHRONOUS_QUEUE_SUBMITS=0; cp build/wine.log build/fp6-doom-async.log; g
# 7-9 controls without the game and without JIT: d3d9tri has 2 images, vktri 3
P=(-wine-hello -wine-gui -wine-exe=d3d9tri-aarch64.exe -wine-env=GFX_FRAMES=600 -wine-timeout=60)
scripts/device-jit-test.sh $U $B --no-debugger "${P[@]}"; cp build/wine.log build/fp7-d3d9tri.log; g
scripts/device-jit-test.sh $U $B --no-debugger "${P[@]}" -wine-env=WINIOS_VK_DRAWABLES=3; cp build/wine.log build/fp8-d3d9tri-d3.log; g
P=(-wine-hello -wine-gui -wine-exe=vktri-aarch64.exe -wine-env=GFX_FRAMES=600 -wine-timeout=60)
scripts/device-jit-test.sh $U $B --no-debugger "${P[@]}"; cp build/wine.log build/fp9-vktri.log; g
```
Optional cross-check with MoltenVK's own timing: add
`-wine-env=MVK_CONFIG_PERFORMANCE_TRACKING=1 -wine-env=MVK_CONFIG_PERFORMANCE_LOGGING_FRAME_COUNT=300 -wine-env=MVK_CONFIG_LOG_LEVEL=3`
to run 1 (`[mvk-info] Performance ... retrieveCAMetalDrawable ...` lines).

Expected if the main suspect is right (units: periods of 120 Hz):

| Run | fps line | pacing line |
|---|---|---|
| 1 | 30 if the panel stays at 60 (`shown` only `4v`), ~35 if it runs at 120 | `drawables 2 (MoltenVK 2)`; at 60 Hz: `nextDrawable` mean ~10-16 ms, ~60 `over 4 ms` |
| 2 | **35** | `drawables 3 (MoltenVK 2)`, `nextDrawable` mean < 1 ms, presents `3v`/`4v` mix (mean 28.6 ms) |
| 3 | same as run 1 | `flush` was already ~0 ms in run 1; picture still visible |
| 4b | 30 (if run 1 was 35, this shows the 60 Hz case) | `display link at 60 Hz` |
| 4c | 35 | as run 2 |
| 5 | 35 | `drawables 3 (MoltenVK 3)`, `err:winediag:... at least 3 Vulkan swapchain images` |
| 6 | maybe 35 (one more frame queued on MoltenVK's thread) | `nextDrawable` time now on MoltenVK's queue thread, presents not blocked |
| 7 | half the panel rate (30 at 60 Hz, 60 at 120 Hz) | `drawables 2`, every frame waits in `nextDrawable` |
| 8 | full panel rate (60 / 120) | `drawables 3 (MoltenVK 2)` |
| 9 | full panel rate | `drawables 3 (MoltenVK 3)` |

If instead run 3 fixes it (and run 2 does not), or run 1 shows `flush` in milliseconds, the
per-drawable flush is the cause: keep the setter flushes, drop the one in `nextDrawable`.
If neither helps and `nextDrawable` is ~0 while presents are still `4v`, the wait is elsewhere
(CS thread / game side): next step `-winedebug=+d3d_perf` and a CSMT A/B
(`-wine-env=WINE_D3D_CONFIG=csmt=0`).

## 5. After the phone confirms: the default to pick

- Simplest, every API at once: make 3 drawables the default in `wi_vulkan.m` (MoltenVK's count
  raised to 3; keep `WINIOS_VK_DRAWABLES=2` meaning "as MoltenVK asks" as the escape hatch). Cost:
  one more drawable (2250x960x4 = 8.6 MB) and, only for programs that render faster than the
  screen, one more frame of latency.
- Or Wine-side: under `__WINIOS__` default `VkSwapchainImages` to 3 (what DXVK does anyway:
  minImageCount + 1). Covers wined3d only; native Vulkan programs choose their own count.

## 6. Ideas (for docs/IDEAS.md)

- Even pacing of 35 Hz games on ProMotion: at 120 Hz a 35 Hz game alternates 3 and 4 periods
  (25/33 ms); `presentAfterMinimumDuration:` or MoltenVK's `VK_GOOGLE_display_timing`
  (`presentAtTime`) from wined3d could hold a steady cadence; or ask the display link for the
  game's rate (`WINIOS_VK_LINK_HZ`) once the pacing line shows what the panel does.
- A small in-app HUD (fps, the `shown` histogram, latency) from the pacing statistics, for
  testers without the Mac.
- Low Power Mode caps ProMotion at 60 Hz: include one run with it on.
- If `WINIOS_VK_FLUSH=setters` shows the same picture, drop the per-`nextDrawable` flush (it
  takes Core Animation's lock on the rendering thread every frame).
- MoltenVK keeps each image's drawable until the image is acquired again: a layer with fewer
  drawables than swapchain images deadlocks for 1 s per frame; never lower `maximumDrawableCount`.
