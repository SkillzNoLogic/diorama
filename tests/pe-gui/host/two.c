// Two Windows processes on one desktop (docs/m5/multiprocess.md, MP-3), without Wine: the real
// App/Runtime/wi_display.c, wi_input.c and wi_vulkan.m, driven the way two driver copies would.
#include <dlfcn.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "wi_display.h"
#include "wi_input.h"
#include "wi_vulkan.h"
#include "winios_display.h"

#define W 400
#define H 300
#define DESKTOP 0x10020ull
#define TEAL 0xff008080u
#define FILL 0xff3a6ea5u
#define RED 0xffe02020u
#define GREEN 0xff20c020u
#define BLUE 0xff2020e0u

static _Thread_local int slot;
static int which(void) { return slot; }
static int checks, failures;
static const uint32_t *(*pixels)(void);

#define CHECK(what, x) do { checks++; if (!(x)) { failures++; printf("FAIL two: %s (line %d)\n", what, __LINE__); } } while (0)
#define PIXEL(what, x, y, color) do { uint32_t p_ = pixels()[(y) * W + (x)] | 0xff000000u; checks++; \
    if (p_ != (color)) { failures++; printf("FAIL two: %s: pixel %d,%d is %08x, expected %08x\n", what, x, y, p_, color); } } while (0)

struct process { void *lib; const struct winios_display_host *host; int *running, *events, *last_x; };

static struct process start(int k, const char *dir) {
    struct process p = {0};
    char path[1100], sub[1040];
    snprintf(sub, sizeof sub, "%s/p%d", dir, k);
    snprintf(path, sizeof path, "%s/wineuikit.so", sub);
    if (wi_display_install(k, sub)) { printf("FAIL two: install: %s\n", wi_display_error()); exit(2); }
    p.lib = dlopen(path, RTLD_NOW | RTLD_NOLOAD);
    p.host = *(const struct winios_display_host **)dlsym(p.lib, "fake_host");
    p.running = dlsym(p.lib, "fake_running");
    p.events = dlsym(p.lib, "fake_events");
    p.last_x = dlsym(p.lib, "fake_last_x");
    dlclose(p.lib);
    return p;
}

static void paint(const struct winios_display_host *h, unsigned long long hwnd, int w, int hgt, uint32_t color) {
    uint32_t *bits = malloc((size_t)(w * hgt) * 4);
    for (int i = 0; i < w * hgt; i++) bits[i] = color;
    struct winios_window_flush f = { .hwnd = hwnd, .width = w, .height = hgt, .dirty_right = w, .dirty_bottom = hgt,
                                     .bits = bits, .stride = w * 4, .alpha = 255 };
    h->window_flush(&f);
    free(bits);
}

// threads of a "process" that hammer the host and are ended by a signal wherever they are
static atomic_bool stop;
static _Thread_local sigset_t unused;
static void end_thread(int sig) { (void)sig; pthread_exit(NULL); }
static const struct winios_display_host *g_host;
static void *hammer(void *arg) {
    slot = 2;
    (void)unused;
    unsigned long long hwnd = 0x30000 + (unsigned long long)(uintptr_t)arg, list[2] = { hwnd, 0x20001 };
    for (int i = 0; !atomic_load(&stop); i++) {
        g_host->window_update(hwnd, i % 50, 10, i % 50 + 60, 70, 1);
        paint(g_host, hwnd, 60, 60, BLUE);
        g_host->zorder_set(g_host->zorder_ticket(), DESKTOP, list, 2);
        g_host->cursor_warp(i, i);
    }
    return NULL;
}

