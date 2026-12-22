// Host side of Wine's UIKit display driver: the compositor of the Windows desktop. See
// wi_display.h, docs/m3/display-driver.md and docs/m5/multiprocess.md (MP-3).
#include "wi_display.h"
#include "wi_input.h"
#include "wi_lock.h"
#include "wi_vulkan.h"
#include "wi_wine.h"
#include "winios_display.h"
#include "winios_input.h"

#include <CoreFoundation/CoreFoundation.h>
#include <ImageIO/ImageIO.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>

#define MAX_SLOTS 32
#define SLOT_BIT(k) (1u << (k))
#define DESKTOP_FILL_COLOR 0xff256f95u    // COLOR_BACKGROUND of the prefix; the driver has no surface for the desktop window

struct rect { int left, top, right, bottom; };

struct window {
    struct window *next;
    unsigned long long hwnd;
    int slot;                  // whose window it is
    struct rect rect;          // visible rect on the desktop
    int left, top;             // where the front buffer starts in it (not 0,0 for cropped surfaces)
    bool visible;
    bool opaque;               // no transparent pixels in the front buffer
    uint32_t *bits;            // front buffer: premultiplied BGRA, width * height
    int width, height;
};

struct layer {                 // a Vulkan surface (wi_vulkan.m)
    struct layer *next;
    void *handle;
    int slot;
    unsigned long long toplevel;
    struct rect rect;
    bool visible;
};

static os_unfair_lock g_lock = OS_UNFAIR_LOCK_INIT;   // everything down to g_stats
static int g_width, g_height, g_dpi;
static uint32_t *g_front;          // the desktop image
static bool g_have_image;
static bool g_blank;               // nothing but the desktop colour so far: g_front is not written yet
static struct rect g_dirty;        // since the last wi_display_copy_image()
static struct window *g_windows;
static struct layer *g_layers;
static unsigned long long *g_zorder;   // top-level windows of all processes, topmost first
static unsigned g_zorder_count;
static unsigned long long g_ticket, g_zorder_ticket;   // last one given out; the one of g_zorder
static unsigned long long g_desktop;   // the desktop window
static int g_claim = -1;           // slot that is about to create the desktop window
static uint32_t g_installed;       // slots with a driver
static uint32_t g_ending;          // of those, the ones that may not change the desktop any more
static bool g_window_shown;
static wi_display_stats g_stats;

static double g_t0;
static atomic_bool g_active;
static char g_error[256];
static int (*g_current_slot)(void);

// The driver of a process is unloaded when the process has ended (wi_display_uninstall). Every
// call into one holds g_driver_lock for reading.
struct driver {
    void *handle;                  // dlopen handle of its wineuikit.so
    winios_display_pointer_event_fn pointer;
    winios_display_key_event_fn key;
    winios_input_mouse_event_fn mouse;
    winios_display_is_running_fn running;
};
static pthread_rwlock_t g_driver_lock = PTHREAD_RWLOCK_INITIALIZER;
static struct driver g_drivers[MAX_SLOTS];
static atomic_uint g_no_input;     // slots whose process is ending
static atomic_int g_input_slot;    // who got the last input

static double now(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (double)tv.tv_sec + tv.tv_usec / 1e6;
}

int wi_display_current_slot(void) {
    int k = g_current_slot ? g_current_slot() : 0;
    return k >= 0 && k < MAX_SLOTS ? k : 0;
}

static int current_slot(void) { return wi_display_current_slot(); }

void wi_display_set_slot_lookup(int (*lookup)(void)) { g_current_slot = lookup; }

void wi_display_configure(int width, int height, int dpi) {
    sigset_t old = wi_lock(&g_lock);
    if (!g_active) {
        g_width = width;
        g_height = height;
        g_dpi = dpi;
    }
    wi_unlock(&g_lock, old);
}

CGSize wi_display_size(void) { return CGSizeMake(g_width, g_height); }
const char *wi_display_error(void) { return g_error; }
bool wi_display_active(void) { return g_active; }

// ---- rectangles ------------------------------------------------------------------------
static bool is_empty(const struct rect *r) { return r->left >= r->right || r->top >= r->bottom; }

static bool intersect(struct rect *dst, const struct rect *a, const struct rect *b) {
    struct rect r = { a->left > b->left ? a->left : b->left, a->top > b->top ? a->top : b->top,
                      a->right < b->right ? a->right : b->right, a->bottom < b->bottom ? a->bottom : b->bottom };
    *dst = r;
    return !is_empty(dst);
}

