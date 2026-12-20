// In-app diagnostics. See wi_diag.h.
#include "wi_diag.h"
#include "wi_jit.h"
#include "wi_wine.h"

#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

// A fault while calling the generated code (the page turned out not to be executable)
// comes back here instead of ending the app. Only the thread inside guarded_call() jumps;
// a fault anywhere else gets the default action, as if this handler was not there.
static pthread_mutex_t g_test_lock = PTHREAD_MUTEX_INITIALIZER;
static __thread sigjmp_buf *t_guard;
static __thread volatile sig_atomic_t t_fault_signal;

static void on_fault(int sig) {
    if (t_guard) {
        t_fault_signal = sig;
        siglongjmp(*t_guard, 1);
    }
    signal(sig, SIG_DFL);   // not ours: returning re-runs the instruction with the default action
}

// Calls fn() with SIGBUS / SIGSEGV / SIGILL caught. Returns false if it faulted.
static bool guarded_call(int (*fn)(void), int *value) {
    static const int sigs[] = { SIGBUS, SIGSEGV, SIGILL };
    struct sigaction sa, old[3];
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_fault;
    sigemptyset(&sa.sa_mask);
    for (int i = 0; i < 3; i++) sigaction(sigs[i], &sa, &old[i]);

    sigjmp_buf env;
    volatile bool ok = false;
    t_fault_signal = 0;
    if (sigsetjmp(env, 1) == 0) {
        t_guard = &env;
        *value = fn();
        ok = true;
    }
    t_guard = NULL;
    for (int i = 0; i < 3; i++) sigaction(sigs[i], &old[i], NULL);
    return ok;
}

wi_diag_result wi_diag_jit_test(size_t pool_bytes, char *msg, size_t msg_len) {
    static const uint32_t code[] = { 0x52800540, 0xd65f03c0 };   // mov w0,#42 ; ret
    if (!pool_bytes) pool_bytes = 4u << 20;
    wi_diag_result result = WI_DIAG_FAILED;

    pthread_mutex_lock(&g_test_lock);
    wi_jit_status s = wi_jit_get_status();
    if (wi_wine_launch_started() || s.initialized) {
        // The pool belongs to Wine (and Wine has its own signal handlers): hands off.
        snprintf(msg, msg_len, "Skipped: a Windows program was already started in this session. "
                 "Reopen WiniOS and run the JIT test first.");
        result = WI_DIAG_SKIPPED;
        goto out;
    }
    if (!s.cs_debugged) {
        snprintf(msg, msg_len, "Skipped: no debugger is attached, so nothing was executed. "
                 "Enable JIT (StikDebug, script universal.js) and try again.");
        result = WI_DIAG_SKIPPED;
        goto out;
    }
    if (!s.traced) {
        snprintf(msg, msg_len, "Skipped: a debugger was attached earlier but has left, so nothing was "
                 "executed. In StikDebug, enable JIT for WiniOS with the universal.js script: it has to stay attached.");
        result = WI_DIAG_SKIPPED;
        goto out;
    }

    const char *err = wi_jit_init(pool_bytes);
    if (err) {
        snprintf(msg, msg_len, "Failed: the debugger didn't prepare a %zu MB pool. %s", pool_bytes >> 20, err);
        goto out;
    }
    s = wi_jit_get_status();
    double prime_s = s.prime_seconds;
    size_t pages = s.primed / WI_JIT_PAGE;
    // Execute only what the debugger has prepared while it is still attached.
    if (!s.initialized || !s.traced || s.primed < sizeof code) {
        snprintf(msg, msg_len, "Failed: the pool isn't ready (primed %zu KB, debugger attached: %s); nothing was executed.",
                 s.primed >> 10, s.traced ? "yes" : "no");
        goto shutdown;
    }
    wi_jit_block b = wi_jit_alloc(sizeof code, 16);
    if (!b.rx) {
        snprintf(msg, msg_len, "Failed: wi_jit_alloc: %s", wi_jit_error());
        goto shutdown;
    }
    memcpy(b.rw, code, sizeof code);
    wi_jit_flush(b.rx, sizeof code);
    if (memcmp(b.rx, code, sizeof code) != 0) {
        snprintf(msg, msg_len, "Failed: the code written through the RW alias %p doesn't show at %p; nothing was executed.",
                 b.rw, b.rx);
    } else {
        int value = 0;
        if (!guarded_call((int (*)(void))b.rx, &value)) {
            snprintf(msg, msg_len, "Failed: calling the generated code faulted (signal %d): the debugger "
                     "answered, but the page is not executable. Pool %zu MB, primed in %.2f s.",
                     (int)t_fault_signal, pool_bytes >> 20, prime_s);
        } else if (value != 42) {
            snprintf(msg, msg_len, "Failed: the generated code returned %d instead of 42.", value);
        } else {
            snprintf(msg, msg_len, "Passed: generated ARM64 code ran and returned 42. %zu MB pool (%zu pages) "
                     "primed in %.2f s = %.2f ms per page, by %s.", pool_bytes >> 20, pages, prime_s,
                     pages ? prime_s * 1000 / (double)pages : 0,
                     s.server_extensions ? "the Mac's lldb server" : "StikDebug (universal.js)");
            result = WI_DIAG_PASSED;
        }
    }
    wi_jit_free(b);
shutdown:
    wi_jit_shutdown();   // Wine sets up its own pool, of its own size
out:
    pthread_mutex_unlock(&g_test_lock);
    return result;
}
