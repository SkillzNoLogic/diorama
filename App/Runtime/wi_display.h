#ifndef WINIOS_WI_DISPLAY_H
#define WINIOS_WI_DISPLAY_H
// Host side of Wine's UIKit display driver (wineuikit.so; vendor/wine
// include/wine/winios_display.h, docs/m3/display-driver.md, docs/m5/multiprocess.md MP-3).
//
// The compositor of the Windows desktop. Every Windows process has its own copy of the driver;
// each reports its top-level windows here (content, position, Z order of all windows), on Wine
// threads. This file composes them into one desktop image that the UI thread turns into a CGImage
// for a CALayer, tells wi_vulkan.m which part of each Vulkan surface can be seen, and forwards
// pointer/key events to the driver of a process that is alive.
//
// Use: wi_display_configure() (desktop size) -> wi_wine_launch_ex() (it calls
// wi_display_install() for every process when the driver is bundled) -> wi_display_copy_image()
// whenever wi_display_needs_refresh() says so (App/Views/DesktopView.swift polls it per frame).
#include <stdbool.h>
#include <stddef.h>
#include <CoreGraphics/CoreGraphics.h>

#ifdef __cplusplus
extern "C" {
#endif

/// Desktop size in Windows pixels and the DPI Windows should use (0 = 96). Must be called
/// before Wine starts; the size can't change while a program runs (no mode switching yet).
void wi_display_configure(int width, int height, int dpi);
/// Which slot (0...31) the calling thread's Windows process runs in. Without it (one process per
/// app run) everything belongs to slot 0. Set before the first install.
void wi_display_set_slot_lookup(int (*current_slot)(void));
/// The calling thread's slot (0 for a thread of the app).
int wi_display_current_slot(void);
/// A Windows process is about to start in `slot`: loads wineuikit.so from `unix_dir`
/// (its copy of …/wine/lib/wine/aarch64-unix) and gives it the host table. Returns 0, 1 if no
/// driver is bundled (windowed programs won't work), or -1 with wi_display_error(). The first one
/// makes an empty desktop. Called by wi_wine.c before the process runs.
int wi_display_install(int slot, const char *unix_dir);
/// The process in `slot` is ending: no more input goes to it.
void wi_display_ending(int slot);
/// None of its threads is left and its driver is about to be unloaded: forgets the driver and
/// takes the windows and Vulkan surfaces it left behind off the desktop. After the last process
/// the desktop is gone; a new install may follow.
void wi_display_uninstall(int slot);
/// Visible windows (without the desktop window) of the process in `slot`, or of all (-1).
int wi_display_window_count(int slot);
const char *wi_display_error(void);
/// True if a desktop size was configured and a driver accepted the host table.
bool wi_display_active(void);
/// True once a Windows process delivers input events.
bool wi_display_running(void);
/// True if the image changed since the last wi_display_copy_image(). Cheap: poll it from
/// a display link instead of redrawing for every change.
bool wi_display_needs_refresh(void);
/// A snapshot of the desktop as a CGImage (caller releases), or NULL before Wine draws.
/// `dirty`, if not NULL, receives the area changed since the previous call.
CGImageRef wi_display_copy_image(CGRect *dirty) CF_RETURNS_RETAINED;
/// Desktop size as configured (0 x 0 before wi_display_configure).
CGSize wi_display_size(void);
/// Writes the current desktop image as a PNG. Returns 0 on success.
int wi_display_save_png(const char *path);

/// Input, in desktop pixel coordinates. flags: WINIOS_POINTER_* / WINIOS_KEY_* from
/// winios_display.h. Return 0, or -1 if the desktop isn't running yet.
int wi_display_pointer(int x, int y, unsigned int flags, int wheel);
int wi_display_key(unsigned int scancode, unsigned int flags);
/// For wi_input.c (WINIOS_MOUSE_* flags).
int wi_display_mouse(int x, int y, unsigned int flags, int data);

typedef struct {
    unsigned long presents;        // times a part of the desktop image was composed
    unsigned long long pixels;     // pixels in those parts
    double present_seconds;        // time spent on it
    double first_present_time;     // seconds since the first wi_display_install(), 0 = none yet
    unsigned long images;          // wi_display_copy_image() calls
    unsigned long pointer_events, key_events;
} wi_display_stats;
wi_display_stats wi_display_get_stats(void);

#ifdef __cplusplus
}
#endif

#endif