static void add_rect(struct rect *dst, const struct rect *r) {
    if (is_empty(r)) return;
    if (is_empty(dst)) { *dst = *r; return; }
    if (r->left < dst->left) dst->left = r->left;
    if (r->top < dst->top) dst->top = r->top;
    if (r->right > dst->right) dst->right = r->right;
    if (r->bottom > dst->bottom) dst->bottom = r->bottom;
}

// ---- windows (g_lock held) -------------------------------------------------------------
static struct window *find_window(unsigned long long hwnd) {
    for (struct window *w = g_windows; w; w = w->next) if (w->hwnd == hwnd) return w;
    return NULL;
}

static void drop_bits(struct window *w) {
    free(w->bits);
    w->bits = NULL;
    w->width = w->height = 0;
}

/// The record of a window of the calling process, or NULL if that process has no say any more.
static struct window *own_window(unsigned long long hwnd) {
    int slot = current_slot();
    if (!g_front || (g_ending & SLOT_BIT(slot))) return NULL;
    struct window *w = find_window(hwnd);
    if (w && w->slot != slot) {         // the handle has a new owner
        drop_bits(w);
        w->visible = false;
        w->slot = slot;
    }
    if (!w && (w = calloc(1, sizeof *w))) {
        w->hwnd = hwnd;
        w->slot = slot;
        w->next = g_windows;
        g_windows = w;
    }
    return w;
}

static void free_window(struct window *w) {
    for (struct window **p = &g_windows; *p; p = &(*p)->next)
        if (*p == w) { *p = w->next; break; }
    free(w->bits);
    free(w);
}

/// The part of the desktop that a window's front buffer covers. The surface is rounded up in
/// size, and cropped if the window is larger than the desktop: only what is inside the visible
/// rect is on screen.
static bool buffer_rect(const struct window *w, struct rect *r) {
    struct rect b = { w->rect.left + w->left, w->rect.top + w->top,
                      w->rect.left + w->left + w->width, w->rect.top + w->top + w->height };
    return intersect(r, &b, &w->rect);
}

static void blend_window(const struct window *w, const struct rect *rect) {
    int left = w->rect.left + w->left, top = w->rect.top + w->top;
    struct rect r;
    if (!buffer_rect(w, &r) || !intersect(&r, &r, rect)) return;
    int width = r.right - r.left;
    for (int y = r.top; y < r.bottom; y++) {
        const uint32_t *src = w->bits + (size_t)(y - top) * w->width + (r.left - left);
        uint32_t *dst = g_front + (size_t)y * g_width + r.left;
        if (w->opaque) { memcpy(dst, src, (size_t)width * sizeof *dst); continue; }
        for (int x = 0; x < width; x++) {
            uint32_t s = src[x], a = s >> 24;
            if (a == 255) dst[x] = s;
            else if (a) {
                uint32_t d = dst[x], inv = 255 - a;
                uint32_t rb = (((d & 0x00ff00ff) * inv + 0x00800080) >> 8) & 0x00ff00ff;
                uint32_t g = (((d & 0x0000ff00) * inv + 0x00008000) >> 8) & 0x0000ff00;
                dst[x] = 0xff000000 | ((s & 0x00ffffff) + (rb | g));
            }
        }
    }
}

/// Repaints a rectangle of the desktop image.
static void composite(const struct rect *damage) {
    struct rect rect, covered, screen = { 0, 0, g_width, g_height };
    struct window *w;
    if (!g_front || !intersect(&rect, damage, &screen)) return;
    double t = now();
    if (g_blank) {
        bool any = false;
        for (w = g_windows; w && !any; w = w->next) any = w->visible && w->bits;
        if (!any) { add_rect(&g_dirty, &rect); return; }
        g_blank = false;
        for (size_t i = 0, n = (size_t)g_width * (size_t)g_height; i < n; i++) g_front[i] = DESKTOP_FILL_COLOR;
        rect = screen;
    }

    // start with the highest opaque window that covers the whole rectangle
    int count = (int)g_zorder_count, first = count;
    for (int i = 0; i < count && first == count; i++) {
        if (!(w = find_window(g_zorder[i])) || !w->visible || !w->bits || !w->opaque) continue;
        if (buffer_rect(w, &covered) && covered.left <= rect.left && covered.top <= rect.top &&
            covered.right >= rect.right && covered.bottom >= rect.bottom) first = i;
    }
    if (first == count) {
        for (int y = rect.top; y < rect.bottom; y++) {
            uint32_t *dst = g_front + (size_t)y * g_width;
            for (int x = rect.left; x < rect.right; x++) dst[x] = DESKTOP_FILL_COLOR;
        }
        if ((w = find_window(g_desktop)) && w->bits) blend_window(w, &rect);
        first = count - 1;
    }
    for (int i = first; i >= 0; i--)
        if ((w = find_window(g_zorder[i])) && w->visible && w->bits) blend_window(w, &rect);

    add_rect(&g_dirty, &rect);
    g_stats.presents++;
    g_stats.pixels += (unsigned long long)(rect.right - rect.left) * (unsigned long long)(rect.bottom - rect.top);
    g_stats.present_seconds += now() - t;
}

