# Direct3D for Diorama: which backend next

Agent: Graphics-scout. Date: 2026-12-23. Reading and analysis only: nothing was built, run or changed in ``, and the phone was not touched.

Path prefixes used below:

- `OURS` = ``
- `PEERS` = `src`
- `playport`, `madeira` = folders in `PEERS`
- `dxmt-fork` = Madeira's DXMT fork, commit 3d62913 (cloned for this study)
- `dxmt-upstream` = 3Shain/dxmt main, commit f9bff57, 2026-12-14 (cloned for this study)
- `mvk` = two source files of MoltenVK v1.4.2, the version we ship (downloaded for this study)

Evidence marks:

- **[code]** I read it in source, or in a log from our own phone.
- **[measured by X]** a figure from X's own notes; I did not reproduce it.
- **[claim]** a README or document says so.
- **[inference]** my conclusion.

## 1. Recommendation

1. **Now, on the present backend: test the texture compression fix in wined3d (section 8.1).** Unity's render targets are very likely uncompressed on our path today. The same fault cost Playport about half the GPU time in one Unity game.
2. **Next backend: DXVK on KosmicKrisp**, first beside wined3d as a per-game choice, not as the default. It fits our several-process design without a new unix library, and it also opens D3D12 through vkd3d-proton.
3. **Second, only if GPU time or memory is still the limit: DXMT**, from upstream (LGPL), with a small unix library per process in front of one shared framework. It measured faster and lighter than DXVK, but needs much more work with our slots.
4. **Not DXVK on MoltenVK.** Our phone's own feature log rules it out.
5. **Not Metal Shader Converter.** Upstream DXMT now has its own DXIL converter, and vkd3d-proton needs none.

Deepest Sword does not need any of this to run: it reaches its title screen at 60 fps on wined3d (`OURS/docs/m5/steam.md:323`). A new backend is for heavier games, for features wined3d lacks here (geometry shaders, stream output), and for GPU headroom. Nobody, us included, has measured wined3d against DXVK or DXMT on a phone, so step 0 of any plan is that comparison.

## 2. What DXMT needs, and what we lack

DXMT has PE DLLs (d3d11, dxgi, d3d10core, winemetal) and one unix library, winemetal.so. The unix library makes all Metal calls and contains the shader compiler.

| Need | Where | Ours |
|---|---|---|
| Wine's unix call interface (`__wine_init_unix_call`, `__wine_unix_call_funcs`) | `dxmt-fork/src/winemetal/main.c`; `winemetal_unix.c:7891` (146 entries in the fork) | Present: `OURS/vendor/wine/dlls/ntdll/unix/virtual.c:829-835`, `libs/winecrt0/unix_lib.c:99` [code] |
| Mac driver functions `get_win_data`, `release_win_data`, `macdrv_view_create_metal_view`, `macdrv_view_get_metal_layer`, `macdrv_view_release_metal_view`, found with `dlsym(RTLD_DEFAULT, ...)` | `dxmt-upstream/src/winemetal/unix/winemetal_unix.c:1688-1713` | **Missing.** No `macdrv_functions` anywhere in our Wine [code] |
| A Metal layer for a window | same | wineuikit has one per client surface, but only reachable through win32u's Vulkan path (`OURS/vendor/wine/dlls/wineuikit.drv/vulkan.c`) [code] |
| `NtSetEvent` from a Metal event listener thread | `dxmt-upstream/.../winemetal_unix.c:2549-2569` | Must reach the ntdll copy of the calling process [inference] |
| LLVM 15 for airconv (DXBC to AIR) | `dxmt-upstream/meson.options:1` | Not built. Madeira links 15.0.7; Playport's combined archive is 113,581,552 bytes before linking (`playport/app/artifacts.tsv`) |
| Metal: Apple7 family; mesh shaders for geometry shaders; BC textures | `dxmt-upstream/src/dxmt/dxmt_device.cpp:45` | A20 Pro meets the family check and reports BC (`OURS/build/all-vk.log`) [code] |
| A cache folder | `cache.c:26` uses `_CS_DARWIN_USER_CACHE_DIR` | Set `DXMT_SHADER_CACHE_PATH` to an absolute path |

