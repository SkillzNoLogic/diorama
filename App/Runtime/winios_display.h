/* Copy of vendor/wine include/wine/winios_display.h (branch winios/m3-display).
 * Keep in sync: scripts/stage-wine-runtime.sh --gui copies the current one to build/wine-runtime/include. */
/*
 * WiniOS: interface between the UIKit display driver (wineuikit.so) and the iOS app
 *
 * Copyright 2026 WiniOS contributors
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 */

/*
 * Plain C, no Wine headers needed: the app copies this file.
 *
 * The app composes every Windows top-level window into one desktop image (a virtual desktop)
 * from what the driver reports, shows it and feeds input back. Several Windows processes can
 * run in the app, each with its own copy of the driver; they all report to the one app, so
 * their windows share the desktop (docs/m5/multiprocess.md). Call sequence in the app, for
 * each process:
 *
 *     void *drv = dlopen( ".../wine/lib/wine/aarch64-unix/wineuikit.so", RTLD_NOW | RTLD_LOCAL );
 *     winios_display_set_host_fn set_host = dlsym( drv, "__wine_uikit_set_host" );
 *     set_host( &host );                    // before __wine_main()
 *     ... Wine starts; the first window makes win32u load wineuikit.drv ...
 *     __wine_uikit_pointer_event( x, y, WINIOS_POINTER_MOVE | WINIOS_POINTER_LEFT_DOWN, 0 );
 *
 * Without a host table the driver refuses to load and Wine falls back to its null driver
 * (windows can't be created).
 */

#ifndef __WINE_WINIOS_DISPLAY_H
#define __WINE_WINIOS_DISPLAY_H