// ---- which part of each Vulkan surface can be seen (g_lock held) -------------------------
#define MAX_PARTS 64

/// Takes `cut` out of the rectangles; returns how many there are then, or -1 if too many.
static int subtract(struct rect *parts, int count, const struct rect *cut) {
    struct rect out[MAX_PARTS], c;
    int n = 0;
    for (int i = 0; i < count; i++) {
        struct rect p = parts[i];
        if (n + 4 > MAX_PARTS) return -1;
        if (!intersect(&c, &p, cut)) { out[n++] = p; continue; }
        if (p.top < c.top) out[n++] = (struct rect){ p.left, p.top, p.right, c.top };
        if (c.bottom < p.bottom) out[n++] = (struct rect){ p.left, c.bottom, p.right, p.bottom };
        if (p.left < c.left) out[n++] = (struct rect){ p.left, c.top, c.left, c.bottom };
        if (c.right < p.right) out[n++] = (struct rect){ c.right, c.top, p.right, c.bottom };
    }
    memcpy(parts, out, (size_t)n * sizeof *parts);
    return n;
}

/// After every change of windows, Z order or surfaces. The app shows the surfaces above the whole
/// desktop image, so what is above them on the Windows desktop has to be cut out of them.
static void update_layers(void) {
    static int hide_covered = -1;       // WINIOS_VK_COVER=hide: a partly covered surface disappears
    if (!g_layers) return;
    if (hide_covered < 0) {
        const char *env = getenv("WINIOS_VK_COVER");
        hide_covered = env && !strcmp(env, "hide");
    }
    for (struct layer *l = g_layers; l; l = l->next) {
        struct rect parts[MAX_PARTS] = { l->rect }, r;
        struct window *top = find_window(l->toplevel), *w;
        int n = l->visible && top && top->visible && !is_empty(&l->rect) ? 1 : 0;
        unsigned z = 0;
        while (z < g_zorder_count && g_zorder[z] != l->toplevel) z++;
        if (z == g_zorder_count) n = 0;
        for (unsigned i = 0; i < z && n > 0; i++) {
            if (!(w = find_window(g_zorder[i])) || !w->visible) continue;
            if (w->bits && buffer_rect(w, &r)) n = subtract(parts, n, &r);
            for (struct layer *o = g_layers; o && n > 0; o = o->next)     // it may show nothing else
                if (o->toplevel == w->hwnd && o->visible) n = subtract(parts, n, &o->rect);
        }
        bool whole = n == 1 && !memcmp(parts, &l->rect, sizeof l->rect);
        if (n < 0 || (hide_covered && !whole)) n = 0;
        _Static_assert(sizeof(struct rect) == 4 * sizeof(int), "wi_vulkan_surface_stack takes int[4]");
        wi_vulkan_surface_stack(l->handle, (int)(g_zorder_count - z), whole ? -1 : n, (const int (*)[4])parts);
    }
}

// ---- host table (called on Wine threads) -------------------------------------------------
static int h_get_display_info(struct winios_display_info *info) {
    if (g_width <= 0 || g_height <= 0) return -1;
    info->width = g_width;
    info->height = g_height;
    info->dpi = g_dpi;
    // A driver starts, so there will be windows: show the empty desktop.
    double t = 0;
    sigset_t old = wi_lock(&g_lock);
    if (g_front && !g_have_image) {
        struct rect all = { 0, 0, g_width, g_height };
        g_have_image = true;
        composite(&all);
        g_stats.first_present_time = t = now() - g_t0;
    }
    wi_unlock(&g_lock, old);
    if (t) wi_wine_log("display: first present %dx%d at +%.3f s", info->width, info->height, t);
    return 0;
}