**Is it tied to Wine 11.4? No.** The interfaces above exist in our Wine 12.0-rc3. Playport runs DXMT, rebased on upstream, with Wine 11.20 [claim, `playport/docs/decisions/0007-dxmt-on-upstream.md`]. What is tied to Madeira is the packaging: static linking, renamed call tables (`dxmt-fork/.../winemetal_unix.c:7530-7545`), `madeira_cfg.h`, and an app shim with one static window record (`madeira/app/Madeira/IOSDisplayShim.m`).

**The real problem is our slots.**

- Each Windows process has its own copy of every unix library, and a copy is unloaded when the process ends. `OURS/docs/m5/multiprocess.md` says this works because our unix libraries contain no Objective-C.
- winemetal does contain Objective-C classes (`dxmt-upstream/src/winemetal/unix/cache.c:42,100`). A copy per slot would give duplicate classes, copies that cannot be unloaded, and LLVM once per slot.
- `dlsym(RTLD_DEFAULT, ...)` would find some slot's driver, not necessarily the caller's.
- DXMT bypasses win32u's client surfaces, so moving, hiding and stacking a window would need extra driver work.

The way out [inference]: one shared framework in the app with the Metal code, airconv and LLVM, and a thin winemetal.so per slot with the call table, `NtSetEvent` and the layer lookup. The framework must also release what a killed process leaves behind.

## 3. The three routes compared

| | DXVK on MoltenVK | DXVK on KosmicKrisp | DXMT |
|---|---|---|---|
| Runs on our phone? | **No** | Not tested | Not tested |
| Direct3D | 8-11 | 8-11, plus 12 with vkd3d-proton | 10-11; 12 experimental |
| New unix library | none | none (one shared framework) | yes |
| Shader path | SPIR-V to MSL | SPIR-V to MSL | DXBC to AIR, skips the MSL compiler |
| Geometry shaders | no | by patch (`playport/patches/mesa/0005`) | yes, mesh shaders |

### DXVK on MoltenVK is ruled out [code]

Log from our phone, MoltenVK 1.4.2 (`OURS/build/all-vk.log:442-446`): `geometryShader NO`, `logicOp NO`, `robustBufferAccess2 NO`, `nullDescriptor NO`, `transformFeedback NO`. DXVK 3 requires `nullDescriptor` and `robustBufferAccess2` (list in `madeira/docs/DXVK.md:143`). Madeira's patch makes geometry shaders and some others optional, but does not touch those two.

### Speed and memory [measured by Playport, iPhone Air, A19 Pro, Hollow Knight]

| Date, scene | DXMT | DXVK | vkd3d-proton |
|---|---|---|---|
| 10-06, 720p, no cap | 118.3 fps, p99 8.34 ms, 2503 MiB | 115.4 fps, 16.67 ms, 3211 MiB | 114.5 fps, 16.67 ms, 3043 MiB |
| 10-08, native, GPU ms | 9.19 | 11.84 (+29 %) | 9.52 (+4 %) |
| 10-22, fps (two runs) | 83.3 / 83.4 | 75.5 / 77.4 | |
| 10-22, GPU ms | 9.95 / 9.75 | 11.81 / 11.56 | |
| 10-22, GPU driver memory | 0.35-0.39 GB | about 1.08 GB | |

Sources: `playport/docs/evidence/2026-10-06-vulkan-perf-baseline.md`, `2026-10-08-vulkan-perf-standing.md`, `2026-10-22-vulkan-perf-resume.md`. One game, one phone model.

First-time shader compiles are the weak point of the Vulkan route: single freezes of up to 125 s (Tony Hawk 3+4), 66 s (Moonlighter 2) and 26.9 s (The Witcher 3), with 72-79 % of the cost in Apple's MSL compiler (`2026-11-13-cold-shader-compiles.md`).

### Compatibility

- A Unity 6 URP game drew wrong on KosmicKrisp and right on DXMT, until one driver workaround was switched back on for iOS 27 (`2026-10-11-unity-urp-vulkan.md`, mesa 0030). **We run iOS 27, so we need that patch.** It made Portal 2 slower (11.7 to 15.2 ms).
- Unity videos needed extra shared-texture patches on both routes (dxvk 0004/0005, dxmt 0010).

### Why the two projects differ

