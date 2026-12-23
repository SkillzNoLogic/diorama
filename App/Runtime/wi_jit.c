// Executable memory for WiniOS. See wi_jit.h, docs/m2/jit-protocol.md and
// docs/perf/jit-pool.md (the growing code cache).
#include "wi_jit.h"
#include "wi_lock.h"
#include "winios_runtime.h"

#include <errno.h>
#include <libkern/OSCacheControl.h>
#include <mach/mach.h>
#include <mach/vm_map.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/sysctl.h>
#include <time.h>
#include <unistd.h>

#define PAGE ((size_t)WI_JIT_PAGE)
#define ADDR_LIMIT (1ull << 36)   // StikDebug's prepare_memory_region encodes 9 hex digits

#ifdef WI_JIT_HOST_TEST
// Host unit test (tests/jit-pool): the debugger is a function of the test. Everything
// else (mprotect, vm_remap, the allocator, the threads) is the code that runs on the phone.
uint64_t wi_jit_test_trap(uint64_t cmd, uint64_t a0, uint64_t a1, uint64_t a2);
bool wi_jit_test_traced(void);
#endif

// ------------------------------------------------------------------ errors

static __thread char t_err[320];

static const char *fail(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static const char *fail(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(t_err, sizeof(t_err), fmt, ap);
    va_end(ap);
    return t_err;
}

const char *wi_jit_error(void) { return t_err; }

// Monotonic, and it keeps counting while the debugger has the process stopped.
static double now_s(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static size_t round_up(size_t v, size_t a) { return (v + a - 1) & ~(a - 1); }

static void (*_Atomic g_log)(const char *line);

void wi_jit_set_log(void (*log)(const char *line)) { atomic_store(&g_log, log); }

static void logf_(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void logf_(const char *fmt, ...) {
    void (*log)(const char *) = atomic_load(&g_log);
    if (!log) return;
    char line[400];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    log(line);
}

// ------------------------------------------------------------------ debugger traps

#ifdef WI_JIT_HOST_TEST
uint64_t wi_jit_trap(uint64_t cmd, uint64_t a0, uint64_t a1, uint64_t a2) {
    return wi_jit_test_trap(cmd, a0, a1, a2);
}
#else
__attribute__((noinline)) uint64_t wi_jit_trap(uint64_t cmd, uint64_t a0, uint64_t a1, uint64_t a2) {
    register uint64_t x0 __asm__("x0") = a0;
    register uint64_t x1 __asm__("x1") = a1;
    register uint64_t x2 __asm__("x2") = a2;
    register uint64_t x16 __asm__("x16") = cmd;
    __asm__ volatile("brk #0xf00d" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x16) : : "memory");
    return x0;
}
#endif

// One request at a time: the debugger serves one stopped thread per round trip. A
// request from a second thread (a chunk for the pool while ntdll primes an image, say)
// waits here. The debugger stops every thread of the process while it serves a request,
// so nothing else runs meanwhile either way; this lock is never held across anything
// but the trap itself.
static pthread_mutex_t g_trap_lock = PTHREAD_MUTEX_INITIALIZER;

static uint64_t trap(uint64_t cmd, uint64_t a0, uint64_t a1, uint64_t a2) {
    pthread_mutex_lock(&g_trap_lock);
    uint64_t r = wi_jit_trap(cmd, a0, a1, a2);
    pthread_mutex_unlock(&g_trap_lock);
    return r;
}

void *wi_jit_dbg_prepare(void *addr, size_t len) {
    return (void *)(uintptr_t)trap(WI_JIT_CMD_PREPARE, (uint64_t)(uintptr_t)addr, len, 0);
}
void wi_jit_dbg_detach(void) { trap(WI_JIT_CMD_DETACH, 0, 0, 0); }
uint64_t wi_jit_dbg_ping(void) { return trap(WI_JIT_CMD_PING, 0, 0, 0); }

bool wi_jit_debugger_attached(void) {
#ifdef WI_JIT_HOST_TEST
    return wi_jit_test_traced();
#else
    struct kinfo_proc kp;
    size_t sz = sizeof(kp);
    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PID, getpid() };
    memset(&kp, 0, sizeof(kp));
    if (sysctl(mib, 4, &kp, &sz, NULL, 0) != 0) return false;
    return (kp.kp_proc.p_flag & P_TRACED) != 0;
#endif
}

// ------------------------------------------------------------------ state

typedef struct free_node {
    size_t off, len;
    struct free_node *next;
} free_node;

typedef struct {
    uintptr_t rx, rw;
    size_t len;
} alias_map;

enum { GROW_INIT, GROW_AHEAD, GROW_BLOCKING, GROW_DETACH, GROW_POOL };
#define POOL_STEP ((size_t)64 << 20)   // wi_jit_prepare_pool: per debugger stop

// g_lock guards all of G. It is never held while the debugger is asked for anything
// (except in wi_jit_init, before the pool exists for anybody else): a thread that
// prepares a chunk owns G.growing instead, and the others keep allocating from what is
// prepared, or wait on g_grow_done if they need the new chunk.
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static sigset_t g_lock_mask;            // of the thread that holds it

// Threads of every Windows process come here, and Wine ends threads with signals (wi_lock.h).
static void lock_state(void) {
    sigset_t old = wi_block_signals();
    pthread_mutex_lock(&g_lock);
    g_lock_mask = old;
}

static void unlock_state(void) {
    sigset_t old = g_lock_mask;
    pthread_mutex_unlock(&g_lock);
    wi_restore_signals(old);
}

/// pthread_cond_wait on g_lock (signals stay blocked).
static void wait_state(pthread_cond_t *cond) {
    sigset_t old = g_lock_mask;
    pthread_cond_wait(cond, &g_lock);
    g_lock_mask = old;
}
static pthread_cond_t g_grow_done = PTHREAD_COND_INITIALIZER;   // G.growing cleared, or state changed
static pthread_cond_t g_kick = PTHREAD_COND_INITIALIZER;        // work for the primer thread
static struct {
    bool init;
    bool growing;         // a thread is preparing [primed, ...) right now (or detaching)
    bool stop;            // wi_jit_shutdown: primer thread must exit
    bool primer_running;
    bool ahead_failed;    // the primer's last try failed; it waits for a blocking grow to succeed
    bool reclaim;
    bool said_full;
    pthread_t primer;
    uint8_t *rx, *rw;
    size_t reserve, chunk, initial, low_water;
    size_t primed;        // [0, primed) is prepared and aliased; only the owner of `growing` moves it
    size_t used, peak;
    size_t tail;          // start of the free run that reaches the end of the range (== reserve if none)
    free_node *free;      // address-ordered, coalesced, covers prepared and unprepared space alike
    uint8_t *reusable;    // per page: MADV_FREE_REUSABLE was applied (reclaim only)
    size_t reusable_bytes;
    // statistics
    double prime_s, init_s, grow_s, grow_max_s, wait_s, fixed_s;
    unsigned grows, grows_blocking, grow_failures, waits, refused;
    size_t refused_bytes;
    size_t fixed_bytes;
    alias_map *maps;
    size_t nmaps, capmaps;
} G;

// Facts about the process rather than the pool: they survive wi_jit_shutdown.
static atomic_bool g_detached;
static atomic_bool g_left;         // ... and P_TRACED was seen clear since
static double g_detach_s;
static atomic_int g_server;        // 0 = not asked yet, 1 = stock StikDebug, 2 = WiniOS lldb server
static const char *const PRIME_MODES[] = { "byte", "zero", "pair", "byte-raw", "pair-raw" };
static atomic_int g_prime_mode;    // index into PRIME_MODES, as last accepted by the server

// Can we talk to a debugger right now? Sets the error and returns false if not.
static bool debugger_ready(void) {
    if (atomic_load(&g_detached))
        return (void)fail("JIT was finalized (wi_jit_detach): the debugger has left, so no new memory can be "
                    "made executable. Relaunch with JIT enabled."), false;
    if (!wi_process_is_debugged())
        return (void)fail("No debugger attached, so code can't be made executable. Enable JIT for WiniOS in "
                    "StikDebug (script: universal.js) or run scripts/device-jit-test.sh, then relaunch."), false;
    if (!wi_jit_debugger_attached())
        return (void)fail("A debugger enabled JIT but is no longer attached. On this device (TXM) every "
                    "executable page must be prepared by an attached debugger: in StikDebug, assign "
                    "the universal.js script to WiniOS and enable JIT again."), false;
    if (!atomic_load(&g_server))
        atomic_store(&g_server, wi_jit_dbg_ping() == WI_JIT_PING_REPLY ? 2 : 1);
    return true;
}

bool wi_jit_set_prime_mode(const char *mode) {
    t_err[0] = 0;
    int idx = -1;
    for (size_t i = 0; i < sizeof(PRIME_MODES) / sizeof(*PRIME_MODES); i++)
        if (mode && !strcmp(mode, PRIME_MODES[i])) idx = (int)i;
    if (idx < 0) return (void)fail("unknown prime mode \"%s\" (byte, pair, byte-raw, pair-raw, zero)", mode ? mode : ""), false;
    if (!debugger_ready()) return false;
    if (atomic_load(&g_server) != 2)
        return (void)fail("the attached debugger is not WiniOS's lldb server: it always prepares one byte per page"), false;
    uint64_t r = trap(WI_JIT_CMD_PRIME_MODE, (uint64_t)idx, 0, 0);
    if (r != WI_JIT_PRIME_MODE_REPLY + (uint64_t)idx)
        return (void)fail("the lldb server doesn't know prime mode \"%s\" (reply 0x%llx): update scripts/lldb_wait_attach.py",
                          mode, (unsigned long long)r), false;
    atomic_store(&g_prime_mode, idx);
    return true;
}

static bool in_addr_limit(uintptr_t start, size_t len) { return start + len <= ADDR_LIMIT; }

// Debugger-prepare [p, p+n): page-aligned, already r-x, never touched. Called without
// g_lock; *seconds is how long the debugger had the process stopped (plus the round trip).
static bool prepare(void *p, size_t n, double *seconds) {
    double t = now_s();
    void *r = wi_jit_dbg_prepare(p, n);
    *seconds = now_s() - t;
    if (r != p) {
        fail("The debugger didn't prepare %zu KB at %p (reply %p). Is the attached debugger running "
             "StikDebug's universal.js script (or WiniOS's lldb server)?", n >> 10, p, r);
        return false;
    }
    return true;
}

// RW alias of [rx, rx+n) at `at` (0 = anywhere). Returns alias or 0.
static uintptr_t make_alias(uintptr_t rx, size_t n, uintptr_t at) {
    vm_address_t a = at;
    vm_prot_t cur = 0, max = 0;
    int flags = at ? (VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE) : VM_FLAGS_ANYWHERE;
    kern_return_t kr = vm_remap(mach_task_self(), &a, n, 0, flags, mach_task_self(), rx, FALSE,
                                     &cur, &max, VM_INHERIT_NONE);
    if (kr != KERN_SUCCESS) { fail("vm_remap of %zu KB failed: %s", n >> 10, mach_error_string(kr)); return 0; }
    kr = vm_protect(mach_task_self(), a, n, FALSE, VM_PROT_READ | VM_PROT_WRITE);
    if (kr != KERN_SUCCESS) {
        fail("RW alias protect failed: %s", mach_error_string(kr));
        vm_deallocate(mach_task_self(), a, n);
        return 0;
    }
    return (uintptr_t)a;
}

// ------------------------------------------------------------------ growing the pool

// Makes [from, from+n) of the code cache usable: r-x, prepared by the debugger, aliased
// RW. The caller owns G.growing (or g_lock during init), so nobody else moves G.primed;
// g_lock is not needed, and must not be held if other threads should keep allocating.
static bool grow_range(uint8_t *rx, uint8_t *rw, size_t from, size_t n, double *trap_s) {
    *trap_s = 0;
    if (!debugger_ready()) return false;
    if (mprotect(rx + from, n, PROT_READ | PROT_EXEC) != 0)
        return (void)fail("mprotect r-x of code cache failed: %s", strerror(errno)), false;
    if (!prepare(rx + from, n, trap_s)) return false;
    return make_alias((uintptr_t)(rx + from), n, (uintptr_t)(rw + from)) != 0;
}

// Books the result of grow_range. Caller holds g_lock; `line` gets the log text.
static void grow_done(bool ok, int why, size_t from, size_t n, double total_s, double trap_s, char *line, size_t len) {
    static const char *const names[] = { "init", "ahead", "blocking", "detach", "pool" };
    G.prime_s += trap_s;
    if (!ok) {
        G.grow_failures++;
        if (why == GROW_AHEAD) G.ahead_failed = true;
        // every failure is counted, but only the 1st, 2nd, 4th, 8th... is logged: without a
        // debugger each allocation that needs room fails again
        if (G.grow_failures & (G.grow_failures - 1)) line[0] = 0;
        else snprintf(line, len, "grow failed (%s, +%zu KB at %zu MB, failure %u): %s", names[why], n >> 10, from >> 20,
                      G.grow_failures, t_err);
        return;
    }
    G.primed = from + n;
    G.ahead_failed = false;
    if (why == GROW_INIT) {
        G.init_s = total_s;
        snprintf(line, len, "init: %zu KB prepared in %.3f s (debugger %.3f s), range %zu MB, chunk %zu KB, "
                 "prime ahead below %zu KB, rx %p rw %p, %s, prime mode %s",
                 n >> 10, total_s, trap_s, G.reserve >> 20, G.chunk >> 10, G.low_water >> 10, (void *)G.rx, (void *)G.rw,
                 atomic_load(&g_server) == 2 ? "lldb server" : "StikDebug", PRIME_MODES[atomic_load(&g_prime_mode)]);
        return;
    }
    if (why == GROW_POOL) { G.init_s += total_s; return; }   // wi_jit_prepare_pool logs the sum
    G.grows++;
    if (why == GROW_BLOCKING) G.grows_blocking++;
    G.grow_s += total_s;
    if (total_s > G.grow_max_s) G.grow_max_s = total_s;
    snprintf(line, len, "grow #%u (%s): +%zu KB in %.3f s (debugger %.3f s) -> %zu of %zu MB prepared, %zu KB used; "
             "so far %.2f s in grows, %u blocking, %u allocations waited",
             G.grows, names[why], n >> 10, total_s, trap_s, G.primed >> 20, G.reserve >> 20, G.used >> 10,
             G.grow_s, G.grows_blocking, G.waits);
}

// How far to prepare so that an allocation ending at `need_end` fits. Whole chunks; a
// blocking grow also takes the low-water room along, to save a second debugger stop.
static size_t grow_target(size_t need_end) {
    size_t want = need_end + G.low_water;
    if (want < need_end || want > G.reserve) want = G.reserve;
    size_t step = G.chunk ? G.chunk : PAGE;
    size_t n = round_up(want - G.primed, step);
    if (n > G.reserve - G.primed) n = G.reserve - G.primed;
    return G.primed + n;
}

// Should the primer thread prepare a chunk now? Caller holds g_lock.
static bool ahead_due(void) {
    if (!G.init || !G.low_water || G.primed >= G.reserve || G.ahead_failed || atomic_load(&g_detached)) return false;
    size_t room = G.primed - G.tail;                 // prepared room behind the last allocation
    size_t holes = (G.primed - G.used) - room;       // freed blocks further down: used first
    return room < G.low_water && holes < G.low_water;
}

// Claims G.growing, prepares [G.primed, end) without g_lock, books it, releases the claim.
// Caller holds g_lock on entry and exit and has checked !G.growing.
static bool grow_locked(size_t end, int why) {
    uint8_t *rx = G.rx, *rw = G.rw;
    size_t from = G.primed, n = end - from;
    double trap_s, t0 = now_s();
    char line[400] = "";
    sigset_t mask = g_lock_mask;    // signals stay blocked: nobody else can clear G.growing
    G.growing = true;
    pthread_mutex_unlock(&g_lock);
    bool ok = grow_range(rx, rw, from, n, &trap_s);
    pthread_mutex_lock(&g_lock);
    g_lock_mask = mask;
    grow_done(ok, why, from, n, now_s() - t0, trap_s, line, sizeof(line));
    G.growing = false;
    pthread_cond_broadcast(&g_grow_done);
    if (G.primer_running) pthread_cond_signal(&g_kick);   // it may be due again already
    pthread_mutex_unlock(&g_lock);
    if (line[0]) logf_("%s", line);
    pthread_mutex_lock(&g_lock);
    g_lock_mask = mask;
    return ok;
}

// The primer thread: prepares the next chunk when the room behind the last allocation
// gets short, so that Wine's threads find prepared memory. It is the thread that traps
// into the debugger for these; it holds no lock while it does, and it is not a Wine
// thread, so it keeps every asynchronous signal blocked (Wine's handlers expect a TEB).
static void *primer_main(void *arg) {
    (void)arg;
    pthread_setname_np("wi_jit primer");
    sigset_t set;
    sigfillset(&set);
    static const int sync_signals[] = { SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGTRAP, SIGABRT, SIGSYS };
    for (size_t i = 0; i < sizeof(sync_signals) / sizeof(*sync_signals); i++) sigdelset(&set, sync_signals[i]);
    pthread_sigmask(SIG_BLOCK, &set, NULL);

    lock_state();
    while (!G.stop) {
        if (!ahead_due()) wait_state(&g_kick);
        else if (G.growing) wait_state(&g_grow_done);
        else grow_locked(grow_target(G.tail), GROW_AHEAD);
    }
    unlock_state();
    return NULL;
}

void wi_jit_settle(void) {
    lock_state();
    while (G.init && (G.growing || (G.primer_running && ahead_due())))
        wait_state(&g_grow_done);
    unlock_state();
}

// ------------------------------------------------------------------ init

const char *wi_jit_init(size_t reserve) {
    wi_jit_options o = { .reserve = reserve };
    return wi_jit_init_ex(&o);
}

// Can memory be aliased at `at`? Tried with an ordinary page, before anything is primed.
static bool alias_works_at(uintptr_t at) {
    uint8_t *src = mmap(NULL, PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (src == MAP_FAILED) return false;
    src[0] = 0x5a;
    uintptr_t a = make_alias((uintptr_t)src, PAGE, at);
    bool ok = a == at && *(volatile uint8_t *)a == 0x5a;
    if (ok) { *(volatile uint8_t *)a = 0xa5; ok = src[0] == 0xa5; }
    // back to a plain reservation
    if (a && mmap((void *)at, PAGE, PROT_NONE, MAP_FIXED | MAP_PRIVATE | MAP_ANON, -1, 0) == MAP_FAILED) ok = false;
    munmap(src, PAGE);
    return ok;
}

// Reserves `n` bytes for the r-x view below 64 GB. NULL (error set) if that fails.
static void *reserve_rx(void *hint, size_t n) {
    void *tries[2] = { hint, NULL };
    void *high = NULL;
    int err = 0;
    for (int i = hint ? 0 : 1; i < 2; i++) {
        void *p = mmap(tries[i], n, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (p == MAP_FAILED) { err = errno; continue; }
        if (in_addr_limit((uintptr_t)p, n)) return p;
        high = p;
        munmap(p, n);
    }
    if (high) fail("code region %p+%zu MB is above 64 GB, which StikDebug can't address", high, n >> 20);
    else fail("can't reserve %zu MB for code: %s", n >> 20, strerror(err));
    return NULL;
}

const char *wi_jit_init_ex(const wi_jit_options *opts) {
    t_err[0] = 0;
    char line[400] = "";
    lock_state();
    const char *err = NULL;
    if (G.init || G.stop) { err = fail("wi_jit_init: already initialized"); goto out; }
    if (!opts || !opts->reserve) { err = fail("wi_jit_init: reserve must be > 0"); goto out; }
    if (!debugger_ready()) { err = t_err; goto out; }

    size_t reserve = round_up(opts->reserve, PAGE);
    size_t chunk = opts->prime_chunk ? round_up(opts->prime_chunk, PAGE) : 0;
    size_t initial = !chunk ? reserve : round_up(opts->initial ? opts->initial : chunk, PAGE);
    if (initial > reserve) initial = reserve;

    // A growing pool asks for much more address space than it may ever use; take less
    // rather than fail when the range below 64 GB is crowded.
    uint8_t *rx = NULL;
    for (size_t want = reserve;; reserve = round_up(reserve / 2, PAGE)) {
        if (reserve < initial) reserve = initial;
        if ((rx = reserve_rx(opts->base_hint, reserve)) || reserve == initial) {
            if (rx && reserve != want)
                logf_("only %zu of %zu MB of address space for code are free below 64 GB", reserve >> 20, want >> 20);
            break;
        }
    }
    if (!rx) { err = t_err; goto out; }
    size_t low_water = chunk && initial < reserve ? opts->low_water : 0;
    uint8_t *rw = MAP_FAILED;
    if (opts->rw_hint) {
        rw = mmap(opts->rw_hint, reserve, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (rw != MAP_FAILED && !alias_works_at((uintptr_t)rw)) {
            logf_("no RW alias possible at %p (%s); letting the kernel place it", (void *)rw, t_err);
            munmap(rw, reserve);
            rw = MAP_FAILED;
        }
    }
    if (rw == MAP_FAILED) rw = mmap(NULL, reserve, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (rw == MAP_FAILED) {
        munmap(rx, reserve);
        err = fail("can't reserve %zu MB for the RW alias: %s", reserve >> 20, strerror(errno));
        goto out;
    }
    t_err[0] = 0;
    G.rx = rx; G.rw = rw; G.reserve = reserve; G.chunk = chunk; G.initial = initial; G.low_water = low_water;
    G.primed = G.used = G.peak = G.tail = 0;
    G.reclaim = opts->reclaim_idle;
    G.reusable = G.reclaim ? calloc(reserve / PAGE, 1) : NULL;
    G.reusable_bytes = 0;
    G.ahead_failed = G.said_full = false;
    G.prime_s = G.init_s = G.grow_s = G.grow_max_s = G.wait_s = 0;
    G.grows = G.grows_blocking = G.grow_failures = G.waits = G.refused = 0;
    G.refused_bytes = 0;

    // Nobody else can use the pool before G.init is set, so the lock stays held here.
    double trap_s, t0 = now_s();
    bool ok = grow_range(rx, rw, 0, initial, &trap_s);
    grow_done(ok, GROW_INIT, 0, initial, now_s() - t0, trap_s, line, sizeof(line));
    if (!ok) {
        err = t_err;
        munmap(rx, reserve); munmap(rw, reserve);
        free(G.reusable);
        G.reusable = NULL;
        G.rx = G.rw = NULL; G.reserve = G.primed = 0;
        goto out;
    }
    G.free = calloc(1, sizeof(free_node));
    G.free->off = 0; G.free->len = reserve;
    G.init = true;
    if (low_water) {
        G.primer_running = pthread_create(&G.primer, NULL, primer_main, NULL) == 0;
        if (!G.primer_running) snprintf(line + strlen(line), sizeof(line) - strlen(line), " (no primer thread: grows on demand only)");
    }
out:
    unlock_state();
    if (line[0]) logf_("%s", line);
    return err;
}

bool wi_jit_is_initialized(void) {
    lock_state();
    bool init = G.init;
    unlock_state();
    return init;
}

void wi_jit_shutdown(void) {
    lock_state();
    if (!G.init) { unlock_state(); return; }
    G.init = false;   // allocations fail from here on
    G.stop = true;
    while (G.growing) wait_state(&g_grow_done);
    bool join = G.primer_running;
    pthread_t primer = G.primer;
    pthread_cond_broadcast(&g_kick);
    pthread_cond_broadcast(&g_grow_done);
    unlock_state();
    if (join) pthread_join(primer, NULL);
    lock_state();
    // Primed pages can't be mapped over (MAP_FIXED fails), but they can be unmapped.
    munmap(G.rx, G.reserve);
    munmap(G.rw, G.reserve);
    for (free_node *n = G.free, *next; n; n = next) { next = n->next; free(n); }
    free(G.reusable);
    G.free = NULL;
    G.reusable = NULL;
    G.rx = G.rw = NULL;
    G.reserve = G.chunk = G.initial = G.low_water = G.primed = G.used = G.peak = G.tail = G.reusable_bytes = 0;
    G.prime_s = G.init_s = G.grow_s = G.grow_max_s = G.wait_s = 0;
    G.grows = G.grows_blocking = G.grow_failures = G.waits = G.refused = 0;
    G.refused_bytes = 0;
    G.primer_running = G.stop = false;
    pthread_cond_broadcast(&g_grow_done);
    unlock_state();
}

// ------------------------------------------------------------------ allocator

// Idle memory (reclaim_idle): whole pages of free, prepared space are handed back to the
// system with MADV_FREE_REUSABLE through the RW alias and taken back before they are
// allocated again. Measured on device: the pages stay executable (M2-signed-code-results.md).
static void advise(size_t first, size_t last, bool reusable) {   // pages [first, last)
    for (size_t i = first; i < last;) {
        if ((G.reusable[i] != 0) == reusable) { i++; continue; }
        size_t j = i;
        while (j < last && (G.reusable[j] != 0) != reusable) G.reusable[j++] = reusable;
        madvise(G.rw + i * PAGE, (j - i) * PAGE, reusable ? MADV_FREE_REUSABLE : MADV_FREE_REUSE);
        if (reusable) G.reusable_bytes += (j - i) * PAGE; else G.reusable_bytes -= (j - i) * PAGE;
        i = j;
    }
}

wi_jit_block wi_jit_alloc(size_t size, size_t align) {
    wi_jit_block b = { 0 };
    char line[400] = "";
    if (!size) { fail("wi_jit_alloc: size 0"); return b; }
    if (align < 16) align = 16;
    if (align & (align - 1)) { fail("wi_jit_alloc: align %zu not a power of two", align); return b; }
    if (round_up(size, 16) < size) { fail("wi_jit_alloc: size %zu too big", size); return b; }
    size = round_up(size, 16);
    double wait_from = 0;
    lock_state();
    for (;;) {
        if (!G.init) { fail("wi_jit_alloc: wi_jit_init not called (or failed)"); break; }
        // address-ordered first fit: freed blocks are used before fresh space
        free_node **pp = &G.free, *n = G.free;
        size_t a = 0;
        for (; n; pp = &n->next, n = n->next) {
            a = round_up(n->off, align);
            if (a >= n->off && a <= n->off + n->len && size <= n->off + n->len - a) break;
        }
        if (!n) {
            fail("code cache full (%zu MB at most, %zu KB in use, request %zu B)", G.reserve >> 20, G.used >> 10, size);
            if (!G.said_full) { G.said_full = true; snprintf(line, sizeof(line), "%s", t_err); }
            break;
        }
        if (a + size > G.primed) {
            // Only the free run at the end of the range reaches past G.primed: the pool has to grow.
            if (atomic_load(&g_detached)) {
                fail("code cache exhausted (only %zu MB was prepared before detaching)", G.primed >> 20);
                G.refused++;
                G.refused_bytes += size;
                // the 1st, 2nd, 4th, 8th...: Box64 asks again for every block that it can't store
                if (!(G.refused & (G.refused - 1)))
                    snprintf(line, sizeof(line), "%s: %zu KB in use, request %zu KB refused (%u so far); code that finds "
                             "no room is interpreted (slow)", t_err, G.used >> 10, size >> 10, G.refused);
                break;
            }
            if (!wait_from) { wait_from = now_s(); G.waits++; }
            if (G.growing) { wait_state(&g_grow_done); continue; }   // somebody is at it
            if (!grow_locked(grow_target(a + size), GROW_BLOCKING)) break;           // error is set
            continue;   // the lock was released meanwhile: search again
        }
        // carve [a, a+size) out of n
        size_t end = n->off + n->len;
        size_t front = a - n->off, back = end - (a + size);
        if (end == G.reserve) G.tail = a + size;
        if (front && back) {
            free_node *t = malloc(sizeof(free_node));
            t->off = a + size; t->len = back; t->next = n->next;
            n->len = front; n->next = t;
        } else if (front) {
            n->len = front;
        } else if (back) {
            n->off = a + size; n->len = back;
        } else {
            *pp = n->next;
            free(n);
        }
        if (G.reclaim) advise(a / PAGE, (a + size + PAGE - 1) / PAGE, false);
        G.used += size;
        if (G.used > G.peak) G.peak = G.used;
        b.rx = G.rx + a; b.rw = G.rw + a; b.size = size;
        if (G.primer_running && ahead_due()) pthread_cond_signal(&g_kick);
        break;
    }
    if (wait_from) G.wait_s += now_s() - wait_from;
    unlock_state();
    if (line[0]) logf_("%s", line);
    return b;
}

void wi_jit_free(wi_jit_block b) {
    if (!b.rx || !b.size) return;
    lock_state();
    size_t off = (size_t)((uintptr_t)b.rx - (uintptr_t)G.rx);
    if (!G.init || (uintptr_t)b.rx < (uintptr_t)G.rx || off > G.primed || b.size > G.primed - off) goto out;
    free_node *prev = NULL, *n = G.free;
    while (n && n->off < off) { prev = n; n = n->next; }
    free_node *m = malloc(sizeof(free_node));
    m->off = off; m->len = b.size; m->next = n;
    if (prev) prev->next = m; else G.free = m;
    if (n && m->off + m->len == n->off) { m->len += n->len; m->next = n->next; free(n); }
    if (prev && prev->off + prev->len == m->off) { prev->len += m->len; prev->next = m->next; free(m); m = prev; }
    if (m->off + m->len == G.reserve) G.tail = m->off;
    G.used -= b.size;
    if (G.reclaim) {
        // pages that are now free as a whole (the merged run, cut to what is prepared and
        // to the pages this block touched)
        size_t lo = round_up(m->off, PAGE), hi = m->off + m->len;
        if (hi > G.primed) hi = G.primed;
        hi &= ~(PAGE - 1);
        size_t first = off / PAGE, last = (off + b.size + PAGE - 1) / PAGE;
        if (first < lo / PAGE) first = lo / PAGE;
        if (last > hi / PAGE) last = hi / PAGE;
        if (first < last) advise(first, last, true);
    }
out:
    unlock_state();
}

void wi_jit_flush(void *rx, size_t len) { sys_icache_invalidate(rx, len); }

// ------------------------------------------------------------------ address translation

static void *translate(uintptr_t p, bool to_rx) {
    void *r = NULL;
    lock_state();
    uintptr_t from = to_rx ? (uintptr_t)G.rw : (uintptr_t)G.rx;
    uintptr_t to = to_rx ? (uintptr_t)G.rx : (uintptr_t)G.rw;
    if (G.init && p >= from && p < from + G.primed) { r = (void *)(to + (p - from)); goto out; }
    for (size_t i = 0; i < G.nmaps; i++) {
        alias_map *m = &G.maps[i];
        uintptr_t f = to_rx ? m->rw : m->rx, t = to_rx ? m->rx : m->rw;
        if (p >= f && p < f + m->len) { r = (void *)(t + (p - f)); goto out; }
    }
out:
    unlock_state();
    return r;
}

void *wi_jit_rw_to_rx(void *rw) { return translate((uintptr_t)rw, true); }
void *wi_jit_rx_to_rw(void *rx) { return translate((uintptr_t)rx, false); }

// ------------------------------------------------------------------ fixed-address images

// Checks [start, start+n) is fully mapped (false = hole) and reports whether
// every VM entry in it is anonymous memory (not file-backed).
static bool range_mapped(uintptr_t start, size_t n, bool *anon) {
    vm_address_t a = start;
    *anon = true;
    while (a < start + n) {
        vm_address_t r = a;
        vm_size_t size = 0;
        natural_t depth = 0;
        struct vm_region_submap_info_64 info;
        mach_msg_type_number_t count = VM_REGION_SUBMAP_INFO_COUNT_64;
        if (vm_region_recurse_64(mach_task_self(), &r, &size, &depth, (vm_region_recurse_info_t)&info, &count) != KERN_SUCCESS
            || r > a)
            return false;           // nothing mapped at a
        if (info.external_pager) *anon = false;
        a = r + size;
    }
    return true;
}

void *wi_jit_make_executable_at(void *addr, size_t len) {
    t_err[0] = 0;
    if (!len) { fail("make_executable_at: len 0"); return NULL; }
    uintptr_t start = (uintptr_t)addr & ~(uintptr_t)(PAGE - 1);
    size_t n = round_up((uintptr_t)addr + len, PAGE) - start;
    size_t pages = n / PAGE;
    if (!in_addr_limit(start, n)) { fail("make_executable_at: %p is above 64 GB, which StikDebug can't address", addr); return NULL; }

    if (!debugger_ready()) return NULL;

    // Measured on iOS 27 (docs/m2/jit-protocol.md): a page that was ever faulted
    // in while writable (even just read) does NOT become runnable when made r-x
    // and prepared. Only fresh, never-touched pages do. So: move the current
    // pages aside, map fresh pages at `addr`, make them r-x, have the debugger
    // prepare them, then copy the old contents back in through the RW alias.
    // (Fast path for callers: pass a fresh mapping and fill it via the alias.)
    char *vec = malloc(pages);
    uint8_t *need = malloc(pages);
    void *result = NULL;
    vm_address_t old = 0;
    bool replaced = false;
    bool anon;
    if (!range_mapped(start, n, &anon) || mincore((void *)start, n, vec) != 0) {
        fail("make_executable_at: %p+%zu KB is not (fully) mapped; map it first", (void *)start, n >> 10);
        goto out;
    }
    size_t ncopy = 0;
    for (size_t i = 0; i < pages; i++) ncopy += need[i] = !anon || vec[i] != 0;   // untouched anon page = zeros
    if (ncopy) {
        vm_prot_t cur = 0, max = 0;
        kern_return_t kr = vm_remap(mach_task_self(), &old, n, 0, VM_FLAGS_ANYWHERE, mach_task_self(), start,
                                    FALSE, &cur, &max, VM_INHERIT_NONE);
        if (kr == KERN_SUCCESS && !(cur & VM_PROT_READ))
            kr = vm_protect(mach_task_self(), old, n, FALSE, VM_PROT_READ);
        if (kr != KERN_SUCCESS) { fail("make_executable_at: can't move old contents: %s", mach_error_string(kr)); old = 0; goto out; }
    }
    if (mmap((void *)start, n, PROT_NONE, MAP_FIXED | MAP_PRIVATE | MAP_ANON, -1, 0) == MAP_FAILED) {
        fail("make_executable_at: can't map fresh pages at %p: %s", (void *)start, strerror(errno));
        goto out;
    }
    replaced = true;
    if (mprotect((void *)start, n, PROT_READ | PROT_EXEC) != 0) {
        fail("make_executable_at: mprotect r-x %p+%zu KB failed: %s", (void *)start, n >> 10, strerror(errno));
        goto out;
    }
    double trap_s;
    bool ok = prepare((void *)start, n, &trap_s);   // not under g_lock: the pool stays usable
    lock_state();
    G.prime_s += trap_s;
    G.fixed_s += trap_s;
    if (ok) G.fixed_bytes += n;
    unlock_state();
    if (!ok) goto out;
    uintptr_t rw = make_alias(start, n, 0);
    if (!rw) goto out;
    // copy old contents back; elsewhere undo the byte prepare wrote at each page start
    for (size_t i = 0; i < pages; i++) {
        if (need[i]) memcpy((void *)(rw + i * PAGE), (void *)(old + i * PAGE), PAGE);
        else *(uint8_t *)(rw + i * PAGE) = 0;
    }
    sys_icache_invalidate((void *)start, n);

    lock_state();
    if (G.nmaps == G.capmaps) {
        G.capmaps = G.capmaps ? G.capmaps * 2 : 16;
        G.maps = realloc(G.maps, G.capmaps * sizeof(alias_map));
    }
    G.maps[G.nmaps++] = (alias_map){ start, rw, n };
    unlock_state();
    result = (void *)(rw + ((uintptr_t)addr - start));
out:
    if (!result && replaced) {
        // put the caller's pages back as they were (or leave a fresh RW mapping)
        vm_address_t dst = start;
        vm_prot_t cur, max;
        if (!old || vm_remap(mach_task_self(), &dst, n, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, mach_task_self(),
                             old, FALSE, &cur, &max, VM_INHERIT_DEFAULT) != KERN_SUCCESS)
            mprotect((void *)start, n, PROT_READ | PROT_WRITE);
    }
    if (old) vm_deallocate(mach_task_self(), old, n);
    free(vec);
    free(need);
    return result;
}

bool wi_jit_release_alias(void *addr) {
    uintptr_t p = (uintptr_t)addr;
    bool found = false;
    alias_map m = { 0 };
    lock_state();
    for (size_t i = 0; i < G.nmaps; i++) {
        if (p >= G.maps[i].rx && p < G.maps[i].rx + G.maps[i].len) {
            m = G.maps[i];
            G.maps[i] = G.maps[--G.nmaps];
            found = true;
            break;
        }
    }
    unlock_state();
    if (found) vm_deallocate(mach_task_self(), m.rw, m.len);
    else fail("release_alias: %p is not a make_executable_at range", addr);
    return found;
}

// ------------------------------------------------------------------ detach, status

#define DETACH_WAIT_S 2.0

bool wi_jit_detach(bool prime_rest) {
    WI_SIGNALS_WAIT;        // this thread owns G.growing for a while
    t_err[0] = 0;
    char line[400] = "";
    lock_state();
    if (atomic_load(&g_detached)) { unlock_state(); return true; }
    // Own G.growing from here to the end: no chunk can be in flight, or start, while the
    // debugger is told to leave.
    while (G.growing) wait_state(&g_grow_done);
    G.growing = true;
    uint8_t *rx = G.rx, *rw = G.rw;
    size_t from = G.primed, n = G.init && prime_rest ? G.reserve - G.primed : 0;
    bool init = G.init;
    unlock_state();

    bool ok = debugger_ready();
    if (ok && n) {
        double trap_s, t0 = now_s();
        ok = grow_range(rx, rw, from, n, &trap_s);
        lock_state();
        grow_done(ok, GROW_DETACH, from, n, now_s() - t0, trap_s, line, sizeof(line));
        unlock_state();
    }
    if (ok) {
        double t0 = now_s();
        atomic_store(&g_left, false);
        wi_jit_dbg_detach();
        atomic_store(&g_detached, true);
        // The debugger resumes the app by detaching from it, so this is normally true at once.
        bool left;
        while (!(left = !wi_jit_debugger_attached()) && now_s() - t0 < DETACH_WAIT_S) usleep(2000);
        atomic_store(&g_left, left);
        g_detach_s = now_s() - t0;
        if (!left)
            logf_("the debugger was asked to leave %.1f s ago and is still attached: it will not be asked for anything again, "
                  "but signals still go through it", g_detach_s);
    }
    lock_state();
    G.growing = false;
    pthread_cond_broadcast(&g_grow_done);
    unlock_state();
    if (line[0]) logf_("%s", line);
    if (ok && init) logf_("detached: the code cache stays at %zu KB prepared", (from + n) >> 10);
    return ok;
}

bool wi_jit_reattach(void) {
    t_err[0] = 0;
    if (!atomic_load(&g_detached)) return true;
    bool attached = wi_jit_debugger_attached();
    if (!attached) {
        atomic_store(&g_left, true);
        return (void)fail("no debugger is attached"), false;
    }
    if (!atomic_load(&g_left))
        return (void)fail("the debugger that was asked to leave has not left"), false;
    atomic_store(&g_server, 0);     // it may be another kind: ask again
    atomic_store(&g_detached, false);
    return true;
}

bool wi_jit_prepare_pool(size_t total) {
    WI_SIGNALS_WAIT;
    t_err[0] = 0;
    bool ok = true;
    double t0 = now_s();
    size_t want = round_up(total, PAGE);
    lock_state();
    size_t before = G.primed, end = want < G.reserve ? want : G.reserve;
    while (G.init && G.primed < end) {
        if (G.growing) { wait_state(&g_grow_done); continue; }
        size_t n = end - G.primed;
        if (!(ok = grow_locked(G.primed + (n < POOL_STEP ? n : POOL_STEP), GROW_POOL))) break;
    }
    if (!G.init) {
        fail("wi_jit_prepare_pool: wi_jit_init not called (or failed)");
        ok = false;
    } else if (ok && G.primed < want) {
        fail("only %zu MB of address space were reserved for code", G.reserve >> 20);
        ok = false;
    }
    if (G.init && G.reclaim) advise(round_up(G.tail, PAGE) / PAGE, G.primed / PAGE, true);
    size_t primed = G.primed;
    unlock_state();
    logf_("pool: %zu MB prepared (+%zu MB in %.3f s)%s%s", primed >> 20, (primed - before) >> 20, now_s() - t0,
          ok ? "" : ", less than wanted: ", ok ? "" : t_err);
    return ok;
}

static void fill_status(wi_jit_status *s) {   // caller holds g_lock
    memset(s, 0, sizeof(*s));
    s->server_extensions = atomic_load(&g_server) == 2;
    s->initialized = G.init;
    s->detached = atomic_load(&g_detached);
    s->reserve = G.reserve;
    s->primed = G.primed;
    s->used = G.used;
    s->prime_seconds = G.prime_s;
    s->initial = G.initial;
    s->chunk = G.chunk;
    s->low_water = G.low_water;
    s->peak_used = G.peak;
    s->reusable = G.reusable_bytes;
    s->init_seconds = G.init_s;
    s->grows = G.grows;
    s->grows_blocking = G.grows_blocking;
    s->grow_failures = G.grow_failures;
    s->grow_seconds = G.grow_s;
    s->grow_max_seconds = G.grow_max_s;
    s->alloc_waits = G.waits;
    s->alloc_wait_seconds = G.wait_s;
    s->refused = G.refused;
    s->refused_bytes = G.refused_bytes;
    s->debugger_left = s->detached && atomic_load(&g_left);
    s->detach_seconds = g_detach_s;
    s->fixed_bytes = G.fixed_bytes;
    s->fixed_seconds = G.fixed_s;
    s->rx_base = G.rx;
    s->rw_base = G.rw;
}

wi_jit_status wi_jit_get_status(void) {
    wi_jit_status s;
    lock_state();
    fill_status(&s);
    unlock_state();
    s.cs_debugged = wi_process_is_debugged();
    s.traced = wi_jit_debugger_attached();
    return s;
}

size_t wi_jit_status_line(char *buf, size_t len) {
    wi_jit_status s;
    // Bounded wait: this is also called from atexit handlers, where a thread that will
    // never run again may hold the lock.
    int tries = 0;
    while (pthread_mutex_trylock(&g_lock) != 0) {
        if (++tries > 100) return (size_t)snprintf(buf, len, "code cache busy (no status)");
        usleep(200);
    }
    fill_status(&s);
    pthread_mutex_unlock(&g_lock);
    if (!s.initialized)
        return (size_t)snprintf(buf, len, "no code cache; fixed-address code %.1f MB prepared in %.2f s%s",
                                (double)s.fixed_bytes / 1048576, s.fixed_seconds, s.detached ? "; detached" : "");
    char end[80] = "";
    if (s.detached) snprintf(end, sizeof(end), "; detached, %u requests (%zu MB) refused", s.refused, s.refused_bytes >> 20);
    return (size_t)snprintf(buf, len,
        "code cache %.1f of %zu MB prepared (initial %.1f, chunk %.1f, ahead below %.1f), used %.1f MB (peak %.1f), "
        "%u grows (%u blocking, %u failed) in %.2f s (longest %.2f s), init %.2f s, %u allocations waited %.2f s, "
        "reusable %.1f MB; fixed-address code %.1f MB in %.2f s; debugger time %.2f s%s",
        (double)s.primed / 1048576, s.reserve >> 20, (double)s.initial / 1048576, (double)s.chunk / 1048576,
        (double)s.low_water / 1048576, (double)s.used / 1048576, (double)s.peak_used / 1048576,
        s.grows, s.grows_blocking, s.grow_failures, s.grow_seconds, s.grow_max_seconds, s.init_seconds,
        s.alloc_waits, s.alloc_wait_seconds, (double)s.reusable / 1048576,
        (double)s.fixed_bytes / 1048576, s.fixed_seconds, s.prime_seconds, end);
}

#ifdef WI_JIT_HOST_TEST
// Internal consistency of the pool, for tests/jit-pool: NULL, or what is wrong.
const char *wi_jit_test_check(void) {
    static __thread char msg[200];
    const char *bad = NULL;
    lock_state();
    size_t free_bytes = 0, prev_end = 0, tail = G.reserve, marked = 0;
    bool first = true;
    for (free_node *n = G.free; n && !bad; n = n->next) {
        if (!n->len) bad = "empty free node";
        else if (!first && n->off <= prev_end) bad = "free list unsorted or not coalesced";
        else if (n->off + n->len > G.reserve) bad = "free node beyond the range";
        free_bytes += n->len;
        prev_end = n->off + n->len;
        first = false;
        if (prev_end == G.reserve) tail = n->off;
        for (size_t i = round_up(n->off, PAGE) / PAGE; G.reusable && (i + 1) * PAGE <= prev_end; i++) marked += G.reusable[i] != 0;
    }
    if (!bad && G.init) {
        if (free_bytes + G.used != G.reserve) bad = "free + used != range";
        else if (tail != G.tail) bad = "tail is wrong";
        else if (G.tail > G.primed) bad = "allocation beyond what is prepared";
        else if (G.primed > G.reserve) bad = "prepared beyond the range";
        else if (G.reusable) {
            size_t all = 0;
            for (size_t i = 0; i < G.reserve / PAGE; i++) {
                all += G.reusable[i] != 0;
                if (G.reusable[i] && (i + 1) * PAGE > G.primed) bad = "reusable page is not prepared";
            }
            if (!bad && all != marked) bad = "a reusable page is (partly) allocated";
            if (!bad && all * PAGE != G.reusable_bytes) bad = "reusable byte count is wrong";
        }
    }
    if (bad) snprintf(msg, sizeof(msg), "%s (range %zu, prepared %zu, used %zu, tail %zu)", bad, G.reserve, G.primed, G.used, G.tail);
    unlock_state();
    return bad ? msg : NULL;
}
size_t wi_jit_test_free_nodes(void) {
    size_t n = 0;
    lock_state();
    for (free_node *f = G.free; f; f = f->next) n++;
    unlock_state();
    return n;
}
#endif