static int h_claim_desktop(void) {
    int slot = current_slot();
    sigset_t old = wi_lock(&g_lock);
    if (g_claim < 0) g_claim = slot;
    bool mine = g_claim == slot;
    wi_unlock(&g_lock, old);
    return mine;
}

static void h_desktop_created(void) {
    int slot = current_slot();
    sigset_t old = wi_lock(&g_lock);
    if (g_claim == slot) g_claim = -1;
    wi_unlock(&g_lock, old);
}

static bool resize_front_buffer(struct window *w, int width, int height) {
    if (w->bits && w->width == width && w->height == height) return true;
    size_t count = (size_t)width * (size_t)height;
    uint32_t *bits = calloc(count, sizeof *bits);
    if (!bits) return false;
    // the desktop window is only ever erased in parts (where a window went away)
    if (w->hwnd == g_desktop) for (size_t i = 0; i < count; i++) bits[i] = DESKTOP_FILL_COLOR;
    if (w->bits) {      // keep what it showed
        int cw = width < w->width ? width : w->width, ch = height < w->height ? height : w->height;
        for (int y = 0; y < ch; y++)
            memcpy(bits + (size_t)y * width, w->bits + (size_t)y * w->width, (size_t)cw * sizeof *bits);
        free(w->bits);
    } else w->opaque = true;    // until a flush says otherwise
    w->bits = bits;
    w->width = width;
    w->height = height;
    return true;
}

static void h_window_flush(const struct winios_window_flush *f) {
    if (f->width <= 0 || f->height <= 0) return;
    bool first = false;
    double t = 0;
    int slot = current_slot();
    sigset_t old = wi_lock(&g_lock);
    struct window *w = own_window(f->hwnd);
    bool had_bits = w && w->bits;
    if (!w || !resize_front_buffer(w, f->width, f->height)) { wi_unlock(&g_lock, old); return; }
    w->left = f->left;
    w->top = f->top;
    int l = f->dirty_left, r = f->dirty_right;
    for (int y = f->dirty_top; y < f->dirty_bottom; y++) {
        const uint32_t *src = (const uint32_t *)((const uint8_t *)f->bits + (size_t)y * (size_t)f->stride);
        uint32_t *dst = w->bits + (size_t)y * f->width;
        if (f->per_pixel_alpha) {
            if (r > l) memcpy(dst + l, src + l, (size_t)(r - l) * sizeof *dst);
        } else if (f->alpha == 255) {
            for (int x = l; x < r; x++) dst[x] = src[x] | 0xff000000;
        } else {
            for (int x = l; x < r; x++)
                dst[x] = f->alpha << 24 | ((src[x] >> 16 & 0xff) * f->alpha / 255) << 16 |
                         ((src[x] >> 8 & 0xff) * f->alpha / 255) << 8 | (src[x] & 0xff) * f->alpha / 255;
        }
        if (f->has_color_key)
            for (int x = l; x < r; x++) if ((src[x] & 0x00ffffff) == f->color_key) dst[x] = 0;
        if (f->shape) {
            const uint8_t *shape = (const uint8_t *)f->shape + (size_t)y * (size_t)f->shape_stride;
            for (int x = l; x < r; x++) if (!(shape[x / 8] & (0x80 >> (x & 7)))) dst[x] = 0;
        }
    }
    w->opaque = !f->per_pixel_alpha && f->alpha == 255 && !f->has_color_key && !f->shape;
    if (w->visible) {
        int x = w->rect.left + w->left, y = w->rect.top + w->top;
        struct rect damage = { x + l, y + f->dirty_top, x + r, y + f->dirty_bottom };
        composite(&damage);
        if (!had_bits) update_layers();
        if (!g_window_shown && w->hwnd != g_desktop) {
            g_window_shown = first = true;
            t = now() - g_t0;
        }
    }
    wi_unlock(&g_lock, old);
    if (first) wi_wine_log("display: first window on screen (%dx%d, slot %d) at +%.3f s", f->width, f->height, slot, t);
}

