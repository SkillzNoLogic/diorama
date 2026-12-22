#ifndef WINIOS_WI_DISPLAY_H
#define WINIOS_WI_DISPLAY_H
// Host side of Wine's UIKit display driver (wineuikit.so; vendor/wine
// include/wine/winios_display.h, docs/m3/display-driver.md).
//
// The driver composes all Windows top-level windows into one desktop image and calls
// present() for every changed rectangle, on Wine threads. This file keeps a copy of that
// image ("front copy") that the UI thread turns into a CGImage for a CALayer, and forwards
// pointer/key events to the driver.
//
// Use: wi_display_configure() (desktop size) -> wi_wine_launch_ex() (it calls
// wi_display_install() when the driver is bundled) -> wi_display_copy_image() whenever
// wi_display_needs_refresh() says so (App/Views/DesktopView.swift polls it per frame).

#include <stdbool.h>
#include <stddef.h>
#include <CoreGraphics/CoreGraphics.h>

#ifdef __cplusplus
extern "C" {
#endif

/// Desktop size in Windows pixels and the DPI Windows should use (0 = 96). Must be called
/// before Wine starts; the size can't change while a program runs (no mode switching yet).
void wi_display_configure(int width, int height, int dpi);

/// Loads wineuikit.so from `unix_dir` (…/wine/lib/wine/aarch64-unix) and gives it the host
/// table. Returns 0, 1 if no driver is bundled (windowed programs won't work), or -1 with
/// wi_display_error(). Called by wi_wine_launch_ex() before __wine_main.
int wi_display_install(const char *unix_dir);
/// The Windows process with the display has ended and its driver is about to be unloaded:
/// forgets the driver, the desktop image and the Vulkan surfaces. A new install may follow.
void wi_display_uninstall(void);
const char *wi_display_error(void);

/// True if a desktop size was configured and the driver accepted the host table.
bool wi_display_active(void);
/// True once the Windows desktop thread delivers input events.
bool wi_display_running(void);

/// True if the image changed since the last wi_display_copy_image(). Cheap: poll it from
/// a display link instead of redrawing for every present.
bool wi_display_needs_refresh(void);

/// A snapshot of the desktop as a CGImage (caller releases), or NULL before the first
/// present. `dirty`, if not NULL, receives the area changed since the previous call.
CGImageRef wi_display_copy_image(CGRect *dirty) CF_RETURNS_RETAINED;
/// Desktop size as configured (0 x 0 before wi_display_configure).
CGSize wi_display_size(void);

/// Writes the current desktop image as a PNG. Returns 0 on success.
int wi_display_save_png(const char *path);

/// Input, in desktop pixel coordinates. flags: WINIOS_POINTER_* / WINIOS_KEY_* from
/// winios_display.h. Return 0, or -1 if the desktop isn't running yet.
int wi_display_pointer(int x, int y, unsigned int flags, int wheel);
int wi_display_key(unsigned int scancode, unsigned int flags);

typedef struct {
    unsigned long presents;        // present() calls
    unsigned long long pixels;     // pixels copied by them
    double present_seconds;        // time spent in present()
    double first_present_time;     // seconds since wi_display_install(), 0 = none yet
    unsigned long images;          // wi_display_copy_image() calls
    unsigned long pointer_events, key_events;
} wi_display_stats;
wi_display_stats wi_display_get_stats(void);

#ifdef __cplusplus
}
#endif
#endif
