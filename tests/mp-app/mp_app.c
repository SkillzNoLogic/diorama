// Runs programs one after the other through the app's own launcher (App/Runtime/wi_wine.c,
// wi_slots.c, wi_jit.c, wi_signed.c, wi_display.c) on the Mac. See run.sh.
//
//   mp_app [-wine-slots=<n>] jit|nojit <prefix> <C:\program.exe[ args]> [<prefix> <program>]...
//
// MP_APP_JIT=<attached|detach|pool>: the launch's JIT mode. After a detach the debugger is gone (a trap
// then ends the test with 99) until the program number MP_APP_REATTACH.
// MP_APP_DISPLAY=<w>x<h>: with a desktop, as DesktopView has it on the phone (the layers are in no
// window here). MP_APP_SCRIPT, steps separated by ';', then plays the user (for the first program;
// the results are in its log):
//   log:<text>           wait until the program's log contains it (60 s)
//   pix:<x>,<y>,<rrggbb> the desktop image has that colour at x,y (percent) within 3 s
//   tap:<x>,<y>          tap there (percent)     wait:<ms>     save:<name>   desktop image as PNG
#include "wi_display.h"
#include "wi_jit.h"
#include "wi_vulkan.h"
#include "wi_wine.h"
#include "winios_display.h"

#include <CoreFoundation/CoreFoundation.h>
#include <mach-o/dyld.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static bool g_debugger;      // stands in for StikDebug / lldb; the Mac needs none to execute pages
bool wi_process_is_debugged(void) { return g_debugger; }
bool wi_jit_test_traced(void) { return g_debugger; }
uint64_t wi_jit_test_trap(uint64_t cmd, uint64_t a0, uint64_t a1, uint64_t a2) {
    (void)a1; (void)a2;
    if (!g_debugger) { fprintf(stderr, "FAIL: debugger trap without a debugger\n"); _exit(99); }
    if (cmd == WI_JIT_CMD_DETACH) g_debugger = false;
    if (cmd == WI_JIT_CMD_PING) return WI_JIT_PING_REPLY;
    if (cmd == WI_JIT_CMD_PRIME_MODE) return WI_JIT_PRIME_MODE_REPLY + a0;
    return a0;
}

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
static bool over;
static wi_wine_session_result result;

static void session_over(const wi_wine_session_result *r) {
    pthread_mutex_lock(&lock);
    result = *r;
    over = true;
    pthread_cond_signal(&cond);
    pthread_mutex_unlock(&lock);
}

static bool ended(void) { printf("ended callback (one-program way)\n"); fflush(stdout); return false; }

static char g_log[1100];

static bool log_contains(const char *text) {
    FILE *f = fopen(g_log, "r");
    char line[2048];
    bool found = false;
    while (f && !found && fgets(line, sizeof line, f)) found = strstr(line, text) != NULL;
    if (f) fclose(f);
    return found;
}

static uint32_t pixel(int x, int y) {
    CGImageRef image = wi_display_copy_image(NULL);
    if (!image) return 0;
    CFDataRef data = CGDataProviderCopyData(CGImageGetDataProvider(image));
    uint32_t p = ((const uint32_t *)CFDataGetBytePtr(data))[(size_t)y * CGImageGetWidth(image) + (size_t)x] & 0xffffff;
    CFRelease(data);
    CGImageRelease(image);
    return p;
}

static void *user(void *arg) {
    char *script = strdup(arg), *next = script, *step;
    CGSize size = wi_display_size();
    while ((step = strsep(&next, ";"))) {
        int x = 0, y = 0;
        unsigned color = 0, got = 0;
        bool ok = true;
        if (sscanf(step, "pix:%d,%d,%x", &x, &y, &color) == 3) {
            x = x * (int)size.width / 100;
            y = y * (int)size.height / 100;
            for (int i = 0; i < 60 && (got = pixel(x, y)) != color; i++) usleep(50000);
            ok = got == color;
        } else if (sscanf(step, "tap:%d,%d", &x, &y) == 2) {
            x = x * (int)size.width / 100;
            y = y * (int)size.height / 100;
            ok = !wi_display_pointer(x, y, WINIOS_POINTER_MOVE | WINIOS_POINTER_LEFT_DOWN, 0);
            usleep(50000);
            ok = ok && !wi_display_pointer(x, y, WINIOS_POINTER_MOVE | WINIOS_POINTER_LEFT_UP, 0);
        } else if (!strncmp(step, "log:", 4)) {
            for (int i = 0; i < 1200 && !(ok = log_contains(step + 4)); i++) usleep(50000);
        } else if (!strncmp(step, "wait:", 5)) usleep((unsigned)atoi(step + 5) * 1000);
        else if (!strncmp(step, "save:", 5)) {
            char path[1200];
            snprintf(path, sizeof path, "%s/%s.png", getenv("MP_APP_LOGS"), step + 5);
            ok = !wi_display_save_png(path);
        } else ok = false;
        printf("user: %s %s", ok ? "ok" : "FAIL", step);
        if (got != color) printf(" (it is %06x)", got);
        printf("\n");
    }
    free(script);
    return NULL;
}

