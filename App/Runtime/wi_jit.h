#ifndef WINIOS_WI_JIT_H
#define WINIOS_WI_JIT_H
// Executable memory for WiniOS (Box64's dynarec, Wine's PE loader).
//
// On TXM devices (every iPhone on iOS 27) the app cannot make its own pages
// executable, even with a debugger attached. A page can run code only after it
// is r-x AND an attached debugger has written into it ("prepared"/"primed").
// After that the app writes code through a separate RW alias (vm_remap) at
// native speed and executes at the r-x address (W^X dual mapping).
//
// The debugger side speaks StikDebug's "universal" JIT protocol (universal.js,
// see docs/m2/jit-protocol.md):  brk #0xf00d with x16 = command
//     x16 = 0  detach                 (debugger detaches; no more preparing)
//     x16 = 1  prepare region x0,x1   (x0 = addr or 0 to allocate, x1 = len) -> x0
// so it works with stock StikDebug on-device and with scripts/lldb_wait_attach.py
// from a Mac. Our Mac server also answers a few WiniOS-only commands (x16 =
// 0x5749xxxx); stock StikDebug ignores those, which is how we detect it.
//
// Addresses: StikDebug encodes addresses with 36 bits, so prepared ranges must
// lie below 64 GB (0x10_0000_0000). The functions check this.
//
// Thread safety: all functions may be called from any thread.
// Errors: functions that fail return NULL / false and set a message readable
// with wi_jit_error() (per thread).

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WI_JIT_PAGE 16384u

typedef struct {
    void  *rx;    // execute here
    void  *rw;    // write here (same physical memory)
    size_t size;  // usable bytes (rounded up to 16); pass the block back to wi_jit_free
} wi_jit_block;

typedef struct {
    size_t reserve;      // bytes of code cache (rounded up to 16 KB). Required.
    size_t prime_chunk;  // 0 = prepare everything during init (eager).
                         // >0 = prepare lazily, this many bytes at a time, as
                         // allocations reach them (needs the debugger to stay
                         // attached until wi_jit_detach).
    void  *base_hint;    // preferred address of the r-x region, or NULL
} wi_jit_options;

/// Status of the debugger/JIT environment, for UI and logs.
typedef struct {
    bool cs_debugged;        // kernel flag: a debugger attached at some point
    bool traced;             // a debugger is attached right now (P_TRACED)
    bool server_extensions;  // the debugger is WiniOS's lldb server (not stock StikDebug)
    bool initialized;        // wi_jit_init succeeded
    bool detached;           // wi_jit_detach was called
    size_t reserve, primed, used;
    double prime_seconds;    // total time spent waiting for the debugger to prepare pages
} wi_jit_status;

/// Reserves `reserve` bytes of code cache (eager priming). NULL on success,
/// otherwise an error message (static storage, also in wi_jit_error()).
const char *wi_jit_init(size_t reserve);
const char *wi_jit_init_ex(const wi_jit_options *opts);
bool wi_jit_is_initialized(void);
/// Gives the code cache back: every block from wi_jit_alloc becomes invalid, and
/// wi_jit_init can be called again (the prime time in the status starts at 0).
/// Ranges from wi_jit_make_executable_at are not affected. For the diagnostics
/// JIT test, which must not leave a small pool behind; never while Wine runs.
void wi_jit_shutdown(void);

/// Allocates `size` bytes aligned to `align` (power of two, >= 16) from the code
/// cache. On failure returns a block with rx == NULL.
wi_jit_block wi_jit_alloc(size_t size, size_t align);
void wi_jit_free(wi_jit_block block);

/// Call after writing code through rw, before executing it at rx.
void wi_jit_flush(void *rx, size_t len);

/// Translate between the two views. Works for the code cache and for ranges
/// returned by wi_jit_make_executable_at. NULL if the address is in neither.
void *wi_jit_rw_to_rx(void *rw);
void *wi_jit_rx_to_rw(void *rx);

/// Makes [addr, addr+len) executable at that exact address (Wine's PE loader:
/// images at their preferred base). The range must already be mapped by the
/// caller (e.g. mmap MAP_FIXED, RW, with the image contents copied in). It is
/// rounded out to 16 KB pages, made r-x, prepared by the debugger, and an RW
/// alias is returned (address of the alias byte that corresponds to `addr`).
/// Existing contents are preserved. NULL on failure (wi_jit_error()).
/// Note: on iOS 27 only pages that were never faulted in can be made runnable,
/// so pages already touched are moved aside, replaced by fresh pages, and their
/// contents copied back through the alias (one memcpy). Fastest: call this on a
/// fresh, untouched mapping (or PROT_NONE reservation) and then fill the image
/// in through the returned alias.
/// Does not require wi_jit_init.
void *wi_jit_make_executable_at(void *addr, size_t len);
/// Drops the RW alias created by wi_jit_make_executable_at. The r-x mapping
/// stays (unmap it yourself). Returns false if the range is unknown.
bool wi_jit_release_alias(void *addr);

/// Lazily-primed mode: prepares everything not yet prepared (if prime_rest),
/// then tells the debugger to detach (StikDebug: script ends, debugger leaves;
/// signals then no longer go through the debugger). Afterwards no new memory
/// can be made executable until a debugger attaches again.
bool wi_jit_detach(bool prime_rest);

wi_jit_status wi_jit_get_status(void);
/// Last error message on this thread ("" if none).
const char *wi_jit_error(void);

/// True if a debugger is attached right now (sysctl P_TRACED). Unlike
/// CS_DEBUGGED, this clears again when the debugger detaches.
bool wi_jit_debugger_attached(void);

// ---- low level: the debugger "syscalls". Only call while a debugger that
// serves the protocol is attached, otherwise the brk kills the process.
/// x16=1. Returns the prepared address (== addr on success), or 0.
void *wi_jit_dbg_prepare(void *addr, size_t len);
/// x16=0.
void wi_jit_dbg_detach(void);
/// WiniOS extension, answered only by scripts/lldb_wait_attach.py. Returns the
/// raw reply (WI_JIT_PING_REPLY from our server, 0 from stock StikDebug).
uint64_t wi_jit_dbg_ping(void);
#define WI_JIT_PING_REPLY 0x57494E494F53ull  /* "WINIOS" */

// Command numbers (x16).
#define WI_JIT_CMD_DETACH  0
#define WI_JIT_CMD_PREPARE 1
#define WI_JIT_CMD_SCRIPT  2           /* StikDebug: eval JS (x0 = text, x1 = len) */
#define WI_JIT_CMD_PING    0x57490000u /* WiniOS lldb server only */
#define WI_JIT_CMD_ALLOC   0x57490001u /* x0 = size, x1 = perms(rwx bits 1/2/4) -> addr */
#define WI_JIT_CMD_COPY    0x57490002u /* x0 = dst, x1 = src, x2 = len -> 1/0 */

/// Raw trap: brk #0xf00d with x16 = cmd, x0..x2 = args. Returns x0.
uint64_t wi_jit_trap(uint64_t cmd, uint64_t a0, uint64_t a1, uint64_t a2);

#ifdef __cplusplus
}
#endif
#endif