static void h_window_update(unsigned long long hwnd, int left, int top, int right, int bottom, int visible) {
    sigset_t old = wi_lock(&g_lock);
    struct window *w = own_window(hwnd);
    if (w) {
        struct rect damage = { 0, 0, 0, 0 };
        if (w->visible) damage = w->rect;
        w->rect = (struct rect){ left, top, right, bottom };
        w->visible = visible;
        if (visible) add_rect(&damage, &w->rect);
        // A hidden window loses its surface and repaints when shown again: don't show what it
        // looked like before in the meantime.
        else if (hwnd != g_desktop) drop_bits(w);
        composite(&damage);
        update_layers();
    }
    wi_unlock(&g_lock, old);
}

static void h_window_destroy(unsigned long long hwnd) {
    int slot = current_slot();
    sigset_t old = wi_lock(&g_lock);
    struct window *w = find_window(hwnd);
    if (w && w->slot == slot && !(g_ending & SLOT_BIT(slot))) {
        struct rect damage = { 0, 0, 0, 0 };
        if (w->visible) damage = w->rect;
        free_window(w);
        composite(&damage);
        update_layers();
    }
    wi_unlock(&g_lock, old);
}

static unsigned long long h_zorder_ticket(void) {
    sigset_t old = wi_lock(&g_lock);
    unsigned long long t = ++g_ticket;
    wi_unlock(&g_lock, old);
    return t;
}

static bool shows_window(const unsigned long long *hwnds, unsigned count) {
    for (unsigned i = 0; i < count; i++) {
        struct window *w = find_window(hwnds[i]);
        if (w && w->visible) return true;
    }
    return false;
}

static int h_zorder_set(unsigned long long ticket, unsigned long long desktop,
                        const unsigned long long *hwnds, unsigned count) {
    unsigned long long *copy = malloc((count + 1) * sizeof *copy);
    int slot = current_slot(), retry = 0;
    if (!copy) return 0;
    memcpy(copy, hwnds, count * sizeof *copy);
    sigset_t old = wi_lock(&g_lock);
    if (g_ending & SLOT_BIT(slot)) {}
    else if (ticket < g_zorder_ticket) retry = 1;
    // A process can have windows on another desktop (CreateDesktop); there is one screen. The
    // desktop with something on it keeps it.
    else if (desktop != g_desktop && g_desktop && shows_window(g_zorder, g_zorder_count) && !shows_window(hwnds, count)) {}
    else {
        unsigned long long *last = g_zorder;
        g_zorder = copy;
        copy = last;
        g_zorder_count = count;
        g_zorder_ticket = ticket;
        if (desktop && desktop != g_desktop) {
            struct window *w = find_window(g_desktop);
            if (w) free_window(w);
            g_desktop = desktop;
        }
        update_layers();
    }
    wi_unlock(&g_lock, old);
    free(copy);
    return retry;
}

static void *h_surface_create(unsigned long long hwnd) {
    struct layer *l = calloc(1, sizeof *l);
    if (!l) return NULL;
    sigset_t mask = wi_block_signals();     // until the surface is in the list: somebody has to release it
    if (!(l->handle = wi_vulkan_surface_create(hwnd))) { free(l); wi_restore_signals(mask); return NULL; }
    void *handle = l->handle;
    l->slot = current_slot();
    sigset_t old = wi_lock(&g_lock);
    l->next = g_layers;
    g_layers = l;
    wi_unlock(&g_lock, old);
    wi_restore_signals(mask);
    return handle;
}

static void h_surface_update(void *handle, unsigned long long toplevel,
                             int left, int top, int right, int bottom, int visible) {
    wi_vulkan_surface_update(handle, left, top, right, bottom, visible);
    sigset_t old = wi_lock(&g_lock);
    for (struct layer *l = g_layers; l; l = l->next) {
        if (l->handle != handle) continue;
        l->toplevel = toplevel;
        l->rect = (struct rect){ left, top, right, bottom };
        l->visible = visible;
        update_layers();
        break;
    }
    wi_unlock(&g_lock, old);
}

/// Takes one surface out of the list (of `slot`, or the one with this handle) and returns it.
static void *take_layer(int slot, void *handle) {
    void *found = NULL;
    sigset_t old = wi_lock(&g_lock);
    for (struct layer **p = &g_layers, *l; (l = *p); p = &l->next) {
        if (handle ? l->handle != handle : l->slot != slot) continue;
        found = l->handle;
        *p = l->next;
        free(l);
        update_layers();
        break;
    }
    wi_unlock(&g_lock, old);
    return found;
}

