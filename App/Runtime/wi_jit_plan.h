#ifndef WINIOS_WI_JIT_PLAN_H
#define WINIOS_WI_JIT_PLAN_H
// For "prepare N MB, then detach" (WI_WINE_JIT_POOL, docs/m5/jit-detach.md): may the debugger
// leave before this program starts, and how much memory does it get? No state, no Wine.
#include <stddef.h>

typedef enum {
    WI_JIT_PROGRAM_X64,      // x86-64 or .NET: only Box64's translated code needs executable memory
    WI_JIT_PROGRAM_STEAM,    // the same, Steam or a game out of its library: many processes, one pool
    WI_JIT_PROGRAM_WINE,     // comes with the app, signed; what it starts may be x86-64
    WI_JIT_PROGRAM_NATIVE,   // imported ARM64, ARM64EC or ARM64X: its own pages are prepared as it loads
    WI_JIT_PROGRAM_UNKNOWN,  // the file can't be read
} wi_jit_program;

/// `exe` is the Windows path the program is started with, `pe_dir` the bundle's folder of Wine's
/// own modules.
wi_jit_program wi_jit_program_kind(const char *prefix_dir, const char *exe, const char *pe_dir);
const char *wi_jit_program_name(wi_jit_program kind);

/// Bytes to prepare. 0: the debugger has to stay (native, unknown). `available` is the memory the
/// app may still take (os_proc_available_memory), 0 if not known; at most a quarter of it is used.
size_t wi_jit_pool_size(wi_jit_program kind, size_t available);

#endif
