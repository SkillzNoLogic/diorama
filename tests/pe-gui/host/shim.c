/* Stand-in for the iOS app when the display driver runs under the macOS host Wine
 * (tests/pe-gui/host/run-wine.sh). Inserted into the wine process with
 * DYLD_INSERT_LIBRARIES; it uses the app's real App/Runtime/wi_display.c to hand the
 * driver its host table before Wine starts, like wi_wine_launch_ex() does on the phone,
 * then plays a script of clicks, keys and snapshots.
 *
 *   WINIOS_DISPLAY_TEST_DRIVER_DIR  directory with the host build of wineuikit.so
 *   WINIOS_DISPLAY_TEST_SIZE        <w>x<h>, default 402x780
 *   WINIOS_DISPLAY_TEST_OUT         directory for the PNG snapshots
 *   WINIOS_DISPLAY_TEST_ACTIONS     ';'-separated, times in seconds after the desktop started:
 *       shot:<name>@<t>   tap:<x>,<y>@<t>   rtap:<x>,<y>@<t>   key:<hex scan>@<t>
 *       drag:<x1>,<y1>,<x2>,<y2>@<t>   wheel:<x>,<y>,<delta>@<t>
 */
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <unistd.h>
#include "wi_display.h"
#include "winios_display.h"

void wi_wine_log(const char *fmt, ...) {
    va_list ap;
    fputs("[host] ", stderr);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

static double now(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (double)tv.tv_sec + tv.tv_usec / 1e6;
}

static double g_load_time;

static void click(int x, int y, unsigned down, unsigned up) {
    wi_display_pointer(x, y, WINIOS_POINTER_MOVE, 0);
    wi_display_pointer(x, y, WINIOS_POINTER_MOVE | down, 0);
    usleep(120000);
    wi_display_pointer(x, y, WINIOS_POINTER_MOVE | up, 0);
}

static void *actions_thread(void *arg) {
    char *script = strdup(getenv("WINIOS_DISPLAY_TEST_ACTIONS") ?: "");
    const char *out = getenv("WINIOS_DISPLAY_TEST_OUT") ?: ".";
    (void)arg;

    while (!wi_display_running()) usleep(5000);
    double start = now();
    wi_display_stats s = wi_display_get_stats();
    wi_wine_log("desktop running %.3f s after the driver was given its host (first present +%.3f s)",
                start - g_load_time, s.first_present_time);

    for (char *save = NULL, *item = strtok_r(script, ";", &save); item; item = strtok_r(NULL, ";", &save)) {
        char *at = strrchr(item, '@'), *colon = strchr(item, ':');
        if (!at || !colon) { wi_wine_log("bad action %s", item); continue; }
        double t = atof(at + 1);
        *at = 0; *colon = 0;
        const char *arg1 = colon + 1;
        while (now() - start < t) usleep(5000);
        int a = 0, b = 0, c = 0, d = 0;
        if (!strcmp(item, "shot")) {
            char path[1024];
            snprintf(path, sizeof path, "%s/%s.png", out, arg1);
            int rc = wi_display_save_png(path);
            wi_wine_log("shot %s at +%.2f s: %s", path, now() - start, rc ? "FAILED" : "ok");
        } else if (!strcmp(item, "tap") && sscanf(arg1, "%d,%d", &a, &b) == 2) {
            wi_wine_log("tap %d,%d", a, b);
            click(a, b, WINIOS_POINTER_LEFT_DOWN, WINIOS_POINTER_LEFT_UP);
        } else if (!strcmp(item, "rtap") && sscanf(arg1, "%d,%d", &a, &b) == 2) {
            wi_wine_log("right tap %d,%d", a, b);
            click(a, b, WINIOS_POINTER_RIGHT_DOWN, WINIOS_POINTER_RIGHT_UP);
        } else if (!strcmp(item, "drag") && sscanf(arg1, "%d,%d,%d,%d", &a, &b, &c, &d) == 4) {
            wi_wine_log("drag %d,%d -> %d,%d", a, b, c, d);
            wi_display_pointer(a, b, WINIOS_POINTER_MOVE, 0);
            wi_display_pointer(a, b, WINIOS_POINTER_MOVE | WINIOS_POINTER_LEFT_DOWN, 0);
            for (int i = 1; i <= 10; i++) {
                usleep(30000);
                wi_display_pointer(a + (c - a) * i / 10, b + (d - b) * i / 10, WINIOS_POINTER_MOVE, 0);
            }
            usleep(30000);
            wi_display_pointer(c, d, WINIOS_POINTER_MOVE | WINIOS_POINTER_LEFT_UP, 0);
        } else if (!strcmp(item, "wheel") && sscanf(arg1, "%d,%d,%d", &a, &b, &c) == 3) {
            wi_wine_log("wheel %d at %d,%d", c, a, b);
            wi_display_pointer(a, b, WINIOS_POINTER_MOVE | WINIOS_POINTER_WHEEL, c);
        } else if (!strcmp(item, "key")) {
            unsigned scan = (unsigned)strtoul(arg1, NULL, 16);
            wi_wine_log("key scan 0x%02x", scan);
            wi_display_key(scan, 0);
            usleep(80000);
            wi_display_key(scan, WINIOS_KEY_UP);
        } else wi_wine_log("bad action %s:%s", item, arg1);
    }
    s = wi_display_get_stats();
    wi_wine_log("actions done: presents %lu, %.2f Mpixels, %.2f ms in present, pointer events %lu, key events %lu",
                s.presents, s.pixels / 1e6, s.present_seconds * 1e3, s.pointer_events, s.key_events);
    return NULL;
}

__attribute__((constructor)) static void shim_init(void) {
    const char *dir = getenv("WINIOS_DISPLAY_TEST_DRIVER_DIR");
    const char *prog = getprogname();
    int w = 402, h = 780;
    pthread_t thread;

    if (!dir || !prog || strcmp(prog, "wine")) return;   /* not for wineserver */
    if (getenv("WINIOS_DISPLAY_TEST_SIZE")) sscanf(getenv("WINIOS_DISPLAY_TEST_SIZE"), "%dx%d", &w, &h);
    wi_display_configure(w, h, 96);
    g_load_time = now();
    if (wi_display_install(dir)) { wi_wine_log("install failed: %s", wi_display_error()); return; }
    pthread_create(&thread, NULL, actions_thread, NULL);
}
