// Runs programs one after the other through the app's own launcher (App/Runtime/wi_wine.c,
// wi_slots.c, wi_jit.c, wi_signed.c, wi_display.c) on the Mac. See run.sh.
//
//   mp_app [-wine-slots=<n>] jit|nojit <prefix> <C:\program.exe[ args]> [<prefix> <program>]...
#include "wi_jit.h"
#include "wi_wine.h"

#include <mach-o/dyld.h>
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
        o.jit_mode = WI_WINE_JIT_ATTACHED;
        snprintf(log, sizeof log, "%s/run-%d.log", getenv("MP_APP_LOGS"), n);
        o.log_path = log;
        o.winedebug = getenv("MP_APP_WINEDEBUG");
        over = false;
        if (wi_wine_launch_ex(&o, argv[i], program, args[0] ? 1 : 0, args)) {
            fprintf(stderr, "FAIL: launch %d: %s\n", n, wi_wine_error());
            return 1;
        }
        pthread_mutex_lock(&lock);
        while (!over) pthread_cond_wait(&cond, &lock);
        pthread_mutex_unlock(&lock);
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
