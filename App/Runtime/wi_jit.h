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
    size_t reserve;      // address range reserved for the code cache: the most it can
                         // ever hold (rounded up to 16 KB). Required.
    size_t prime_chunk;  // 0 = fixed pool: all of `reserve` is prepared during init.
                         // >0 = growing pool: prepared this many bytes at a time, as
                         // allocations need them (the debugger must stay attached;
                         // after wi_jit_detach the pool stops growing).
    void  *base_hint;    // preferred address of the r-x region, or NULL
    // ---- growing pools only (prime_chunk > 0); 0 / NULL / false = default ----
    size_t initial;      // bytes prepared during init (0 = one prime_chunk)
    size_t low_water;    // prime ahead: when less prepared room than this is left
                         // behind the last allocation, a helper thread prepares the
                         // next chunk, so allocating threads only wait when the pool
                         // really runs dry. 0 = no helper thread: chunks are prepared
                         // by the thread whose allocation needs them.
    void  *rw_hint;      // preferred address of the RW alias (WI_JIT_RW_HIGH keeps it
                         // out of the scarce range below 64 GB), or NULL
    bool   reclaim_idle; // MADV_FREE_REUSABLE whole pages of freed blocks, so they
                         // leave the memory footprint until they are allocated again
} wi_jit_options;

/// rw_hint that puts the RW alias in the app's high address range (iOS: free
/// space is 0x70_0000_0000-0x80_0000_0000 there). Only r-x memory has to be below
/// 64 GB, and that range is small (about 2 GB, shared with all native code).
/// At its start, so that the 16 GB blocks above stay whole (Chromium needs two of them).
#define WI_JIT_RW_HIGH ((void *)0x7000000000ull)

/// Status of the debugger/JIT environment, for UI and logs.
typedef struct {
    bool cs_debugged;        // kernel flag: a debugger attached at some point
    bool traced;             // a debugger is attached right now (P_TRACED)
    bool server_extensions;  // the debugger is WiniOS's lldb server (not stock StikDebug)
    bool initialized;        // wi_jit_init succeeded
    bool detached;           // wi_jit_detach was called
    size_t reserve, primed, used;   // code cache: address range, prepared bytes, allocated bytes
    double prime_seconds;    // total time spent waiting for the debugger to prepare pages
                             // (code cache and wi_jit_make_executable_at)
    // ---- growth of the code cache ----
    size_t initial, chunk, low_water;  // as configured (chunk 0 = fixed pool)
    size_t peak_used;        // highest `used` so far
    size_t reusable;         // bytes of freed blocks currently marked MADV_FREE_REUSABLE
    double init_seconds;     // wi_jit_init: preparing the first `initial` bytes
    unsigned grows;          // chunks prepared after init
    unsigned grows_blocking; // ... of those, by an allocation that could not be served without it
    unsigned grow_failures;  // preparations that failed (debugger gone, ...)
    double grow_seconds;     // time those `grows` took in total, and the longest one
    double grow_max_seconds;
    unsigned alloc_waits;    // allocations that had to wait for a chunk
    double alloc_wait_seconds;
    unsigned refused;        // allocations refused after the detach: the prepared memory was used up
    size_t refused_bytes;
    // ---- wi_jit_detach ----
    bool debugger_left;      // detached, and P_TRACED was seen clear since: it is really gone
    double detach_seconds;   // from asking to seeing that
    // ---- wi_jit_make_executable_at ----
    size_t fixed_bytes;      // bytes prepared at fixed addresses so far
    double fixed_seconds;
    void *rx_base, *rw_base; // the two views of the code cache
} wi_jit_status;

/// Reserves `reserve` bytes of code cache and prepares all of it (fixed pool).
/// NULL on success, otherwise an error message (static storage, also in
/// wi_jit_error()).
const char *wi_jit_init(size_t reserve);
/// Fixed or growing pool, see wi_jit_options. A growing pool reserves the
/// address range for `reserve` bytes (if that much is not free below 64 GB it
/// takes half, a quarter, ... but never less than `initial`), prepares `initial`
/// bytes, and prepares more in `prime_chunk` steps while a debugger is attached:
/// ahead of need on a helper thread ("wi_jit primer") when `low_water` is set,
/// and in the allocating thread when an allocation does not fit otherwise.
/// Blocks are placed address-ordered first-fit over the whole range, so freed
/// blocks are used again before the pool grows.
const char *wi_jit_init_ex(const wi_jit_options *opts);
bool wi_jit_is_initialized(void);
/// Waits until no chunk is being prepared and none is due (growing pools: the
/// primer thread has caught up). For tests and measurements.
void wi_jit_settle(void);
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

/// Prepares everything of the code cache not yet prepared (if prime_rest: for a
/// growing pool that is all of `reserve`, so size it for that), then tells the
/// debugger to detach (StikDebug: script ends, debugger leaves; signals then no
/// longer go through the debugger). Afterwards no new memory can be made
/// executable: the pool keeps serving what is prepared and stops growing.
/// Waits up to 2 s until the kernel says that the debugger has left (P_TRACED clear);
/// `debugger_left` in the status tells if it did. If it did not, the app must still never
/// trap again: nobody may be listening. Protocol: docs/m5/jit-detach.md.
bool wi_jit_detach(bool prime_rest);

/// Prepares more of a growing pool until at least `total` bytes are prepared (never more than
/// `reserve`), in steps so that the UI gets a turn between two debugger stops. For "prepare N MB,
/// then detach": afterwards wi_jit_detach(false). With `reclaim_idle` the prepared but unused
/// pages are then marked reusable, so they don't count as used memory. Returns false
/// (wi_jit_error()) if it ends with less than `total`; what was prepared stays usable.
bool wi_jit_prepare_pool(size_t total);

/// After wi_jit_detach: a debugger is attached again (the user enabled JIT once more), and it may
/// be asked for memory from now on. Only between two programs, never while Wine runs. False if no
/// debugger is attached now, or if the old one was never seen to leave.
bool wi_jit_reattach(void);

wi_jit_status wi_jit_get_status(void);
/// One line for logs: prepared / used / peak, grows and the time they took.
/// Never blocks for long (safe in an atexit handler). Returns the length.
size_t wi_jit_status_line(char *buf, size_t len);
/// Gets one line per event of the code cache (init, every grow, the first
/// failure of a kind). Called on the thread the event happens on, possibly a
/// Wine thread inside ntdll's virtual memory lock: only write() it somewhere,
/// and call nothing of wi_jit from it.
void wi_jit_set_log(void (*log)(const char *line));

/// How the debugger writes when it prepares pages. Only WiniOS's lldb server
/// (scripts/lldb_wait_attach.py) has a choice; stock StikDebug always does
/// "byte". Returns false (wi_jit_error()) if the debugger is not that server or
/// does not know the mode. Modes: "byte" (one 1-byte write per page, the
/// default), "pair" (one 2-byte write across every second page boundary),
/// "byte-raw" / "pair-raw" (the same writes sent as raw packets, skipping
/// lldb's memory layer), "zero" (bulk zero writes).
bool wi_jit_set_prime_mode(const char *mode);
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
#define WI_JIT_CMD_PRIME_MODE 0x57490003u /* x0 = mode index -> WI_JIT_PRIME_MODE_REPLY + index */
#define WI_JIT_PRIME_MODE_REPLY 0x57490100ull

/// Raw trap: brk #0xf00d with x16 = cmd, x0..x2 = args. Returns x0.
uint64_t wi_jit_trap(uint64_t cmd, uint64_t a0, uint64_t a1, uint64_t a2);

#ifdef __cplusplus
}
#endif
#endif