int main(int argc, char **argv) {
    int i = 1;
    setvbuf(stdout, NULL, _IONBF, 0);
    while (i < argc && argv[i][0] == '-') i++;       // read by wi_wine.c
    if (argc - i < 3) return 2;
    g_debugger = !strcmp(argv[i++], "jit");
    printf("slots: %d\n", wi_wine_slot_count());
    wi_wine_set_session_callback(session_over);
    wi_wine_set_ended_callback(ended);
    setenv("MP_APP_KEEP", "kept", 1);
    char cwd[1024], now[1024];
    getcwd(cwd, sizeof cwd);

    for (int n = 1; i + 1 < argc; i += 2, n++) {
        const char *args[1] = { NULL };
        char *program = strdup(argv[i + 1]), *space = strstr(program, ".exe "), log[1100];
        if (space) { space[4] = 0; args[0] = space + 5; }
        if (wi_wine_prepare_prefix(argv[i], NULL, NULL)) { printf("FAIL: prefix: %s\n", wi_wine_error()); return 1; }
        // What the app does to the shared environment and directory for a run (WineSession.launch).
        wi_wine_begin_session();
        setenv("MP_APP_RUN", program, 1);
        chdir(argv[i]);
        wi_wine_options o = wi_wine_default_options();
        const char *mode = getenv("MP_APP_JIT"), *again = getenv("MP_APP_REATTACH");
        o.jit_mode = mode ? wi_wine_jit_mode_named(mode) : WI_WINE_JIT_ATTACHED;
        if (again && atoi(again) == n) g_debugger = true;       // the user enabled JIT once more
        snprintf(log, sizeof log, "%s/run-%d.log", getenv("MP_APP_LOGS"), n);
        strlcpy(g_log, log, sizeof g_log);
        o.log_path = log;
        o.winedebug = getenv("MP_APP_WINEDEBUG");
        over = false;
        int w, h;
        const char *display = getenv("MP_APP_DISPLAY");
        bool desktop = display && sscanf(display, "%dx%d", &w, &h) == 2;
        if (desktop) wi_display_configure(w, h, 96);
        if (wi_wine_launch_ex(&o, argv[i], program, args[0] ? 1 : 0, args)) {
            fprintf(stderr, "FAIL: launch %d: %s\n", n, wi_wine_error());
            return 1;
        }
        pthread_t user_thread;
        bool script = n == 1 && desktop && getenv("MP_APP_SCRIPT");
        if (script) pthread_create(&user_thread, NULL, user, getenv("MP_APP_SCRIPT"));
        if (desktop) {
            id container = ((id (*)(id, SEL))objc_msgSend)((id)objc_getClass("CALayer"), sel_registerName("layer"));
            wi_vulkan_attach((void *)container);
            for (bool done = false; !done;) {
                wi_vulkan_sync();
                CFRunLoopRunInMode(kCFRunLoopDefaultMode, 1.0 / 60, false);
                pthread_mutex_lock(&lock);
                done = over;
                pthread_mutex_unlock(&lock);
            }
            wi_vulkan_attach(NULL);
        }
        pthread_mutex_lock(&lock);
        while (!over) pthread_cond_wait(&cond, &lock);
        pthread_mutex_unlock(&lock);
        if (script) pthread_join(user_thread, NULL);
        printf("run %d: %s: %s 0x%x, %d process(es), %s\n", n, program, result.abnormal ? "abnormal" : "exit",
               result.abnormal ? result.ntstatus : (unsigned)result.exit_code, result.processes,
               result.can_launch ? "can launch again" : "CAN'T launch again");
        printf("  %s\n", result.detail);
        getcwd(now, sizeof now);
        printf("  environment %s, directory %s\n",
               !getenv("MP_APP_RUN") && !getenv("WINEPREFIX") && getenv("MP_APP_KEEP") ? "restored" : "NOT restored",
               strcmp(cwd, now) ? "NOT restored" : "restored");
        if (!result.can_launch) return 1;
        free(program);
    }
    printf("all programs done, the app is still running\n");
    if (getenv("MP_APP_HOLD")) sleep((unsigned)atoi(getenv("MP_APP_HOLD")));     // time for lsof, vmmap, leaks
    return 0;
}