- **Playport chose Vulkan for coverage, not speed.** Decision 0100 quotes its owner: Vulkan "allows vulkan and DX8-12 titles". One path also serves Vulkan games, and OpenGL through Zink. It became the default for every game in decision 0153. Their own figures still showed DXMT ahead the next day.
- **Madeira keeps DXMT** because it is direct and already works there. Its DXVK and KosmicKrisp builds are documented as built but not tested on a device (`madeira/docs/DXVK.md`, `madeira/docs/KOSMICKRISP.md`).

## 4. What works soonest for Unity D3D11 with several processes

**DXVK on KosmicKrisp** [inference from the code below].

- win32u opens one Vulkan library by name and looks up two functions (`OURS/vendor/wine/dlls/win32u/vulkan.c:3169-3178`). KosmicKrisp with mesa patch 0008 exports exactly those two.
- All slots can share it, as they share MoltenVK today. The rest is PE DLLs, which Wine already loads per process.
- Our safe-point code for killed threads treats every library that is not a slot's as host code (`OURS/App/Runtime/wi_slots.c:425-440`), so it should cover this one too.

### Steps

| # | Step | Size |
|---|---|---|
| 0 | Baseline: GPU ms, memory and fps of wined3d in one heavier Unity game | S |
| 1 | Build KosmicKrisp for iOS with a subset of Playport's 125 or so Mesa patches: 0001-0004 build, 0005/0006 features, 0008 exports, 0009 residency (black screen without it), 0010/0018 present wait, 0011/0012 layer size and opacity, 0014/0015 cache, 0019 compression, 0030 iOS 27 workaround. Recipe: `playport/build/stages/mesa.sh`. Needs a newer LLVM, the SPIR-V translator and libclc on the Mac (meson and ninja are installed, LLVM is not) | M |
| 2 | Let win32u choose the Vulkan library at run time. Replace the `dlsym("vkCreateMetalSurfaceEXT")` test in `wineuikit.drv/vulkan.c:223`: KosmicKrisp does not export that name, so today we would silently get headless surfaces | S |
| 3 | Run our vkinfo and vktri tests, then **wined3d on KosmicKrisp**. This tests the driver before any DXVK work | S |
| 4 | Build DXVK for ARM64EC: `winebuild --builtin`, 64 KB sections so it can be signed code (`OURS/docs/m3/signed-dlls.md`), and emulated TLS because iOS clears x18 (our OpenAL Soft build is the model: `OURS/scripts/build-openal-soft.sh`). Recipe: `playport/build/stages/vulkan-pe.sh` | M |
| 5 | Add dxvk patches 0001 and 0003-0005; set `dxvk.tilerMode = False` (decision 0066: about 180 MiB less, 6 % less CPU power [measured by Playport]) | S |
| 6 | Per-game DLL choice; caches in `Library/Caches` | S |
| 7 | d3d11tri, then Deepest Sword, then a heavier game, with Steam running beside it. Kill a process in mid-frame | M |

### Blockers and risks

- KosmicKrisp needs iOS 26 and Metal 4. iOS 27 on an A20 Pro meets that, but no one in these sources ran it on an A20 Pro.
- About 700 MiB more memory than DXMT in Playport's figures. Deepest Sword already uses 1.26 GB (`OURS/docs/m5/steam.md`).
- DXVK's d3d11 and dxgi are 14.1 MB. Unsigned, they would take that from our 640 MB translated-code limit.
- Long freezes on first use of a shader.
- With several swap chains on one layer, chains fight over it (mesa 0045, 0083). We create a layer per client surface, so 0083 should not be needed.

## 5. Direct3D 12

| Route | State | Licence |
|---|---|---|
| **vkd3d-proton on KosmicKrisp** | Playport plays an Unreal 5.1 game (MultiVersus) at feature level 12_0, title screen at 50 fps [measured by Playport, `2026-09-30-d3d12-feature-level-12.md`]. Needs their vkd3d-proton patches 0001-0004 and mesa 0013 | LGPL-2.1+, MIT |
| **Upstream DXMT `src/d3d12`** | About 11,900 lines, off by default (`meson.options`). Reports at most feature level 11_1 and shader model 6.0 (`d3d12_device.cpp:248,279-281`). **It now has its own DXIL converter** (`src/airconv/dxil_converter.cpp`, called from `dxbc_converter.cpp:955-958`), so it needs no Apple converter. Playport's September note, which says DXBC only, is out of date [code] | LGPL-2.1+ |
| **Madeira's own D3D12** on Metal Shader Converter | Passes its first five milestones on an A15 [claim]. Playport's notes give about 2 fps for one Unreal 5.4 game, through remote Metal | GPL-3.0+ with an exception, plus Apple's licence |
| **vkd3d-proton on MoltenVK** | Blocked, `nullDescriptor` again | |