static void h_surface_destroy(void *handle) {
    sigset_t mask = wi_block_signals();
    if (take_layer(-1, handle)) wi_vulkan_surface_destroy(handle);
    wi_restore_signals(mask);
}

static const struct winios_display_host g_host_table = {
    .size = sizeof(g_host_table), .version = WINIOS_DISPLAY_HOST_VERSION,
    .get_display_info = h_get_display_info, .claim_desktop = h_claim_desktop, .desktop_created = h_desktop_created,
    .window_flush = h_window_flush, .window_update = h_window_update, .window_destroy = h_window_destroy,
    .zorder_ticket = h_zorder_ticket, .zorder_set = h_zorder_set,
    .cursor_set = wi_input_cursor_set, .cursor_warp = wi_input_cursor_warp, .cursor_clip = wi_input_cursor_clip,
    // Vulkan surfaces on Metal layers (wi_vulkan.m, docs/m4/graphics.md)
    .metal_surface_create = h_surface_create, .metal_surface_update = h_surface_update,
    .metal_surface_presented = wi_vulkan_surface_presented, .metal_surface_destroy = h_surface_destroy,
};

// ---- processes come and go -----------------------------------------------------------------
int wi_display_install(int slot, const char *unix_dir) {
    char path[1200];
    struct stat st;
    if (slot < 0 || slot >= MAX_SLOTS) { snprintf(g_error, sizeof g_error, "slot %d", slot); return -1; }
    snprintf(path, sizeof path, "%s/wineuikit.so", unix_dir);
    if (stat(path, &st) != 0) {
        wi_wine_log("display: no wineuikit.so bundled; windowed programs can't create windows");
        return 1;
    }
    if (g_width <= 0 || g_height <= 0) {
        // No UI asked for a desktop (console test run): leave the driver without a host; it
        // then refuses to load and Wine uses its null driver.
        wi_wine_log("display: no desktop size configured; the UIKit driver stays unused");
        return 1;
    }
    struct driver d = { .handle = dlopen(path, RTLD_NOW | RTLD_LOCAL) };
    if (!d.handle) {
        snprintf(g_error, sizeof g_error, "dlopen wineuikit.so: %s", dlerror());
        return -1;
    }
    winios_display_set_host_fn set_host = (winios_display_set_host_fn)dlsym(d.handle, "__wine_uikit_set_host");
    d.pointer = (winios_display_pointer_event_fn)dlsym(d.handle, "__wine_uikit_pointer_event");
    d.key = (winios_display_key_event_fn)dlsym(d.handle, "__wine_uikit_key_event");
    d.mouse = (winios_input_mouse_event_fn)dlsym(d.handle, "__wine_uikit_mouse_event");
    d.running = (winios_display_is_running_fn)dlsym(d.handle, "__wine_uikit_is_running");
    int rc = -1;
    if (!set_host || !d.pointer || !d.key || !d.mouse || !d.running)
        snprintf(g_error, sizeof g_error, "wineuikit.so lacks the __wine_uikit_* interface");
    else if ((rc = set_host(&g_host_table)))
        snprintf(g_error, sizeof g_error, "__wine_uikit_set_host returned %d (another version of winios_display.h?)", rc);
    if (rc) { dlclose(d.handle); return -1; }

    bool first = false;
    sigset_t old = wi_lock(&g_lock);
    if (!g_front) {
        first = true;
        g_front = calloc((size_t)g_width * (size_t)g_height, sizeof *g_front);
        g_have_image = g_window_shown = false;
        g_blank = true;
        g_dirty = (struct rect){ 0, 0, 0, 0 };
        g_claim = -1;
        memset(&g_stats, 0, sizeof g_stats);
        g_t0 = now();
    }
    bool ok = g_front != NULL;
    if (ok) { g_installed |= SLOT_BIT(slot); g_ending &= ~SLOT_BIT(slot); }
    wi_unlock(&g_lock, old);
    if (!ok) {
        snprintf(g_error, sizeof g_error, "out of memory for the desktop image");
        dlclose(d.handle);
        return -1;
    }
    // (a process is started by a thread of its parent)
    old = wi_block_signals();
    pthread_rwlock_wrlock(&g_driver_lock);
    g_drivers[slot] = d;
    atomic_fetch_and(&g_no_input, ~SLOT_BIT(slot));
    pthread_rwlock_unlock(&g_driver_lock);
    wi_restore_signals(old);
    if (first) wi_input_cursor_reset(-1);
    g_active = true;
    if (first) wi_wine_log("display: UIKit driver host installed, desktop %dx%d @ %d dpi", g_width, g_height, g_dpi ? g_dpi : 96);
    return 0;
}

