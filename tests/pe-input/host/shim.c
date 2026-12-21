/* Stand-in for the iOS app when the input path runs under the macOS host Wine
 * (tests/pe-input/host/run-wine.sh). Inserted into the wine process with
 * DYLD_INSERT_LIBRARIES; it uses the app's real App/Runtime/wi_display.c and wi_input.c:
 * the host table, the gamepad block (published before Wine builds the Windows environment)
 * and the driver's input entry points. Then it plays a script.
 *
 *   WINIOS_DISPLAY_TEST_DRIVER_DIR  directory with the host build of wineuikit.so
 *   WINIOS_INPUT_TEST_ACTIONS       ';'-separated, times in seconds after the desktop started:
 *     key:<hex scan>[+]:down|up@t     a key (+ = extended, 0xE0 prefix)
 *     abs:<x>,<y>@t                   absolute pointer (wi_display_pointer)
 *     rel:<dx>,<dy>@t                 relative motion (__wine_uikit_mouse_event)
 *     btn:<left|right|middle|x1|x2>:down|up@t   (__wine_uikit_mouse_event, no motion)
 *     wheel:<d>@t   hwheel:<d>@t
 *     pad:<n>:on|off@t   pad:<n>:buttons:<hex>@t   pad:<n>:axes:<lx>,<ly>,<rx>,<ry>,<lt>,<rt>@t
 *     cursor@t      log the cursor state      rumble:<n>@t   log the motors of slot n
 */
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <unistd.h>
#include "wi_display.h"
#include "wi_input.h"
#include "winios_display.h"
#include "winios_input.h"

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

static wi_gamepad pads[4];

static void *actions_thread(void *arg) {
    char *script = strdup(getenv("WINIOS_INPUT_TEST_ACTIONS") ?: "");
    (void)arg;
    while (!wi_display_running()) usleep(5000);
    double start = now();
    wi_wine_log("desktop running; driver input entry points: %s", wi_input_driver_supported() ? "yes" : "NO");
    for (char *save = NULL, *item = strtok_r(script, ";", &save); item; item = strtok_r(NULL, ";", &save)) {
        char *at = strrchr(item, '@');
        if (!at) { wi_wine_log("bad action %s", item); continue; }
        double t = atof(at + 1);
        *at = 0;
        while (now() - start < t) usleep(2000);
        int a = 0, b = 0, n = 0, rc = 0;
        char word[16] = "", word2[16] = "";
        if (sscanf(item, "key:%15[0-9a-f+]:%15s", word, word2) == 2) {
            unsigned scan = (unsigned)strtoul(word, NULL, 16);
            unsigned flags = (strchr(word, '+') ? WINIOS_KEY_EXTENDED : 0) | (!strcmp(word2, "up") ? WINIOS_KEY_UP : 0);
            rc = wi_display_key(scan, flags);
            wi_wine_log("key 0x%02x%s %s -> %d", scan, flags & WINIOS_KEY_EXTENDED ? " ext" : "", word2, rc);
        } else if (sscanf(item, "abs:%d,%d", &a, &b) == 2) {
            wi_wine_log("abs %d,%d -> %d", a, b, wi_display_pointer(a, b, WINIOS_POINTER_MOVE, 0));
        } else if (sscanf(item, "rel:%d,%d", &a, &b) == 2) {
            wi_wine_log("rel %d,%d -> %d", a, b, wi_input_mouse(a, b, WINIOS_MOUSE_MOVE, 0));
        } else if (sscanf(item, "btn:%15[a-z0-9]:%15s", word, word2) == 2) {
            int down = !strcmp(word2, "down"), data = 0;
            unsigned f = 0;
            if (!strcmp(word, "left")) f = down ? WINIOS_MOUSE_LEFT_DOWN : WINIOS_MOUSE_LEFT_UP;
            else if (!strcmp(word, "right")) f = down ? WINIOS_MOUSE_RIGHT_DOWN : WINIOS_MOUSE_RIGHT_UP;
            else if (!strcmp(word, "middle")) f = down ? WINIOS_MOUSE_MIDDLE_DOWN : WINIOS_MOUSE_MIDDLE_UP;
            else { f = down ? WINIOS_MOUSE_X_DOWN : WINIOS_MOUSE_X_UP; data = !strcmp(word, "x1") ? WINIOS_MOUSE_XBUTTON1 : WINIOS_MOUSE_XBUTTON2; }
            wi_wine_log("button %s %s -> %d", word, word2, wi_input_mouse(0, 0, f, data));
        } else if (sscanf(item, "wheel:%d", &a) == 1) {
            wi_wine_log("wheel %d -> %d", a, wi_input_mouse(0, 0, WINIOS_MOUSE_WHEEL, a));
        } else if (sscanf(item, "hwheel:%d", &a) == 1) {
            wi_wine_log("hwheel %d -> %d", a, wi_input_mouse(0, 0, WINIOS_MOUSE_HWHEEL, a));
        } else if (sscanf(item, "pad:%d:%15[a-z]", &n, word) == 2 && n >= 0 && n < 4) {
            char *rest = strchr(strchr(item + 4, ':') + 1, ':');
            if (!strcmp(word, "on") || !strcmp(word, "off")) {
                pads[n].connected = !strcmp(word, "on");
                pads[n].has_rumble = true;
            } else if (!strcmp(word, "buttons") && rest) {
                pads[n].buttons = (uint16_t)strtoul(rest + 1, NULL, 16);
            } else if (!strcmp(word, "axes") && rest) {
                int v[6] = {0};
                sscanf(rest + 1, "%d,%d,%d,%d,%d,%d", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]);
                pads[n].lx = v[0]; pads[n].ly = v[1]; pads[n].rx = v[2]; pads[n].ry = v[3];
                pads[n].left_trigger = v[4]; pads[n].right_trigger = v[5];
            }
            wi_input_set_gamepad(n, &pads[n]);
            wi_wine_log("pad%d %s: connected %d buttons %04x", n, word, pads[n].connected, pads[n].buttons);
        } else if (!strcmp(item, "cursor")) {
            wi_cursor_state c = wi_input_cursor_state();
            wi_wine_log("cursor: known %d visible %d clipped %d (%d,%d-%d,%d) warp #%u to %d,%d, changed flag %d", c.known, c.visible,
                        c.clipped, c.clip_left, c.clip_top, c.clip_right, c.clip_bottom, c.warp_serial, c.warp_x, c.warp_y,
                        wi_input_cursor_take_changed());
        } else if (sscanf(item, "rumble:%d", &n) == 1) {
            uint16_t l = 0, r = 0;
            unsigned serial = wi_input_rumble(n, &l, &r);
            wi_wine_log("rumble pad%d: serial %u left %u right %u", n, serial, l, r);
        } else wi_wine_log("bad action %s", item);
    }
    wi_wine_log("actions done");
    return NULL;
}

__attribute__((constructor)) static void shim_init(void) {
    const char *dir = getenv("WINIOS_DISPLAY_TEST_DRIVER_DIR");
    const char *prog = getprogname();
    pthread_t thread;

    if (!dir || !prog || strcmp(prog, "wine")) return;   /* not for wineserver */
    wi_input_publish_gamepads();                          /* before Wine copies the environment */
    wi_display_configure(402, 780, 96);
    if (wi_display_install(dir)) { wi_wine_log("install failed: %s", wi_display_error()); return; }
    pthread_create(&thread, NULL, actions_thread, NULL);
}