Direct3D 12 therefore comes almost free after section 4: about M more. Wine's own d3d12.dll is staged in ours but untested.

### Apple's Metal Shader Converter

Text read: `madeira/app/Madeira/d3d12/METAL-SHADER-CONVERTER-AGREEMENT.txt`.

- Section 2.B allows distributing the **dynamic libraries**, for the sole purpose of shader conversion. Section 2.A forbids distributing the rest. Apple hardware only, no reverse engineering.
- It is proprietary. Combining it with GPL-3.0 code needs an additional permission from every GPL copyright holder in the combination. Madeira and Playport added such an exception for their own code; they cannot grant it for others'.
- **Advice: avoid it.** Two routes above do without. This is a reading of the text, not legal advice.

## 6. Licences

Our app is GPL-3.0-or-later, our Wine patches LGPL-2.1+, our Box64 patches MIT.

| Piece | Licence | In the app? | Note |
|---|---|---|---|
| KosmicKrisp (Mesa) and Playport's Mesa patches | MIT | yes | patches stay under upstream's licence (decision 0040) |
| DXVK and both projects' DXVK patches | zlib | yes | |
| vkd3d-proton and Playport's patches | LGPL-2.1+ | yes | |
| Playport's Wine patches | LGPL-2.1+ (decision 0040) | yes | can also go into our Wine patches |
| DXMT upstream | **LGPL-2.1+** since after v0.80; MIT up to v0.80 | yes | checked in upstream `LICENSE` and `LICENSE.OLD` [code] |
| Madeira's and Playport's DXMT patches | GPL-3.0+ with converter exception | yes | not into our LGPL Wine patches or MIT Box64 patches |
| Madeira's app code, including `IOSDisplayShim.m` | GPL-3.0+ | yes | same limit; better to write our own |
| LLVM | Apache-2.0 with LLVM exception | yes | |
| Vulkan-Loader, MoltenVK | Apache-2.0 | yes | |
| Metal Shader Converter | Apple, proprietary | **no**, without an exception from all GPL holders | |

Keep the licence texts and notices of everything shipped.

## 7. Where our own code stands

- wined3d on Vulkan reports up to feature level 11_0, without geometry shaders, stream output or pipeline statistics (`OURS/docs/m4/graphics.md`).
- `OURS/docs/m4/graphics.md` section 7 recommends DXMT next. It was written before KosmicKrisp was considered. `OURS/docs/ARCHITECTURE.md` section 1.6 still says DXVK on MoltenVK.

## 8. Smaller fixes worth copying now

### 8.1 Lossless texture compression for typeless render targets (S, best value)

The chain, each link read in source [code]:

