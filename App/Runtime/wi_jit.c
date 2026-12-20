// Executable memory for WiniOS. See wi_jit.h and docs/m2/jit-protocol.md.
#include "wi_jit.h"
#include "winios_runtime.h"

#include <errno.h>
#include <libkern/OSCacheControl.h>
#include <mach/mach.h>
#include <mach/vm_map.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#include <unistd.h>

#define PAGE ((size_t)WI_JIT_PAGE)
#define ADDR_LIMIT (1ull << 36)   // StikDebug's prepare_memory_region encodes 9 hex digits

// ------------------------------------------------------------------ errors

static __thread char t_err[320];

static const char *fail(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(t_err, sizeof(t_err), fmt, ap);
    va_end(ap);
    return t_err;
}

const char *wi_jit_error(void) { return t_err; }

static double now_s(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (double)tv.tv_sec + tv.tv_usec / 1e6;
}

static size_t round_up(size_t v, size_t a) { return (v + a - 1) & ~(a - 1); }

// ------------------------------------------------------------------ debugger traps

__attribute__((noinline)) uint64_t wi_jit_trap(uint64_t cmd, uint64_t a0, uint64_t a1, uint64_t a2) {
    register uint64_t x0 __asm__("x0") = a0;
    register uint64_t x1 __asm__("x1") = a1;
    register uint64_t x2 __asm__("x2") = a2;
    register uint64_t x16 __asm__("x16") = cmd;
    __asm__ volatile("brk #0xf00d" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x16) : : "memory");
    return x0;
}

// One request at a time: the debugger serves one stopped thread per round trip.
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
    struct kinfo_proc kp;
    size_t sz = sizeof(kp);
    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PID, getpid() };
    memset(&kp, 0, sizeof(kp));
    if (sysctl(mib, 4, &kp, &sz, NULL, 0) != 0) return false;
    return (kp.kp_proc.p_flag & P_TRACED) != 0;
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

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static struct {
    bool init, detached, ext, checked_ext;
    uint8_t *rx, *rw;
    size_t reserve, chunk, primed, used;
    double prime_s;
    free_node *free;
    alias_map *maps;
    size_t nmaps, capmaps;
} G;

// Can we talk to a debugger right now? Sets the error and returns false if not.
static bool debugger_ready(void) {
    if (G.detached)
        return (void)fail("JIT was finalized (wi_jit_detach): the debugger has left, so no new memory can be "
                    "made executable. Relaunch with JIT enabled."), false;
    if (!wi_process_is_debugged())
        return (void)fail("No debugger attached, so code can't be made executable. Enable JIT for WiniOS in "
                    "StikDebug (script: universal.js) or run scripts/device-jit-test.sh, then relaunch."), false;
    if (!wi_jit_debugger_attached())
        return (void)fail("A debugger enabled JIT but is no longer attached. On this device (TXM) every "
                    "executable page must be prepared by an attached debugger: in StikDebug, assign "
                    "the universal.js script to WiniOS and enable JIT again."), false;
    if (!G.checked_ext) {
        G.ext = wi_jit_dbg_ping() == WI_JIT_PING_REPLY;
        G.checked_ext = true;
    }
    return true;
}

static bool in_addr_limit(uintptr_t start, size_t len) { return start + len <= ADDR_LIMIT; }