void wi_display_ending(int slot) {
    if (slot < 0 || slot >= MAX_SLOTS) return;
    atomic_fetch_or(&g_no_input, SLOT_BIT(slot));
    sigset_t old = wi_lock(&g_lock);
    if (g_installed & SLOT_BIT(slot)) {
        // The server has destroyed its windows (all but the desktop window, which stays).
        struct rect damage = { 0, 0, 0, 0 };
        struct window *w, *next;
        g_ending |= SLOT_BIT(slot);
        if (g_claim == slot) g_claim = -1;
        for (w = g_windows; w; w = next) {
            next = w->next;
            if (w->slot != slot || w->hwnd == g_desktop) continue;
            if (w->visible) add_rect(&damage, &w->rect);
            free_window(w);
        }
        composite(&damage);
        update_layers();
    }
    wi_unlock(&g_lock, old);
    wi_input_cursor_reset(slot);
}

void wi_display_uninstall(int slot) {
    if (slot < 0 || slot >= MAX_SLOTS) return;
    wi_display_ending(slot);
    pthread_rwlock_wrlock(&g_driver_lock);      // waits for calls into the driver
    struct driver d = g_drivers[slot];
    memset(&g_drivers[slot], 0, sizeof g_drivers[slot]);
    pthread_rwlock_unlock(&g_driver_lock);

    // Most programs don't destroy their Vulkan surfaces on the way out.
    int surfaces = 0;
    for (void *handle; (handle = take_layer(slot, NULL)); surfaces++) wi_vulkan_surface_destroy(handle);
    if (surfaces) wi_wine_log("vulkan: %d surface(s) of the ended program removed", surfaces);

    bool last = false;
    sigset_t old = wi_lock(&g_lock);
    if (g_installed & SLOT_BIT(slot)) {
        g_installed &= ~SLOT_BIT(slot);
        g_ending &= ~SLOT_BIT(slot);
        last = !g_installed;
    }
    if (last) {
        while (g_windows) free_window(g_windows);
        free(g_zorder);
        g_zorder = NULL;
        g_zorder_count = 0;
        g_desktop = 0;
        g_claim = -1;
        free(g_front);
        g_front = NULL;
        g_have_image = false;
        g_dirty = (struct rect){ 0, 0, 0, 0 };
        g_active = false;
    }
    wi_unlock(&g_lock, old);
    if (last) wi_vulkan_reset();
    if (d.handle) dlclose(d.handle);
}

int wi_display_window_count(int slot) {
    int n = 0;
    sigset_t old = wi_lock(&g_lock);
    for (struct window *w = g_windows; w; w = w->next)
        n += w->visible && w->hwnd != g_desktop && !is_empty(&w->rect) && (slot < 0 || w->slot == slot);
    wi_unlock(&g_lock, old);
    return n;
}

// ---- image for the UI ------------------------------------------------------------------
bool wi_display_needs_refresh(void) {
    sigset_t old = wi_lock(&g_lock);
    bool dirty = g_have_image && !is_empty(&g_dirty);
    wi_unlock(&g_lock, old);
    return dirty;
}

static void release_copy(void *info, const void *data, size_t size) {
    (void)info; (void)size;
    free((void *)data);
}