1. Unity makes its render targets TYPELESS (stated in the Playport patches; not checked for our test game).
2. wined3d gives every typeless texture `VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT` and no list of view formats: `OURS/vendor/wine/dlls/wined3d/texture_vk.c:808-816`. Back buffers and UAV textures get it too.
3. MoltenVK 1.4.2 treats "mutable and no list" as needing reinterpretation: `mvk/MVKImage.mm:1171`. It then sets `MTLTextureUsagePixelFormatView` on colour textures: `mvk/MVKPixelFormats.mm:655-669`.
4. Metal does not losslessly compress a texture with that usage (Apple's documentation, as quoted in the Playport patches).

Effect of the same fault elsewhere [measured by Playport]:

- DXMT, Hollow Knight at native size: GPU 13 to 6.7 ms, 62-71 to 120 fps (`2026-09-26-hk-lossless-compression.md`).
- DXVK on KosmicKrisp: 33 % less energy a frame (`2026-10-08-vulkan-perf-typeless-usage.md`; runs were warm and on the charger).

Fix: pass `VkImageFormatListCreateInfo` with the linear and sRGB pair for non-UAV colour textures. Our phone has `VK_KHR_image_format_list`. **Care:** MoltenVK rejects view formats that are not in the list, and a list containing an integer view brings the flag back. So either fall back to a mutable image when another view is asked for, or relax the rule in MoltenVK as Playport did in Mesa (mesa 0019). The gain on our path is unmeasured; a game that is not limited by the GPU will show it only as less power.

### 8.2 Others

| Fix | Evidence | Size |
|---|---|---|
| **Six fewer wineserver requests a frame.** Call `get_desktop_window()` first in `client_surface_update_locked` | Playport wine-unix 0021. Our function has no such call (`OURS/vendor/wine/dlls/win32u/window.c:371-388`) [code]. Whether our render thread pays all six is not measured | S |
| **Pipeline cache.** wined3d creates every graphics pipeline with `VK_NULL_HANDLE` as cache (`OURS/vendor/wine/dlls/wined3d/context_vk.c:3791`) [code]. Add a `VkPipelineCache` saved to `Library/Caches` | On KosmicKrisp a warm cache saved only about 0.3 s a launch and no hitches (`2026-10-04-portal2-shader-cache.md`), because Metal keeps its own. Expect little; measure first | S-M |
| **Frame cap** (30/40/60) with `presentAfterMinimumDuration` | Playport does this in its host layer (`playport/app/Sources/HostIO/include/host_io.h:162`). `OURS/App/Runtime/wi_vulkan.m` has no cap. Gain: heat and battery | S |
| **`GetFrameStatistics`** is a stub that returns `E_NOTIMPL` (`OURS/vendor/wine/dlls/dxgi/swapchain.c:636-644`). Unity calls it every frame. We already have presented times in `wi_vulkan.m` | [code]; the benefit for Unity's pacing is a guess | M |
| Opaque layer, three drawables | Already in ours (`wi_vulkan.m:335`, `:51`) | none |

## 9. Ranking

| # | Idea | Gain | Effort | Licence | Blocker |
|---|---|---|---|---|---|
| 1 | Format list in wined3d (8.1) | up to about half the GPU time in fill-limited Unity scenes, if our case matches | S | ours, LGPL | views outside the list |
| 2 | `get_desktop_window` first (8.2) | up to 6 server requests a frame | S | LGPL | none |
| 3 | Frame cap | heat, battery | S | ours | none |
| 4 | KosmicKrisp under wined3d | proves the driver; geometry shaders possible later | M | MIT | Mesa toolchain; A20 Pro untested |
| 5 | DXVK on KosmicKrisp | D3D8-11 compatibility | M after 4 | zlib | TLS and signing of the DLLs; memory; first-use freezes |
| 6 | vkd3d-proton | Direct3D 12 | M after 5 | LGPL | memory |
| 7 | DXMT from upstream | 16-22 % less GPU time than DXVK, about 700 MiB less memory | L | LGPL | shared framework for slots, driver hook, LLVM 15 |
| 8 | Upstream DXMT D3D12 | D3D12 without Vulkan | L after 7 | LGPL | experimental, 11_1 / SM 6.0 |
| - | DXVK on MoltenVK | none | - | - | missing Vulkan features |
| - | Metal Shader Converter | D3D12 | L | Apple | GPL conflict |

## 10. Not verified

- Nothing was run. Every speed and memory figure for DXMT, DXVK and vkd3d-proton is Playport's, mostly from one game on an A19 Pro.
- wined3d against DXVK or DXMT on a phone: I found no measurement by anyone.
- That Deepest Sword's render targets are typeless, and that our textures are in fact uncompressed. A Metal frame capture would show it.
- KosmicKrisp on an A20 Pro, with several processes, or when a process is killed inside it.
- DXVK for ARM64EC with 64 KB sections and emulated TLS. Playport's builds do not have our x18 arrangement as far as I know; I did not check.
- Which Mesa patches are the true minimum: the subset is chosen from their descriptions.
- Upstream DXMT's D3D12 and DXIL code was read only in part, not tested.
- Effort sizes are estimates. Licence statements are a reading of the texts, not legal advice.