// Debugger-prepare [p, p+n): page-aligned, already r-x. Caller holds g_lock.
static bool prepare(void *p, size_t n) {
    double t = now_s();
    void *r = wi_jit_dbg_prepare(p, n);
    G.prime_s += now_s() - t;   // callers hold g_lock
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

// Prime the code cache up to `end` (offset). Caller holds g_lock.
static bool prime_upto(size_t end) {
    if (end > G.reserve) end = G.reserve;
    while (G.primed < end) {
        size_t n = G.chunk ? G.chunk : G.reserve;
        if (n > G.reserve - G.primed) n = G.reserve - G.primed;
        if (!debugger_ready()) return false;
        uint8_t *p = G.rx + G.primed;
        if (mprotect(p, n, PROT_READ | PROT_EXEC) != 0)
            return (void)fail("mprotect r-x of code cache failed: %s", strerror(errno)), false;
        if (!prepare(p, n)) return false;
        if (!make_alias((uintptr_t)p, n, (uintptr_t)(G.rw + G.primed))) return false;
        G.primed += n;
    }
    return true;
}

// ------------------------------------------------------------------ init

const char *wi_jit_init(size_t reserve) {
    wi_jit_options o = { .reserve = reserve };
    return wi_jit_init_ex(&o);
}

const char *wi_jit_init_ex(const wi_jit_options *opts) {
    t_err[0] = 0;
    pthread_mutex_lock(&g_lock);
    const char *err = NULL;
    if (G.init) { err = fail("wi_jit_init: already initialized"); goto out; }
    if (!opts || !opts->reserve) { err = fail("wi_jit_init: reserve must be > 0"); goto out; }
    if (!debugger_ready()) { err = t_err; goto out; }

    size_t reserve = round_up(opts->reserve, PAGE);
    size_t chunk = opts->prime_chunk ? round_up(opts->prime_chunk, PAGE) : 0;
    void *rx = mmap(opts->base_hint, reserve, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (rx == MAP_FAILED) { err = fail("can't reserve %zu MB for code: %s", reserve >> 20, strerror(errno)); goto out; }
    if (!in_addr_limit((uintptr_t)rx, reserve)) {
        munmap(rx, reserve);
        err = fail("code region %p+%zu MB is above 64 GB, which StikDebug can't address", rx, reserve >> 20);
        goto out;
    }
    void *rw = mmap(NULL, reserve, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (rw == MAP_FAILED) {
        munmap(rx, reserve);
        err = fail("can't reserve %zu MB for the RW alias: %s", reserve >> 20, strerror(errno));
        goto out;
    }
    G.rx = rx; G.rw = rw; G.reserve = reserve; G.chunk = chunk; G.primed = 0; G.used = 0;
    if (!prime_upto(chunk ? chunk : reserve)) {
        err = t_err;
        munmap(rx, reserve); munmap(rw, reserve);
        G.rx = G.rw = NULL; G.reserve = 0;
        goto out;
    }
    G.free = calloc(1, sizeof(free_node));
    G.free->off = 0; G.free->len = reserve;
    G.init = true;
out:
    pthread_mutex_unlock(&g_lock);
    return err;
}

bool wi_jit_is_initialized(void) { return G.init; }

void wi_jit_shutdown(void) {
    pthread_mutex_lock(&g_lock);
    if (G.init) {
        // Primed pages can't be mapped over (MAP_FIXED fails), but they can be unmapped.
        munmap(G.rx, G.reserve);
        munmap(G.rw, G.reserve);
        for (free_node *n = G.free, *next; n; n = next) { next = n->next; free(n); }
        G.free = NULL;
        G.rx = G.rw = NULL;
        G.reserve = G.chunk = G.primed = G.used = 0;
        G.prime_s = 0;
        G.init = false;
    }
    pthread_mutex_unlock(&g_lock);
}

// ------------------------------------------------------------------ allocator

wi_jit_block wi_jit_alloc(size_t size, size_t align) {
    wi_jit_block b = { 0 };
    if (!size) { fail("wi_jit_alloc: size 0"); return b; }
    if (align < 16) align = 16;
    if (align & (align - 1)) { fail("wi_jit_alloc: align %zu not a power of two", align); return b; }
    size = round_up(size, 16);
    pthread_mutex_lock(&g_lock);
    if (!G.init) { fail("wi_jit_alloc: wi_jit_init not called (or failed)"); goto out; }
    free_node **pp = &G.free;
    for (free_node *n = G.free; n; pp = &n->next, n = n->next) {
        size_t a = round_up(n->off, align);
        size_t end = n->off + n->len;
        if (a < n->off || a + size > end) continue;
        if (a + size > G.primed) {
            size_t want = G.chunk ? round_up(a + size, G.chunk) : a + size;
            if (G.detached) { fail("code cache exhausted (only %zu MB was prepared before detaching)", G.primed >> 20); goto out; }
            if (!prime_upto(want)) goto out;
        }
        // carve [a, a+size) out of n
        size_t front = a - n->off, back = end - (a + size);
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
        G.used += size;
        b.rx = G.rx + a; b.rw = G.rw + a; b.size = size;
        goto out;
    }
    fail("code cache full (%zu MB reserved, %zu KB in use, request %zu B)", G.reserve >> 20, G.used >> 10, size);
out:
    pthread_mutex_unlock(&g_lock);
    return b;
}

void wi_jit_free(wi_jit_block b) {
    if (!b.rx || !b.size) return;
    pthread_mutex_lock(&g_lock);
    size_t off = (size_t)((uint8_t *)b.rx - G.rx);
    if (!G.init || (uint8_t *)b.rx < G.rx || off + b.size > G.reserve) goto out;
    free_node *prev = NULL, *n = G.free;
    while (n && n->off < off) { prev = n; n = n->next; }
    free_node *m = malloc(sizeof(free_node));
    m->off = off; m->len = b.size; m->next = n;
    if (prev) prev->next = m; else G.free = m;
    if (n && m->off + m->len == n->off) { m->len += n->len; m->next = n->next; free(n); }
    if (prev && prev->off + prev->len == m->off) { prev->len += m->len; prev->next = m->next; free(m); }
    G.used -= b.size;
out:
    pthread_mutex_unlock(&g_lock);
}

void wi_jit_flush(void *rx, size_t len) { sys_icache_invalidate(rx, len); }

// ------------------------------------------------------------------ address translation

static void *translate(uintptr_t p, bool to_rx) {
    void *r = NULL;
    pthread_mutex_lock(&g_lock);
    uintptr_t from = to_rx ? (uintptr_t)G.rw : (uintptr_t)G.rx;
    uintptr_t to = to_rx ? (uintptr_t)G.rx : (uintptr_t)G.rw;
    if (G.init && p >= from && p < from + G.primed) { r = (void *)(to + (p - from)); goto out; }
    for (size_t i = 0; i < G.nmaps; i++) {
        alias_map *m = &G.maps[i];
        uintptr_t f = to_rx ? m->rw : m->rx, t = to_rx ? m->rx : m->rw;
        if (p >= f && p < f + m->len) { r = (void *)(t + (p - f)); goto out; }
    }
out:
    pthread_mutex_unlock(&g_lock);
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

    pthread_mutex_lock(&g_lock);
    bool ready = debugger_ready();
    pthread_mutex_unlock(&g_lock);
    if (!ready) return NULL;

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
    pthread_mutex_lock(&g_lock);
    bool ok = prepare((void *)start, n);
    pthread_mutex_unlock(&g_lock);
    if (!ok) goto out;
    uintptr_t rw = make_alias(start, n, 0);
    if (!rw) goto out;
    // copy old contents back; elsewhere undo the byte prepare wrote at each page start
    for (size_t i = 0; i < pages; i++) {
        if (need[i]) memcpy((void *)(rw + i * PAGE), (void *)(old + i * PAGE), PAGE);
        else *(uint8_t *)(rw + i * PAGE) = 0;
    }
    sys_icache_invalidate((void *)start, n);

    pthread_mutex_lock(&g_lock);
    if (G.nmaps == G.capmaps) {
        G.capmaps = G.capmaps ? G.capmaps * 2 : 16;
        G.maps = realloc(G.maps, G.capmaps * sizeof(alias_map));
    }
    G.maps[G.nmaps++] = (alias_map){ start, rw, n };
    pthread_mutex_unlock(&g_lock);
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
    pthread_mutex_lock(&g_lock);
    for (size_t i = 0; i < G.nmaps; i++) {
        if (p >= G.maps[i].rx && p < G.maps[i].rx + G.maps[i].len) {
            m = G.maps[i];
            G.maps[i] = G.maps[--G.nmaps];
            found = true;
            break;
        }
    }
    pthread_mutex_unlock(&g_lock);
    if (found) vm_deallocate(mach_task_self(), m.rw, m.len);
    else fail("release_alias: %p is not a make_executable_at range", addr);
    return found;
}

// ------------------------------------------------------------------ detach, status

bool wi_jit_detach(bool prime_rest) {
    t_err[0] = 0;
    pthread_mutex_lock(&g_lock);
    bool ok = false;
    if (G.detached) { ok = true; goto out; }
    if (!debugger_ready()) goto out;
    if (G.init && prime_rest && !prime_upto(G.reserve)) goto out;
    wi_jit_dbg_detach();
    G.detached = true;
    ok = true;
out:
    pthread_mutex_unlock(&g_lock);
    return ok;
}

wi_jit_status wi_jit_get_status(void) {
    wi_jit_status s;
    pthread_mutex_lock(&g_lock);
    s.cs_debugged = wi_process_is_debugged();
    s.traced = wi_jit_debugger_attached();
    s.server_extensions = G.ext;
    s.initialized = G.init;
    s.detached = G.detached;
    s.reserve = G.reserve;
    s.primed = G.primed;
    s.used = G.used;
    s.prime_seconds = G.prime_s;
    pthread_mutex_unlock(&g_lock);
    return s;
}