CGImageRef wi_display_copy_image(CGRect *dirty) {
    if (dirty) *dirty = CGRectZero;
    sigset_t old = wi_lock(&g_lock);
    int width = g_width, height = g_height;
    bool have = g_front && g_have_image, blank = g_blank;
    if (blank) g_dirty = (struct rect){ 0, 0, 0, 0 };
    wi_unlock(&g_lock, old);
    if (!have) return NULL;
    if (blank) {        // one colour: a small image of the same shape
        int a = width, b = height;
        while (b) { int c = a % b; a = b; b = c; }
        width /= a;
        height /= a;
        if (dirty) *dirty = CGRectMake(0, 0, width * a, height * a);
    }
    size_t bytes = (size_t)width * (size_t)height * 4;
    uint32_t *copy = malloc(bytes);
    if (!copy) return NULL;
    if (blank) for (size_t i = 0; i < bytes / 4; i++) copy[i] = DESKTOP_FILL_COLOR;
    else {
    old = wi_lock(&g_lock);
    // The program can have ended meanwhile, and the next one can have another desktop size.
    have = g_front && g_have_image && g_width == width && g_height == height;
    if (have) {
        memcpy(copy, g_front, bytes);
        if (dirty) *dirty = CGRectMake(g_dirty.left, g_dirty.top, g_dirty.right - g_dirty.left, g_dirty.bottom - g_dirty.top);
        g_dirty = (struct rect){ 0, 0, 0, 0 };
        g_stats.images++;
    }
    wi_unlock(&g_lock, old);
    if (!have) { free(copy); return NULL; }
    }

    CGDataProviderRef provider = CGDataProviderCreateWithData(NULL, copy, bytes, release_copy);
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    // BGRA in memory = little-endian 32-bit with alpha first; the alpha byte is ignored.
    CGImageRef image = CGImageCreate((size_t)width, (size_t)height, 8, 32, (size_t)width * 4, space,
                                     kCGBitmapByteOrder32Little | kCGImageAlphaNoneSkipFirst,
                                     provider, NULL, false, kCGRenderingIntentDefault);
    CGColorSpaceRelease(space);
    CGDataProviderRelease(provider);
    return image;
}

int wi_display_save_png(const char *path) {
    CGImageRef image = wi_display_copy_image(NULL);
    if (!image) return -1;
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, (CFIndex)strlen(path), false);
    CGImageDestinationRef dest = url ? CGImageDestinationCreateWithURL(url, CFSTR("public.png"), 1, NULL) : NULL;
    int rc = -1;
    if (dest) {
        CGImageDestinationAddImage(dest, image, NULL);
        rc = CGImageDestinationFinalize(dest) ? 0 : -1;
        CFRelease(dest);
    }
    if (url) CFRelease(url);
    CGImageRelease(image);
    return rc;
}

// ---- input -----------------------------------------------------------------------------
// The wineserver finds the window an event is for, in whatever process it is; the driver only
// carries it there. So any process whose input thread runs will do: stay with one while it lives.

static bool delivers(int slot) {
    return g_drivers[slot].running && !(atomic_load(&g_no_input) & SLOT_BIT(slot)) && g_drivers[slot].running();
}

/// g_driver_lock held for reading.
static struct driver *input_driver(void) {
    int slot = atomic_load(&g_input_slot);
    if (delivers(slot)) return &g_drivers[slot];
    for (slot = 0; slot < MAX_SLOTS; slot++) {
        if (!delivers(slot)) continue;
        wi_wine_log("display: slot %d delivers the input now", slot);
        atomic_store(&g_input_slot, slot);
        return &g_drivers[slot];
    }
    return NULL;
}

bool wi_display_running(void) {
    pthread_rwlock_rdlock(&g_driver_lock);
    bool running = input_driver() != NULL;
    pthread_rwlock_unlock(&g_driver_lock);
    return running;
}

int wi_display_pointer(int x, int y, unsigned int flags, int wheel) {
    pthread_rwlock_rdlock(&g_driver_lock);
    struct driver *d = input_driver();
    int rc = d ? d->pointer(x, y, flags, wheel) : -1;
    pthread_rwlock_unlock(&g_driver_lock);
    if (!rc) { sigset_t old = wi_lock(&g_lock); g_stats.pointer_events++; wi_unlock(&g_lock, old); }
    return rc;
}

int wi_display_key(unsigned int scancode, unsigned int flags) {
    pthread_rwlock_rdlock(&g_driver_lock);
    struct driver *d = input_driver();
    int rc = d ? d->key(scancode, flags) : -1;
    pthread_rwlock_unlock(&g_driver_lock);
    if (!rc) { sigset_t old = wi_lock(&g_lock); g_stats.key_events++; wi_unlock(&g_lock, old); }
    return rc;
}

int wi_display_mouse(int x, int y, unsigned int flags, int data) {
    pthread_rwlock_rdlock(&g_driver_lock);
    struct driver *d = input_driver();
    int rc = d ? d->mouse(x, y, flags, data) : -1;
    pthread_rwlock_unlock(&g_driver_lock);
    return rc;
}

wi_display_stats wi_display_get_stats(void) {
    sigset_t old = wi_lock(&g_lock);
    wi_display_stats s = g_stats;
    wi_unlock(&g_lock, old);
    return s;
}