int two_processes(const char *dir, const uint32_t *(*get)(void)) {
    struct winios_display_info info;
    pixels = get;
    wi_display_set_slot_lookup(which);
    CHECK("no desktop after the last process", !wi_display_active() && !wi_display_copy_image(NULL));
    wi_display_configure(W, H, 96);
    struct process a = start(1, dir), b = start(2, dir);

    slot = 1;
    a.host->get_display_info(&info);
    CHECK("display size", info.width == W && info.height == H);
    PIXEL("empty desktop", 5, 5, FILL);
    CHECK("the first process may create the desktop", a.host->claim_desktop());
    slot = 2;
    CHECK("the second may not meanwhile", !b.host->claim_desktop());
    slot = 1;
    a.host->desktop_created();
    unsigned long long za[] = { 0x20001 };
    a.host->zorder_set(a.host->zorder_ticket(), DESKTOP, NULL, 0);
    a.host->window_update(DESKTOP, 0, 0, W, H, 1);
    paint(a.host, DESKTOP, W, H, TEAL);
    a.host->zorder_set(a.host->zorder_ticket(), DESKTOP, za, 1);
    a.host->window_update(0x20001, 20, 20, 220, 170, 1);
    paint(a.host, 0x20001, 200, 150, RED);
    PIXEL("window of process 1", 30, 30, RED);

    // process 2 puts a window above it, process 1 repaints below
    slot = 2;
    unsigned long long zb[] = { 0x20002, 0x20001 };
    unsigned long long old_ticket = b.host->zorder_ticket();
    CHECK("z-order accepted", !b.host->zorder_set(b.host->zorder_ticket(), DESKTOP, zb, 2));
    b.host->window_update(0x20002, 120, 100, 320, 250, 1);
    paint(b.host, 0x20002, 200, 150, GREEN);
    PIXEL("window of process 2 on top", 150, 120, GREEN);
    slot = 1;
    paint(a.host, 0x20001, 200, 150, RED);
    PIXEL("process 1 repaints below it", 150, 120, GREEN);
    CHECK("an old z-order is refused", a.host->zorder_set(old_ticket, DESKTOP, za, 1) == 1);
    a.host->window_destroy(0x20002);
    PIXEL("a process can't remove another's window", 150, 120, GREEN);
    CHECK("windows per process", wi_display_window_count(1) == 1 && wi_display_window_count(-1) == 2);

    // Vulkan surface of process 1, partly covered by process 2's window
    wi_vulkan_stats vs;
    void *layer = a.host->metal_surface_create(0x20001);
    a.host->metal_surface_update(layer, 0x20001, 20, 20, 220, 170, 1);
    slot = 2;
    void *layer2 = b.host->metal_surface_create(0x20002);
    b.host->metal_surface_update(layer2, 0x20002, 120, 100, 320, 250, 1);
    vs = wi_vulkan_get_stats();
    CHECK("two surfaces", vs.surfaces == 2);

    // input: one driver delivers; when its process ends, the other
    *a.running = 1;
    CHECK("input goes to process 1", !wi_display_pointer(7, 7, WINIOS_POINTER_MOVE, 0) && *a.events == 1 && *a.last_x == 7);
    *b.running = 1;
    wi_display_key(0x1c, 0);
    CHECK("and stays there", *a.events == 2 && *b.events == 0);

    // cursor: what a process did is undone when it ends
    slot = 1;
    a.host->cursor_clip(1, 20, 20, 220, 170);
    a.host->cursor_set(0);
    CHECK("cursor clipped and hidden", wi_input_cursor_state().clipped && !wi_input_cursor_state().visible);

    // process 1 (the desktop's creator) ends
    wi_display_ending(1);
    CHECK("cursor free again", !wi_input_cursor_state().clipped && wi_input_cursor_state().visible);
    wi_display_key(0x1c, 0);
    CHECK("input goes to process 2 now", *a.events == 2 && *b.events == 1);
    a.host->window_update(0x20001, 0, 0, 100, 100, 1);
    PIXEL("its late threads change nothing", 30, 30, TEAL);
    wi_display_uninstall(1);
    PIXEL("window of process 1 gone, desktop still there", 30, 30, TEAL);
    PIXEL("window of process 2 stays", 150, 120, GREEN);
    PIXEL("also where it covered process 1's", 200, 160, GREEN);
    CHECK("only its surface was removed", wi_vulkan_get_stats().surfaces == 1);
    CHECK("still active", wi_display_active());

    // threads of process 2 are killed while they use the host: no lock may stay behind
    signal(SIGQUIT, end_thread);
    g_host = b.host;
    for (int round = 0; round < 200; round++) {
        pthread_t t[4];
        for (long i = 0; i < 4; i++) pthread_create(&t[i], NULL, hammer, (void *)i);
        usleep(300 + (unsigned)(round * 7 % 500));
        for (int i = 0; i < 4; i++) pthread_kill(t[i], SIGQUIT);
        for (int i = 0; i < 4; i++) pthread_join(t[i], NULL);
    }
    slot = 0;
    CHECK("the host works after 800 killed threads", wi_display_copy_image(NULL) != NULL && wi_display_window_count(2) >= 1);
    wi_display_uninstall(2);
    CHECK("all gone", !wi_display_active() && !wi_display_window_count(-1) && !wi_vulkan_get_stats().surfaces);
    CHECK("no input target", wi_display_pointer(1, 1, 0, 0) == -1);
    printf("%s: two processes: %d checks, %d failures\n", failures ? "FAILED" : "ok", checks, failures);
    return failures != 0;
}
