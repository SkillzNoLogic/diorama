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
 * The driver composes every Windows top-level window into one desktop image (a virtual
 * desktop). The app shows that image and feeds input back. Call sequence in the app:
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

#define WINIOS_DISPLAY_HOST_VERSION 1

#ifndef WINIOS_DISPLAY_API
# define WINIOS_DISPLAY_API __attribute__((visibility("default")))
#endif

struct winios_display_info
{
    int width;      /* desktop size in Windows pixels */
    int height;
    int dpi;        /* DPI Windows should use for it; 0 = 96 */
};

/* Functions the app provides. They are called on Wine threads, with a driver lock held:
 * they must not block for long and must not call back into the driver or into Wine. */
struct winios_display_host
{
    unsigned int size;      /* sizeof(struct winios_display_host) */
    unsigned int version;   /* WINIOS_DISPLAY_HOST_VERSION */

    /* Size of the desktop. Called once, when the driver is loaded. Return 0 on success. */
    int  (*get_display_info)( struct winios_display_info *info );

    /* A rectangle of the desktop image changed. pixels points to the whole image: 32-bit
     * BGRA (byte order B, G, R, A; alpha always 255), top-down, stride bytes per row.
     * The image belongs to the driver and keeps its address and size until the process
     * exits, but its contents change at any time: copy what is needed during the call. */
    void (*present)( const void *pixels, int width, int height, int stride,
                     int left, int top, int right, int bottom );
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
 * (normally the app's main thread); events are queued and delivered by the Windows
 * desktop thread. They return 0, or -1 if the driver isn't running or the queue is full. */

/* Sets the host table (copied). Returns 0, -1 for a bad table, -2 if the driver already runs. */
extern WINIOS_DISPLAY_API int __wine_uikit_set_host( const struct winios_display_host *host );
/* x, y: desktop pixel coordinates. */
extern WINIOS_DISPLAY_API int __wine_uikit_pointer_event( int x, int y, unsigned int flags, int wheel );
/* scancode: PC keyboard scan code set 1 (make code, without the 0xE0 prefix), or a UTF-16 code
 * unit with WINIOS_KEY_UNICODE. */
extern WINIOS_DISPLAY_API int __wine_uikit_key_event( unsigned int scancode, unsigned int flags );
/* Nonzero once the Windows desktop exists and events are delivered. */
extern WINIOS_DISPLAY_API int __wine_uikit_is_running(void);

typedef int (*winios_display_set_host_fn)( const struct winios_display_host *host );
typedef int (*winios_display_pointer_event_fn)( int x, int y, unsigned int flags, int wheel );
typedef int (*winios_display_key_event_fn)( unsigned int scancode, unsigned int flags );
typedef int (*winios_display_is_running_fn)(void);

#ifdef __cplusplus
}
#endif

#endif /* __WINE_WINIOS_DISPLAY_H */
