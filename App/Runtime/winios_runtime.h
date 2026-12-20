#ifndef WINIOS_RUNTIME_H
#define WINIOS_RUNTIME_H

#include <stdbool.h>
#include <stdint.h>

/// True if the kernel marks this process CS_DEBUGGED (a debugger such as
/// StikDebug has attached). On sideloaded iOS apps that is the precondition
/// for generating executable code at runtime (JIT).
bool wi_process_is_debugged(void);

/// Raw code-signing status flags from csops(), or 0 on failure.
uint32_t wi_codesign_flags(void);

/// Result codes for wi_jit_selftest().
typedef enum {
    WI_JIT_OK = 0,             // generated code ran and returned the right value
    WI_JIT_NOT_DEBUGGED = 1,   // refused to try: running it would kill the app
    WI_JIT_MMAP_FAILED = 2,
    WI_JIT_MPROTECT_FAILED = 3,
    WI_JIT_WRONG_RESULT = 4,
} wi_jit_result;

/// The M0 self-test: writes a tiny ARM64 function into fresh memory, mprotects it
/// r-x and calls it. Only attempted when the process is CS_DEBUGGED. On devices
/// with TXM (every iPhone on iOS 27) this crashes even when JIT works, because the
/// page was written before it became executable (docs/m2/jit-protocol.md 2.1).
/// Not used by the UI any more (that is wi_diag_jit_test, wi_diag.h); kept behind
/// the launch argument -jit-mprotect to demonstrate the difference.
wi_jit_result wi_jit_selftest(void);

/// Debugger-assisted JIT (needed on devices with TXM, where mprotect-to-exec
/// faults even under a debugger). Spike helpers: WiniOS-only commands of the
/// brk #0xf00d protocol (wi_jit.h), served by scripts/lldb_wait_attach.py only. Crashes if no debugger
/// handles the trap: only call when wi_process_is_debugged().
///   perms: 7 = rwx, 5 = r-x.  Returns 0 on failure.
void *wi_dbg_alloc(uint64_t size, uint64_t perms);
/// Asks the debugger to copy `len` bytes from src to dst (ignores page protections).
int wi_dbg_copy(void *dst, const void *src, uint64_t len);

/// Result of running `mov w0,#42; ret` at `code` (memory already holding it). 42 = success.
int wi_call_code(void *code, uint64_t len);

/// Entry point the Wine runtime will provide. Until Wine is built for iOS this
/// is a stub that returns -1 and fills `err` with a message.
int wi_runtime_launch(const char *prefix_path, const char *exe_path,
                      char *err, int err_len);

/// True when a Wine runtime is bundled in the app (Frameworks/wine).
bool wi_runtime_available(const char *bundle_path);

#endif
