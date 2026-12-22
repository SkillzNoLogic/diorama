#ifndef WINIOS_WI_VULKAN_H
#define WINIOS_WI_VULKAN_H
// Metal layers for Vulkan surfaces of Windows programs (docs/m4/graphics.md).
//
// Wine's display driver (wineuikit.so, dlls/wineuikit.drv/vulkan.c) asks for one CAMetalLayer
// per Vulkan surface through the metal_surface_* functions of winios_display.h; MoltenVK
// renders into it from the program's threads. This file owns those layers and shows them in
// a container layer that the UI puts above the desktop image (App/Views/MetalLayerHost.swift).
//
// Threads: the wi_vulkan_surface_* host functions run on Wine threads (win32u's surface lock
// held): they only record state. Everything that touches the layer tree (adding, moving,
// showing, removing layers) happens in wi_vulkan_sync() on the main thread. A layer's bounds
// are its client rectangle in desktop pixels with contentsScale 1, so MoltenVK's idea of the
// surface size equals the swapchain size Wine asks for; the container scales desktop pixels to
// points.
//
// Background: while wi_vulkan_set_paused(true) is in force (app not active), the rendering
// thread is held when it asks for its next drawable: no GPU work from the background.
//
// Debug: WINIOS_VK_READBACK=N (environment, e.g. -wine-env=WINIOS_VK_READBACK=60) reads back
// every Nth presented frame of each surface and logs a checksum of its pixels:
//   "vulkan: surface 1 readback frame 120 640x480 bgra8 crc 0x1234abcd mean b,g,r 12,200,40 lit 37.5%"
// Frame counters are always logged ("vulkan: surface 1 frame 60, 59.9 fps, drawable 640x480"),
// followed by a frame-pacing line: present-to-present and on-screen intervals counted in refresh
// periods, latency to the screen, time blocked in nextDrawable and in [CATransaction flush].
// Frame-pacing switches (docs/m4/frame-pacing.md; unset = default behaviour):
//   WINIOS_VK_DRAWABLES=2|3        the layer's maximumDrawableCount at least this (default 3; MoltenVK
//                                  sets the swapchain's image count: 2 for wined3d with one back buffer)
//   WINIOS_VK_FLUSH=all|setters    flush Core Animation in every nextDrawable (all, default) or
//                                  only when MoltenVK changes a layer property (setters)

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// ---- host functions (struct winios_display_host, Wine threads) ----
void *wi_vulkan_surface_create(unsigned long long hwnd);
void wi_vulkan_surface_update(void *layer, int left, int top, int right, int bottom, int visible);
/// wi_display.c, which knows the windows of all processes: the surface's place among the others
/// (larger = nearer) and what of it can be seen: `count` rectangles {left, top, right, bottom} on
/// the desktop, 0 = nothing, -1 = all of it. Until the first call a surface shows completely.
void wi_vulkan_surface_stack(void *layer, int z, int count, const int (*parts)[4]);
void wi_vulkan_surface_presented(void *layer);
void wi_vulkan_surface_destroy(void *layer);

// ---- UI side (main thread) ----
/// The layer (a CALayer *) the Metal layers become sublayers of. Its coordinate space must be
/// desktop pixels (bounds = desktop size, scaled to the view by a transform). NULL detaches.
void wi_vulkan_attach(void *container);
/// Any thread: every Windows process is gone; removes surfaces that are left and resets the counters.
void wi_vulkan_reset(void);
/// Main thread: one line in the Wine log ("vulkan: host: <text>"), for the Swift side.
void wi_vulkan_note(const char *text);
/// Applies what the Wine side changed since the last call. Call once per display frame.
void wi_vulkan_sync(void);
/// The screen's highest refresh rate (UIScreen.maximumFramesPerSecond): the unit of the pacing
/// line's intervals. Default 60.
void wi_vulkan_set_display_rate(double hz);
/// true: hold rendering threads at their next drawable (app inactive / in the background).
void wi_vulkan_set_paused(bool paused);

typedef struct {
    unsigned surfaces;             // live surfaces
    unsigned long created;         // surfaces created so far
    unsigned long frames;          // presents of all surfaces
    unsigned long drawables;       // drawables MoltenVK took from the layers
    unsigned long readbacks;       // debug read-backs done
    unsigned last_crc;             // checksum of the last read-back
    unsigned long paused_waits;    // times a rendering thread was held while paused
} wi_vulkan_stats;
wi_vulkan_stats wi_vulkan_get_stats(void);

#ifdef __cplusplus
}
#endif

#endif
