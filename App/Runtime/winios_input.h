/*
 * WiniOS: input interface between Wine and the iOS app (mouse details, cursor state, gamepads)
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
 * Plain C, no Wine headers needed: the app copies this file (App/Runtime/winios_input.h).
 *
 * An addition to winios_display.h, in a file of its own so that the display interface and
 * struct winios_display_host keep their layout. Three parts:
 *
 * 1. __wine_uikit_mouse_event: everything a mouse can do (relative motion, the two extra
 *    buttons, the horizontal wheel). __wine_uikit_pointer_event stays what it was: an
 *    absolute position with the left / right / middle buttons and the vertical wheel.
 *
 * 2. Cursor state: what the Windows program did with the cursor (ClipCursor, a hidden
 *    cursor, SetCursorPos). The app uses it to decide when a mouse is captured (relative
 *    motion) and where to draw its own pointer.
 *
 * 3. Gamepads: a block of memory owned by the app that the XInput DLLs read. The driver
 *    stack (winebus.sys, HID) does not run on iOS, and everything is one process, so the
 *    DLLs find the block through an environment variable and read it directly.
 */

#ifndef __WINE_WINIOS_INPUT_H
#define __WINE_WINIOS_INPUT_H

#ifdef __cplusplus
extern "C" {
#endif

#ifndef WINIOS_DISPLAY_API
# define WINIOS_DISPLAY_API __attribute__((visibility("default")))
#endif

/* ---- 1. mouse ---------------------------------------------------------------------------- */

/* flags of __wine_uikit_mouse_event (the values of the Win32 MOUSEEVENTF_* flags) */
#define WINIOS_MOUSE_MOVE          0x0001   /* x, y: motion; relative unless WINIOS_MOUSE_ABSOLUTE */
#define WINIOS_MOUSE_LEFT_DOWN     0x0002
#define WINIOS_MOUSE_LEFT_UP       0x0004
#define WINIOS_MOUSE_RIGHT_DOWN    0x0008
#define WINIOS_MOUSE_RIGHT_UP      0x0010
#define WINIOS_MOUSE_MIDDLE_DOWN   0x0020
#define WINIOS_MOUSE_MIDDLE_UP     0x0040
#define WINIOS_MOUSE_X_DOWN        0x0080   /* data: WINIOS_MOUSE_XBUTTON1 or 2 */
#define WINIOS_MOUSE_X_UP          0x0100
#define WINIOS_MOUSE_WHEEL         0x0800   /* data: delta, 120 per notch, > 0 away from the user */
#define WINIOS_MOUSE_HWHEEL        0x1000   /* data: delta, 120 per notch, > 0 to the right */
#define WINIOS_MOUSE_ABSOLUTE      0x8000   /* x, y: desktop pixel coordinates */

#define WINIOS_MOUSE_XBUTTON1      1        /* "back" */
#define WINIOS_MOUSE_XBUTTON2      2        /* "forward" */

/* Exported by wineuikit.so. May be called from any thread; queued and delivered by the Windows
 * desktop thread like the other events. Returns 0, or -1 if the driver isn't running.
 * Relative motion is in desktop pixels and is not accelerated: programs that read raw input
 * (WM_INPUT) get exactly these deltas, and the cursor moves by them. */
extern WINIOS_DISPLAY_API int __wine_uikit_mouse_event( int x, int y, unsigned int flags, int data );
typedef int (*winios_input_mouse_event_fn)( int x, int y, unsigned int flags, int data );

/* ---- 2. cursor state --------------------------------------------------------------------- */

struct winios_cursor_state
{
    unsigned int size;          /* in: sizeof(struct winios_cursor_state) */
    unsigned int serial;        /* changes whenever a field below changes */
    int          visible;       /* 0: the Windows program hides the cursor (ShowCursor / SetCursor(NULL)) */
    int          clipped;       /* 1: the cursor is confined (ClipCursor, or a full-screen window is active) */
    int          clip_left;     /* the rectangle, desktop pixels; valid if clipped */
    int          clip_top;
    int          clip_right;
    int          clip_bottom;
    unsigned int warp_serial;   /* changes with every SetCursorPos */
    int          warp_x;        /* where the last SetCursorPos put the cursor */
    int          warp_y;
};

/* Exported by wineuikit.so. Any thread. Returns 0, or -1 for a bad size. Before the driver
 * runs: visible, not clipped. */
extern WINIOS_DISPLAY_API int __wine_uikit_get_cursor_state( struct winios_cursor_state *state );
typedef int (*winios_input_get_cursor_state_fn)( struct winios_cursor_state *state );

/* If the app has a function of this name (the driver looks it up once with
 * dlsym( RTLD_DEFAULT )), the driver calls it after every change of the cursor state, on the
 * Wine thread that made the change: don't block, don't call into Wine; fetch the state with
 * __wine_uikit_get_cursor_state() later or from there. */
#define WINIOS_CURSOR_CHANGED_HOOK "wi_input_cursor_state_changed"
typedef void (*winios_input_cursor_changed_fn)(void);

/* ---- 3. gamepads ------------------------------------------------------------------------- */

/* The app sets this environment variable before Wine starts: the address of its
 * struct winios_gamepad_block as a hexadecimal number (no prefix). Without it, or with a
 * block whose magic / version / sizes don't match, XInput reports no controllers. */
#define WINIOS_GAMEPAD_ENV     "WINIOS_GAMEPAD_BLOCK"
#define WINIOS_GAMEPAD_MAGIC   0x44415047u   /* "GPAD" */
#define WINIOS_GAMEPAD_VERSION 1
#define WINIOS_GAMEPAD_COUNT   4             /* XUSER_MAX_COUNT */

/* buttons: the XINPUT_GAMEPAD_* bits */
#define WINIOS_PAD_DPAD_UP        0x0001
#define WINIOS_PAD_DPAD_DOWN      0x0002
#define WINIOS_PAD_DPAD_LEFT      0x0004
#define WINIOS_PAD_DPAD_RIGHT     0x0008
#define WINIOS_PAD_START          0x0010
#define WINIOS_PAD_BACK           0x0020
#define WINIOS_PAD_LEFT_THUMB     0x0040
#define WINIOS_PAD_RIGHT_THUMB    0x0080
#define WINIOS_PAD_LEFT_SHOULDER  0x0100
#define WINIOS_PAD_RIGHT_SHOULDER 0x0200
#define WINIOS_PAD_GUIDE          0x0400     /* only XInputGetStateEx reports it */
#define WINIOS_PAD_A              0x1000
#define WINIOS_PAD_B              0x2000
#define WINIOS_PAD_X              0x4000
#define WINIOS_PAD_Y              0x8000

/* battery_type / battery_level: the XInput BATTERY_TYPE_* and BATTERY_LEVEL_* values */
#define WINIOS_PAD_BATTERY_WIRED   1
#define WINIOS_PAD_BATTERY_UNKNOWN 0xff

/* One controller. The app is the only writer of the state part and uses `sequence` as a
 * seqlock: it makes it odd, writes, makes it even again. A reader copies the fields and
 * starts over if `sequence` was odd or changed meanwhile. All fields are read and written
 * with atomic loads and stores of their own size. */
struct winios_gamepad_slot
{
    unsigned int   sequence;
    unsigned int   connected;       /* 0 / 1 */
    unsigned int   packet;          /* changes with every change of the state (XINPUT_STATE.dwPacketNumber) */
    unsigned short buttons;         /* WINIOS_PAD_* */
    unsigned char  left_trigger;    /* 0..255 */
    unsigned char  right_trigger;
    short          thumb_lx;        /* -32768..32767, right and up are positive */
    short          thumb_ly;
    short          thumb_rx;
    short          thumb_ry;
    unsigned short vendor_id;       /* for XInputGetCapabilitiesEx; 0 = 045E:028E */
    unsigned short product_id;
    unsigned char  has_rumble;      /* 1: the controller has motors */
    unsigned char  battery_type;
    unsigned char  battery_level;
    unsigned char  reserved;

    /* Written by the Windows side (XInputSetState): motor speeds 0..65535, then
     * rumble_serial is incremented. The app polls rumble_serial. */
    unsigned int   rumble_serial;
    unsigned short rumble_left;     /* low-frequency motor */
    unsigned short rumble_right;    /* high-frequency motor */
};

struct winios_gamepad_block
{
    unsigned int magic;             /* WINIOS_GAMEPAD_MAGIC */
    unsigned int version;           /* WINIOS_GAMEPAD_VERSION */
    unsigned int size;              /* sizeof(struct winios_gamepad_block) */
    unsigned int slot_size;         /* sizeof(struct winios_gamepad_slot) */
    struct winios_gamepad_slot slots[WINIOS_GAMEPAD_COUNT];
};

#ifdef __cplusplus
}
#endif

#endif /* __WINE_WINIOS_INPUT_H */