#ifdef __cplusplus
extern "C" {
#endif

#define WINIOS_DISPLAY_HOST_VERSION 2   /* 2: the app is the compositor */

#ifndef WINIOS_DISPLAY_API
# define WINIOS_DISPLAY_API __attribute__((visibility("default")))
#endif

struct winios_display_info
{
    int width;      /* desktop size in Windows pixels */
    int height;
    int dpi;        /* DPI Windows should use for it; 0 = 96 */
};

/* New content of a top-level window (or of the desktop window): the dirty part of its surface.
 * The app copies it during the call. */
struct winios_window_flush
{
    unsigned long long hwnd;
    int          left, top;             /* where the surface starts in the window's visible rect */
    int          width, height;         /* size of the surface */
    int          dirty_left, dirty_top, dirty_right, dirty_bottom;  /* relative to the surface, inside it */
    const void  *bits;                  /* the whole surface: 32-bit BGRX or premultiplied BGRA, top-down */
    int          stride;                /* bytes per row */
    int          per_pixel_alpha;       /* the bits have an alpha channel */
    unsigned int alpha;                 /* 0...255 for the whole window, if not per_pixel_alpha */
    int          has_color_key;
    unsigned int color_key;             /* 0xRRGGBB pixels that are transparent */
    const void  *shape;                 /* 1 bit per pixel, MSB first, 1 = part of the window; or NULL */
    int          shape_stride;
};

/* Functions the app provides. They are called on Wine threads, also with win32u's surface locks
 * held: they must not block for long and must not call back into the driver or into Wine. The app
 * knows from the calling thread which Windows process a call comes from. Windows of a process that
 * ends without destroying them are the app's to remove. */
struct winios_display_host
{
    unsigned int size;      /* sizeof(struct winios_display_host) */
    unsigned int version;   /* WINIOS_DISPLAY_HOST_VERSION */

    /* Size of the desktop. Called once in each process, when the driver is loaded. 0 on success. */
    int  (*get_display_info)( struct winios_display_info *info );

    /* A process that finds no desktop window has to create it, but only one may do so at a time.
     * claim_desktop is nonzero for the one that may; it then looks for the window again and calls
     * desktop_created when there is one, its own or not. If it ends before that, the next may. */
    int  (*claim_desktop)(void);
    void (*desktop_created)(void);

    /* ---- windows. hwnd: a top-level window, or the desktop window */
    void (*window_flush)( const struct winios_window_flush *flush );
    /* Visible rect on the desktop, after every change of position, size or visibility. */
    void (*window_update)( unsigned long long hwnd, int left, int top, int right, int bottom, int visible );
    void (*window_destroy)( unsigned long long hwnd );
    /* Z order of the top-level windows of all processes, topmost first, without the desktop
     * window. Processes may read the list from the server at the same time: get a ticket before
     * reading it. zorder_set returns nonzero if a list with a later ticket is already in place;
     * that one may lack the caller's change, so read the list again with a new ticket. */
    unsigned long long (*zorder_ticket)(void);
    int  (*zorder_set)( unsigned long long ticket, unsigned long long desktop,
                        const unsigned long long *hwnds, unsigned int count );

    /* ---- cursor (winios_input.h has what the app does with it) */
    void (*cursor_set)( int visible );
    void (*cursor_warp)( int x, int y );                                    /* SetCursorPos */
    void (*cursor_clip)( int clipped, int left, int top, int right, int bottom );  /* ClipCursor */

    /* ---- Vulkan (docs/m4/graphics.md). metal_surface_create NULL means "no Vulkan on screen"
     * (Vulkan still renders, to a headless surface).
     *
     * One CAMetalLayer per Vulkan surface of a Windows window. The driver hands the layer to
     * MoltenVK (VK_EXT_metal_surface), which renders into it from the program's own threads;
     * the app shows the layer above the desktop image, without the parts that windows above
     * it cover. Main-thread work (adding the layer to a view, moving it) has to be dispatched
     * by the app. */

    /* A Windows window wants a Vulkan surface: return a new CAMetalLayer (as a retained
     * pointer, CFBridgingRetain), or NULL. hwnd is for log messages only. */
    void *(*metal_surface_create)( unsigned long long hwnd );
    /* Where the surface is: its top-level window, its client rectangle in desktop image pixels,
     * and whether it can be seen. Called after create and whenever the window moves, changes size,
     * is shown or hidden. */
    void (*metal_surface_update)( void *layer, unsigned long long toplevel,
                                  int left, int top, int right, int bottom, int visible );
    /* The program presented a frame (after vkQueuePresentKHR, on the rendering thread). */
    void (*metal_surface_presented)( void *layer );
    /* The surface is gone: release the layer. */
    void (*metal_surface_destroy)( void *layer );
};

/* pointer event flags (same values as the Win32 MOUSEEVENTF_* flags) */
#define WINIOS_POINTER_MOVE        0x0001
#define WINIOS_POINTER_LEFT_DOWN   0x0002
#define WINIOS_POINTER_LEFT_UP     0x0004
#define WINIOS_POINTER_RIGHT_DOWN  0x0008
#define WINIOS_POINTER_RIGHT_UP    0x0010
#define WINIOS_POINTER_MIDDLE_DOWN 0x0020
#define WINIOS_POINTER_MIDDLE_UP   0x0040
#define WINIOS_POINTER_WHEEL       0x0800   /* wheel = delta, 120 per notch, > 0 away from the user */

/* key event flags */
#define WINIOS_KEY_UP              0x0001
#define WINIOS_KEY_EXTENDED        0x0002   /* scancode has the 0xE0 prefix */
#define WINIOS_KEY_UNICODE         0x0004   /* scancode is a UTF-16 code unit, not a key: the focus window
                                             * gets it as WM_CHAR (text from an on-screen keyboard) */

/* Functions exported by wineuikit.so. The event functions may be called from any thread
 * (normally the app's main thread); events are queued and delivered by a thread that the
 * driver runs in its process. With several processes any of them can deliver: the wineserver
 * finds the window. They return 0, or -1 if the driver isn't running or the queue is full. */

/* Sets the host table (copied). Returns 0, -1 for a bad table, -2 if the driver already runs. */
extern WINIOS_DISPLAY_API int __wine_uikit_set_host( const struct winios_display_host *host );
/* x, y: desktop pixel coordinates. */
extern WINIOS_DISPLAY_API int __wine_uikit_pointer_event( int x, int y, unsigned int flags, int wheel );
/* scancode: PC keyboard scan code set 1 (make code, without the 0xE0 prefix), or a UTF-16 code
 * unit with WINIOS_KEY_UNICODE. */
extern WINIOS_DISPLAY_API int __wine_uikit_key_event( unsigned int scancode, unsigned int flags );
/* Nonzero once the Windows desktop exists and this process can deliver events. */
extern WINIOS_DISPLAY_API int __wine_uikit_is_running(void);

typedef int (*winios_display_set_host_fn)( const struct winios_display_host *host );
typedef int (*winios_display_pointer_event_fn)( int x, int y, unsigned int flags, int wheel );
typedef int (*winios_display_key_event_fn)( unsigned int scancode, unsigned int flags );
typedef int (*winios_display_is_running_fn)(void);

#ifdef __cplusplus
}
#endif

#endif /* __WINE_WINIOS_DISPLAY_H */
