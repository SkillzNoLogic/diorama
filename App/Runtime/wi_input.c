// Host side of the input interface (wi_input.h, winios_input.h, docs/m4/input.md).
#include "wi_input.h"
#include "winios_input.h"

#include <dlfcn.h>
#include <mach-o/dyld.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static pthread_once_t g_once = PTHREAD_ONCE_INIT;
static winios_input_mouse_event_fn g_mouse;
static winios_input_get_cursor_state_fn g_cursor;
static atomic_bool g_cursor_changed;

// wineuikit.so is loaded by wi_display_install (RTLD_LOCAL): find it among the loaded images
// instead of asking wi_display.c for its handle.
static void resolve(void) {
    uint32_t n = _dyld_image_count();
    for (uint32_t i = 0; i < n; i++) {
        const char *name = _dyld_get_image_name(i);
        size_t len = name ? strlen(name) : 0;
        if (len < 13 || strcmp(name + len - 13, "/wineuikit.so")) continue;
        void *h = dlopen(name, RTLD_NOW | RTLD_NOLOAD | RTLD_LOCAL);
        if (!h) continue;
        g_mouse = (winios_input_mouse_event_fn)dlsym(h, "__wine_uikit_mouse_event");
        g_cursor = (winios_input_get_cursor_state_fn)dlsym(h, "__wine_uikit_get_cursor_state");
        return;
    }
}

static bool ready(void) {
    static atomic_bool done;
    if (atomic_load(&done)) return true;
    // Only once the driver is loaded: before that, try again next time.
    uint32_t n = _dyld_image_count();
    bool loaded = false;
    for (uint32_t i = 0; i < n && !loaded; i++) {
        const char *name = _dyld_get_image_name(i);
        loaded = name && strstr(name, "/wineuikit.so") != NULL;
    }
    if (!loaded) return false;
    pthread_once(&g_once, resolve);
    atomic_store(&done, true);
    return true;
}

bool wi_input_driver_supported(void) { return ready() && g_mouse && g_cursor; }

int wi_input_mouse(int x, int y, unsigned int flags, int data) {
    if (!ready() || !g_mouse) return -1;
    return g_mouse(x, y, flags, data);
}

wi_cursor_state wi_input_cursor_state(void) {
    wi_cursor_state s = { .known = false, .visible = true };
    if (!ready() || !g_cursor) return s;
    struct winios_cursor_state c = { .size = sizeof(c) };
    if (g_cursor(&c)) return s;
    s.known = true;
    s.visible = c.visible != 0;
    s.clipped = c.clipped != 0;
    s.clip_left = c.clip_left; s.clip_top = c.clip_top; s.clip_right = c.clip_right; s.clip_bottom = c.clip_bottom;
    s.serial = c.serial;
    s.warp_serial = c.warp_serial;
    s.warp_x = c.warp_x; s.warp_y = c.warp_y;
    return s;
}

// Looked up by the driver with dlsym(RTLD_DEFAULT, WINIOS_CURSOR_CHANGED_HOOK). Wine thread,
// driver lock not held; only a flag (the app polls it from its display link).
__attribute__((visibility("default"), used)) void wi_input_cursor_state_changed(void) {
    atomic_store(&g_cursor_changed, true);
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
