#ifndef WINIOS_WI_DIAG_H
#define WINIOS_WI_DIAG_H
// Checks the user can run from the app itself, away from the Mac (JIT screen, "Run
// diagnostics"). Nothing here can end the app: every failure comes back as text.

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    WI_DIAG_PASSED = 0,
    WI_DIAG_SKIPPED = 1,   // nothing was executed: no debugger, or Wine is already running
    WI_DIAG_FAILED = 2,
} wi_diag_result;

/// JIT test on top of wi_jit, the way Wine and Box64 get executable memory: wi_jit_init
/// with a pool of `pool_bytes` (0: 4 MB), wi_jit_alloc, `mov w0,#42; ret` written through
/// the RW alias, wi_jit_flush, a call at the r-x address, then the pool is given back.
/// Generated code is only called when wi_jit says a debugger is attached right now and has
/// prepared the pool; a fault in the call is caught and reported. `msg` gets one or two
/// sentences for the UI and the log (result, pool size, priming time).
/// Takes as long as priming does (about 1 ms per 16 KB page over USB): call it off the main thread.
wi_diag_result wi_diag_jit_test(size_t pool_bytes, char *msg, size_t msg_len);

#ifdef __cplusplus
}
#endif
#endif
