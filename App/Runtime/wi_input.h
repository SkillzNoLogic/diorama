#ifndef WINIOS_WI_INPUT_H
#define WINIOS_WI_INPUT_H
// Host side of the input interface of Wine's UIKit driver and XInput DLLs (winios_input.h,
// docs/m4/input.md): relative mouse motion and the extra buttons / horizontal wheel, the
// cursor state of the Windows program (ClipCursor, hidden cursor, SetCursorPos), and the
// gamepad block the XInput DLLs read. The input hub (App/Input) is the only caller.

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/// __wine_uikit_mouse_event (WINIOS_MOUSE_* flags). -1 if the desktop isn't running.
int wi_input_mouse(int x, int y, unsigned int flags, int data);
/// A driver is loaded (false before Wine started).
bool wi_input_driver_supported(void);

/// Host functions (struct winios_display_host, Wine threads). The cursor belongs to the desktop:
/// the process whose window it is in, or that clips it, reports it.
void wi_input_cursor_set(int visible);
void wi_input_cursor_warp(int x, int y);
void wi_input_cursor_clip(int clipped, int left, int top, int right, int bottom);
/// wi_display.c: the process in `slot` is gone (what it clipped or hid is no longer), or -1: a new
/// desktop.
void wi_input_cursor_reset(int slot);

typedef struct {
    bool known;          // false: no driver support (then: visible, not clipped)
    bool visible;
    bool clipped;
    int clip_left, clip_top, clip_right, clip_bottom;
    unsigned int serial;
    unsigned int warp_serial;
    int warp_x, warp_y;
} wi_cursor_state;
wi_cursor_state wi_input_cursor_state(void);
/// True once after each change.
bool wi_input_cursor_take_changed(void);

/// Puts the address of the gamepad block into WINIOS_GAMEPAD_BLOCK. Must run before Wine
/// starts (the Windows process environment is built from the Unix one at start).
void wi_input_publish_gamepads(void);

typedef struct {
    bool connected;
    uint16_t buttons;            // XINPUT_GAMEPAD_* bits
    uint8_t left_trigger, right_trigger;
    int16_t lx, ly, rx, ry;
    uint16_t vendor_id, product_id;
    bool has_rumble;
    uint8_t battery_type, battery_level;
} wi_gamepad;
/// Writes a slot (0...3) of the block; XInputGetState sees it at once.
void wi_input_set_gamepad(int slot, const wi_gamepad *pad);
/// Motor speeds XInputSetState wrote last (0...65535). Returns the rumble serial: it changes
/// with every XInputSetState.
unsigned int wi_input_rumble(int slot, uint16_t *left, uint16_t *right);

#ifdef __cplusplus
}
#endif
#endif
