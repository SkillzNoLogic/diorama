// Host side of the input interface (wi_input.h, winios_input.h, docs/m4/input.md).
#include "wi_input.h"
#include "wi_display.h"
#include "wi_lock.h"
#include "winios_input.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

bool wi_input_driver_supported(void) { return wi_display_active(); }

int wi_input_mouse(int x, int y, unsigned int flags, int data) { return wi_display_mouse(x, y, flags, data); }

// ---- the cursor --------------------------------------------------------------------------
static os_unfair_lock g_cursor_lock = OS_UNFAIR_LOCK_INIT;
static wi_cursor_state g_cursor = { .visible = true };
static int g_hidden_by, g_clipped_by;       // slots
static atomic_bool g_cursor_changed;        // the UI polls it from its display link

/// g_cursor_lock held.
static void cursor_changed(void) {
    if (!++g_cursor.serial) g_cursor.serial = 1;
    atomic_store(&g_cursor_changed, true);
}

void wi_input_cursor_set(int visible) {
    int slot = wi_display_current_slot();
    sigset_t old = wi_lock(&g_cursor_lock);
    g_hidden_by = slot;
    if (g_cursor.visible != (visible != 0)) {
        g_cursor.visible = visible != 0;
        cursor_changed();
    }
    wi_unlock(&g_cursor_lock, old);
}

void wi_input_cursor_warp(int x, int y) {
    sigset_t old = wi_lock(&g_cursor_lock);
    g_cursor.warp_x = x;
    g_cursor.warp_y = y;
    g_cursor.warp_serial++;
    cursor_changed();
    wi_unlock(&g_cursor_lock, old);
}

void wi_input_cursor_clip(int clipped, int left, int top, int right, int bottom) {
    int slot = wi_display_current_slot();
    sigset_t old = wi_lock(&g_cursor_lock);
    if (clipped) g_clipped_by = slot;
    if (g_cursor.clipped != (clipped != 0) || g_cursor.clip_left != left || g_cursor.clip_top != top ||
        g_cursor.clip_right != right || g_cursor.clip_bottom != bottom) {
        g_cursor.clipped = clipped != 0;
        g_cursor.clip_left = left; g_cursor.clip_top = top; g_cursor.clip_right = right; g_cursor.clip_bottom = bottom;
        cursor_changed();
    }
    wi_unlock(&g_cursor_lock, old);
}

void wi_input_cursor_reset(int slot) {
    sigset_t old = wi_lock(&g_cursor_lock);
    if (slot < 0 || g_hidden_by == slot) g_cursor.visible = true;
    if (slot < 0 || g_clipped_by == slot) {
        g_cursor.clipped = false;
        g_cursor.clip_left = g_cursor.clip_top = g_cursor.clip_right = g_cursor.clip_bottom = 0;
    }
    cursor_changed();
    wi_unlock(&g_cursor_lock, old);
}

wi_cursor_state wi_input_cursor_state(void) {
    if (!wi_display_active()) return (wi_cursor_state){ .known = false, .visible = true };
    sigset_t old = wi_lock(&g_cursor_lock);
    wi_cursor_state s = g_cursor;
    wi_unlock(&g_cursor_lock, old);
    s.known = true;
    return s;
}

bool wi_input_cursor_take_changed(void) { return atomic_exchange(&g_cursor_changed, false); }

// ---- gamepads ------------------------------------------------------------------------------
static struct winios_gamepad_block g_block __attribute__((aligned(64)));

void wi_input_publish_gamepads(void) {
    g_block.magic = WINIOS_GAMEPAD_MAGIC;
    g_block.version = WINIOS_GAMEPAD_VERSION;
    g_block.size = sizeof(g_block);
    g_block.slot_size = sizeof(g_block.slots[0]);
    char value[32];
    snprintf(value, sizeof value, "%lx", (unsigned long)(uintptr_t)&g_block);
    setenv(WINIOS_GAMEPAD_ENV, value, 1);
}

void wi_input_set_gamepad(int slot, const wi_gamepad *pad) {
    if (slot < 0 || slot >= WINIOS_GAMEPAD_COUNT || !pad) return;
    struct winios_gamepad_slot *s = &g_block.slots[slot];
    // seqlock: odd while writing (one writer: the hub, under its lock)
    unsigned int seq = __atomic_load_n(&s->sequence, __ATOMIC_RELAXED);
    __atomic_store_n(&s->sequence, seq + 1, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    __atomic_store_n(&s->connected, pad->connected ? 1u : 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&s->packet, __atomic_load_n(&s->packet, __ATOMIC_RELAXED) + 1, __ATOMIC_RELAXED);
    __atomic_store_n(&s->buttons, pad->buttons, __ATOMIC_RELAXED);
    __atomic_store_n(&s->left_trigger, pad->left_trigger, __ATOMIC_RELAXED);
    __atomic_store_n(&s->right_trigger, pad->right_trigger, __ATOMIC_RELAXED);
    __atomic_store_n(&s->thumb_lx, pad->lx, __ATOMIC_RELAXED);
    __atomic_store_n(&s->thumb_ly, pad->ly, __ATOMIC_RELAXED);
    __atomic_store_n(&s->thumb_rx, pad->rx, __ATOMIC_RELAXED);
    __atomic_store_n(&s->thumb_ry, pad->ry, __ATOMIC_RELAXED);
    __atomic_store_n(&s->vendor_id, pad->vendor_id, __ATOMIC_RELAXED);
    __atomic_store_n(&s->product_id, pad->product_id, __ATOMIC_RELAXED);
    __atomic_store_n(&s->has_rumble, pad->has_rumble ? 1 : 0, __ATOMIC_RELAXED);
    __atomic_store_n(&s->battery_type, pad->battery_type, __ATOMIC_RELAXED);
    __atomic_store_n(&s->battery_level, pad->battery_level, __ATOMIC_RELAXED);
    __atomic_store_n(&s->sequence, seq + 2, __ATOMIC_RELEASE);
}

unsigned int wi_input_rumble(int slot, uint16_t *left, uint16_t *right) {
    if (slot < 0 || slot >= WINIOS_GAMEPAD_COUNT) return 0;
    struct winios_gamepad_slot *s = &g_block.slots[slot];
    unsigned int serial = __atomic_load_n(&s->rumble_serial, __ATOMIC_ACQUIRE);
    if (left) *left = __atomic_load_n(&s->rumble_left, __ATOMIC_RELAXED);
    if (right) *right = __atomic_load_n(&s->rumble_right, __ATOMIC_RELAXED);
    return serial;
}
