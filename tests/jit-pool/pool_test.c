// Host test (macOS arm64, real 16 KB pages) of the growing JIT code cache: the real
// App/Runtime/wi_jit.c built with -DWI_JIT_HOST_TEST, where the only thing replaced is
// the debugger (wi_jit_test_trap below). mprotect to r-x, the vm_remap RW alias, the
// allocator, the primer thread and the code that is written and called are the real
// thing; macOS simply runs code from r-x pages without any priming.
//
// The fake debugger checks what the phone would punish:
//   - a prepare request for pages that are not r-x, or that were touched before
//     (mincore): on iOS such pages never become executable
//   - a trap while no debugger is attached, or after detach: the app would die
//   - two traps in flight at once
// and every block the pool hands out is checked to lie in prepared pages.
//
// Usage: pool_test            runs every test, each in its own process
//        pool_test <name>     runs one
#include "wi_jit.h"

#include <errno.h>
#include <limits.h>
#include <libkern/OSCacheControl.h>
#include <mach/mach.h>
#include <mach/vm_map.h>
#include <pthread.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#define PAGE ((size_t)WI_JIT_PAGE)
#define KB (1024u)
#define MB (1024u * 1024u)
#define LIMIT (1ull << 36)

const char *wi_jit_test_check(void);
size_t wi_jit_test_free_nodes(void);

// ---------------------------------------------------------------- fake debugger

static atomic_bool dbg_attached = true;    // P_TRACED
static atomic_bool dbg_cs = true;          // CS_DEBUGGED
static atomic_int dbg_server = 2;          // 2 = WiniOS lldb server, 1 = stock StikDebug
static atomic_int dbg_in_trap;
static atomic_uint dbg_us_per_page;        // how slow the debugger is
static atomic_int dbg_fail_prepares;       // answer this many prepare requests with 0
static atomic_bool dbg_allow_again;        // a range may be prepared twice (after a failed try)
static atomic_uint dbg_prepares, dbg_prepares_primer, dbg_pings, dbg_detaches;
static atomic_ullong dbg_pages;
static atomic_int dbg_mode;
static atomic_uint dbg_leave_us;           // the debugger needs this long to leave; UINT_MAX: it stays
static _Atomic uint8_t *dbg_prepared;      // one byte per 16 KB page below 64 GB

static void die(const char *fmt, ...) __attribute__((format(printf, 1, 2), noreturn));
static void die(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "    FAIL: ");
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
    _exit(1);
}
#define CHECK(cond, ...) do { if (!(cond)) die(__VA_ARGS__); } while (0)

bool wi_process_is_debugged(void) { return atomic_load(&dbg_cs); }
bool wi_jit_test_traced(void) { return atomic_load(&dbg_attached); }

static bool on_primer_thread(void) {
    char name[64] = "";
    pthread_getname_np(pthread_self(), name, sizeof(name));
    return !strcmp(name, "wi_jit primer");
}

// Protection of [addr, addr+len): 0xff if part of it is unmapped, 0xfe if it is not uniform.
static vm_prot_t protection_at(uintptr_t addr, size_t len) {
    vm_prot_t prot = 0xfd;
    for (uintptr_t at = addr; at < addr + len;) {
        vm_address_t a = at;
        vm_size_t size = 0;
        vm_region_basic_info_data_64_t info;
        mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
        mach_port_t obj = MACH_PORT_NULL;
        if (vm_region_64(mach_task_self(), &a, &size, VM_REGION_BASIC_INFO_64, (vm_region_info_t)&info, &count, &obj) != KERN_SUCCESS || a > at)
            return 0xff;
        if (prot != 0xfd && prot != info.protection) return 0xfe;
        prot = info.protection;
        at = a + size;
    }
    return prot;
}

static void *leave_later(void *arg) {
    (void)arg;
    usleep(atomic_load(&dbg_leave_us));
    atomic_store(&dbg_attached, false);
    return NULL;
}

uint64_t wi_jit_test_trap(uint64_t cmd, uint64_t a0, uint64_t a1, uint64_t a2) {
    (void)a2;
    if (!atomic_load(&dbg_attached)) die("trap 0x%llx with no debugger attached: the app would be killed", (unsigned long long)cmd);
    if (atomic_fetch_add(&dbg_in_trap, 1) != 0) die("two debugger requests in flight");
    uint64_t r = a0;   // an unknown command leaves x0 alone, like StikDebug
    if (cmd == WI_JIT_CMD_PING) {
        atomic_fetch_add(&dbg_pings, 1);
        if (atomic_load(&dbg_server) == 2) r = WI_JIT_PING_REPLY;
    } else if (cmd == WI_JIT_CMD_PRIME_MODE) {
        if (atomic_load(&dbg_server) == 2 && a0 < 5) { atomic_store(&dbg_mode, (int)a0); r = WI_JIT_PRIME_MODE_REPLY + a0; }
    } else if (cmd == WI_JIT_CMD_DETACH) {
        atomic_fetch_add(&dbg_detaches, 1);
        unsigned us = atomic_load(&dbg_leave_us);
        if (!us) atomic_store(&dbg_attached, false);
        else if (us != UINT_MAX) {
            pthread_t th;
            pthread_create(&th, NULL, leave_later, NULL);
            pthread_detach(th);
        }
    } else if (cmd == WI_JIT_CMD_PREPARE) {
        uintptr_t addr = (uintptr_t)a0;
        size_t len = (size_t)a1, pages = len / PAGE;
        if (!addr || !len || (addr | len) & (PAGE - 1)) die("prepare(%p, %zu): not whole pages", (void *)addr, len);
        if (addr + len > LIMIT) die("prepare(%p, %zu): above 64 GB, StikDebug can't address it", (void *)addr, len);
        vm_prot_t prot = protection_at(addr, len);
        if (prot != (VM_PROT_READ | VM_PROT_EXECUTE)) die("prepare(%p, %zu KB): pages are not r-x (protection %#x)", (void *)addr, len >> 10, prot);
        char *vec = malloc(pages);
        if (mincore((void *)addr, len, vec) != 0) die("mincore: %s", strerror(errno));
        for (size_t i = 0; i < pages; i++)
            if (vec[i] & (MINCORE_INCORE | MINCORE_MODIFIED | MINCORE_REFERENCED))
                die("prepare(%p): page %zu was touched before it was prepared (it could never run code on iOS)", (void *)addr, i);
        free(vec);
        atomic_fetch_add(&dbg_prepares, 1);
        if (on_primer_thread()) atomic_fetch_add(&dbg_prepares_primer, 1);
        if (atomic_load(&dbg_us_per_page)) usleep(atomic_load(&dbg_us_per_page) * (unsigned)pages);
        if (atomic_load(&dbg_fail_prepares) > 0) {
            atomic_fetch_sub(&dbg_fail_prepares, 1);
            atomic_store(&dbg_allow_again, true);
            r = 0;
        } else {
            for (size_t i = 0; i < pages; i++)
                if (atomic_exchange(&dbg_prepared[addr / PAGE + i], 1) && !atomic_load(&dbg_allow_again))
                    die("prepare(%p): page %zu is prepared a second time", (void *)addr, i);
            atomic_fetch_add(&dbg_pages, pages);
            r = addr;
        }
    }
    atomic_fetch_sub(&dbg_in_trap, 1);
    return r;
}

// ---------------------------------------------------------------- helpers

static uint32_t movz_w0(uint32_t v) { return 0x52800000 | ((v & 0xffff) << 5); }
#define RET 0xd65f03c0u
static void put_ret(void *rw, uint32_t v) {
    uint32_t code[2] = { movz_w0(v), RET };
    memcpy(rw, code, sizeof(code));
}
static int call(void *rx) { return ((int (*)(void))rx)(); }

static bool is_prepared(const void *rx, size_t size) {
    uintptr_t a = (uintptr_t)rx;
    for (uintptr_t p = a / PAGE; p <= (a + size - 1) / PAGE; p++)
        if (!atomic_load(&dbg_prepared[p])) return false;
    return true;
}

// Allocates, checks the block is in prepared memory, and writes + runs code in its
// first and last 16 bytes.
static wi_jit_block take(size_t size, size_t align, uint32_t tag) {
    wi_jit_block b = wi_jit_alloc(size, align);
    if (!b.rx) return b;
    CHECK(b.size >= size && !((uintptr_t)b.rx & (align - 1)), "block %p size %zu: wrong size or alignment", b.rx, b.size);
    CHECK(is_prepared(b.rx, b.size), "block %p+%zu was handed out before the debugger prepared it", b.rx, b.size);
    CHECK(wi_jit_rx_to_rw(b.rx) == b.rw && wi_jit_rw_to_rx(b.rw) == b.rx, "address translation of %p", b.rx);
    put_ret(b.rw, tag);
    if (b.size >= 32) put_ret((uint8_t *)b.rw + b.size - 16, tag + 1);
    wi_jit_flush(b.rx, b.size);
    return b;
}
static void verify(wi_jit_block b, uint32_t tag) {
    CHECK(call(b.rx) == (int)(tag & 0xffff), "block %p: code returned %d, not %u (overlap?)", b.rx, call(b.rx), tag & 0xffff);
    if (b.size >= 32)
        CHECK(call((uint8_t *)b.rx + b.size - 16) == (int)((tag + 1) & 0xffff), "block %p: its end was overwritten", b.rx);
}
static void consistent(void) {
    const char *bad = wi_jit_test_check();
    CHECK(!bad, "pool inconsistent: %s", bad);
}
static void must_init(const wi_jit_options *o) {
    const char *err = wi_jit_init_ex(o);
    CHECK(!err, "wi_jit_init_ex: %s", err);
    consistent();
}

// wi_jit_shutdown unmaps the pool: its pages are no longer prepared pages.
static void shutdown_pool(void) {
    wi_jit_status s = wi_jit_get_status();
    wi_jit_shutdown();
    for (size_t i = 0; s.rx_base && i < s.reserve / PAGE; i++) atomic_store(&dbg_prepared[(uintptr_t)s.rx_base / PAGE + i], 0);
}

static char g_log[64][400];
static atomic_int g_log_n;
static void keep_log(const char *line) {
    int i = atomic_fetch_add(&g_log_n, 1);
    if (i < 64) snprintf(g_log[i], sizeof(g_log[i]), "%s", line);
    if (getenv("POOL_TEST_VERBOSE")) fprintf(stderr, "      jit: %s\n", line);
}
static bool logged(const char *text) {
    for (int i = 0; i < atomic_load(&g_log_n) && i < 64; i++)
        if (strstr(g_log[i], text)) return true;
    return false;
}

static uint32_t rnd_r(uint32_t *state) { *state = *state * 1103515245 + 12345; return *state >> 8; }

// ---------------------------------------------------------------- tests

// The fixed pool, as before: everything prepared in one request during init.
static void t_fixed(void) {
    const char *err = wi_jit_init(16 * MB);   // 600 blocks aligned to 16 KB need 600 pages by themselves
    CHECK(!err, "init: %s", err);
    wi_jit_status s = wi_jit_get_status();
    CHECK(s.primed == 16 * MB && s.reserve == 16 * MB && s.chunk == 0, "fixed pool: primed %zu reserve %zu", s.primed, s.reserve);
    CHECK(atomic_load(&dbg_prepares) == 1 && atomic_load(&dbg_pings) == 1, "expected 1 prepare and 1 ping, got %u and %u",
          atomic_load(&dbg_prepares), atomic_load(&dbg_pings));
    enum { N = 3000 };
    static const size_t aligns[] = { 16, 64, 256, 4096, 16384 };
    static wi_jit_block b[N];
    uint32_t r = 1;
    for (int i = 0; i < N; i++) {
        b[i] = take(16 + rnd_r(&r) % 2048, aligns[rnd_r(&r) % 5], (uint32_t)i);
        CHECK(b[i].rx, "alloc %d: %s", i, wi_jit_error());
    }
    for (int i = 0; i < N; i++) verify(b[i], (uint32_t)i);
    for (int i = 0; i < N; i += 2) wi_jit_free(b[i]);
    consistent();
    for (int i = 0; i < N; i += 2) {
        b[i] = take(16 + rnd_r(&r) % 2048, aligns[rnd_r(&r) % 5], (uint32_t)i + 7);
        CHECK(b[i].rx, "realloc %d: %s", i, wi_jit_error());
    }
    for (int i = 0; i < N; i++) verify(b[i], (uint32_t)(i % 2 ? i : i + 7));
    for (int i = 0; i < N; i++) wi_jit_free(b[i]);
    consistent();
    s = wi_jit_get_status();
    CHECK(s.used == 0 && wi_jit_test_free_nodes() == 1, "after freeing all: used %zu, %zu free nodes", s.used, wi_jit_test_free_nodes());
    CHECK(s.grows == 0 && atomic_load(&dbg_prepares) == 1, "a fixed pool must not grow");
    wi_jit_block big = wi_jit_alloc(1u << 30, 16);
    CHECK(!big.rx && strstr(wi_jit_error(), "code cache full"), "alloc(1 GB): %s", wi_jit_error());
    CHECK(!wi_jit_alloc(0, 16).rx && !wi_jit_alloc(64, 24).rx, "size 0 / bad alignment must fail");
    shutdown_pool();
    CHECK(!wi_jit_is_initialized(), "shutdown");
}

// prime_chunk without low_water (the old lazy mode): chunks are prepared by the
// allocating thread, exactly when an allocation reaches them.
static void t_lazy(void) {
    wi_jit_options o = { .reserve = 16 * MB, .prime_chunk = 1 * MB };
    must_init(&o);
    CHECK(wi_jit_get_status().primed == 1 * MB, "first chunk only: %zu", wi_jit_get_status().primed);
    size_t n = 0;
    while (wi_jit_get_status().used < 6 * MB) {
        wi_jit_block b = take(4096, 16, (uint32_t)n);
        CHECK(b.rx, "alloc %zu: %s", n, wi_jit_error());
        verify(b, (uint32_t)n++);
    }
    wi_jit_status s = wi_jit_get_status();
    CHECK(s.primed == 6 * MB, "6 MB of blocks need exactly 6 chunks, primed %zu KB", s.primed >> 10);
    CHECK(s.grows == 5 && s.grows_blocking == 5 && s.alloc_waits == 5, "grows %u blocking %u waits %u", s.grows, s.grows_blocking, s.alloc_waits);
    CHECK(atomic_load(&dbg_prepares) == 6, "one debugger request per chunk, got %u", atomic_load(&dbg_prepares));
    CHECK(atomic_load(&dbg_prepares_primer) == 0, "no primer thread without low_water");
    consistent();
    shutdown_pool();
}

// The launcher's configuration with Box64's allocation pattern (128 KB, then 2 MB
// chunks): the primer thread stays ahead, no allocation ever waits.
static void t_ahead(void) {
    wi_jit_set_log(keep_log);
    wi_jit_options o = { .reserve = 64 * MB, .prime_chunk = 4 * MB, .initial = 4 * MB, .low_water = 3 * MB, .rw_hint = WI_JIT_RW_HIGH };
    must_init(&o);
    wi_jit_status s = wi_jit_get_status();
    CHECK(s.primed == 4 * MB && s.reserve == 64 * MB, "init: primed %zu of %zu", s.primed, s.reserve);
    CHECK((uintptr_t)s.rx_base + s.reserve <= LIMIT, "rx above 64 GB");
    CHECK((uintptr_t)s.rw_base >= LIMIT, "rw alias at %p: the hint above 64 GB was not used", s.rw_base);
    wi_jit_block b[24];
    b[0] = take(128 * KB, PAGE, 0);
    CHECK(b[0].rx, "first: %s", wi_jit_error());
    for (uint32_t i = 1; i < 24; i++) {
        wi_jit_settle();
        s = wi_jit_get_status();
        CHECK(s.primed == s.reserve || s.primed - s.used >= o.low_water, "after settling, %zu KB of room is below the low-water mark", (s.primed - s.used) >> 10);
        b[i] = take(2 * MB, PAGE, i);
        CHECK(b[i].rx, "chunk %u: %s", i, wi_jit_error());
        CHECK((uint8_t *)b[i].rw - (uint8_t *)b[i].rx == (uint8_t *)b[0].rw - (uint8_t *)b[0].rx, "rw - rx is not constant");
    }
    for (uint32_t i = 0; i < 24; i++) verify(b[i], i);
    wi_jit_settle();
    s = wi_jit_get_status();
    CHECK(s.alloc_waits == 0 && s.grows_blocking == 0, "%u allocations waited, %u blocking grows", s.alloc_waits, s.grows_blocking);
    CHECK(s.grows >= 10 && atomic_load(&dbg_prepares_primer) == s.grows, "%u grows, %u of them on the primer thread", s.grows, atomic_load(&dbg_prepares_primer));
    CHECK(s.primed == 52 * MB, "46.1 MB used + 3 MB of room in 4 MB chunks is 52 MB, primed %zu MB", s.primed >> 20);
    CHECK(s.peak_used == s.used && s.used == 128 * KB + 23 * 2 * MB, "used %zu", s.used);
    CHECK(logged("init: 4096 KB prepared") && logged("grow #1 (ahead): +4096 KB"), "log lines missing");
    char line[512];
    wi_jit_status_line(line, sizeof(line));
    CHECK(strstr(line, "code cache 52.0 of 64 MB prepared") && strstr(line, "0 blocking"), "status line: %s", line);
    consistent();
    shutdown_pool();
}

// A request larger than everything prepared, and a burst faster than the debugger:
// the allocating threads wait, and get their memory.
static void t_dry(void) {
    atomic_store(&dbg_us_per_page, 20);
    wi_jit_options o = { .reserve = 64 * MB, .prime_chunk = 2 * MB, .initial = 2 * MB, .low_water = 1 * MB };
    must_init(&o);
    wi_jit_block big = take(12 * MB, PAGE, 100);
    CHECK(big.rx, "12 MB: %s", wi_jit_error());
    wi_jit_status s = wi_jit_get_status();
    CHECK(s.alloc_waits == 1 && s.grows_blocking >= 1 && s.alloc_wait_seconds > 0, "waits %u blocking %u", s.alloc_waits, s.grows_blocking);
    CHECK(s.primed >= 13 * MB && s.primed % (2 * MB) == 0, "primed %zu KB: whole chunks, with the low-water room", s.primed >> 10);
    wi_jit_block b[20];
    for (uint32_t i = 0; i < 20; i++) {
        b[i] = take(2 * MB, PAGE, i);
        CHECK(b[i].rx, "burst %u: %s", i, wi_jit_error());
    }
    verify(big, 100);
    for (uint32_t i = 0; i < 20; i++) verify(b[i], i);
    wi_jit_settle();
    s = wi_jit_get_status();
    CHECK(s.used == 52 * MB && s.primed >= 53 * MB, "used %zu primed %zu", s.used >> 20, s.primed >> 20);
    consistent();
    shutdown_pool();
}

// Many threads allocate, write, run and free while the pool grows under them.
typedef struct { int id; size_t fails; uint32_t seed; } worker;
static void *worker_main(void *arg) {
    worker *w = arg;
    enum { KEEP = 48 };
    wi_jit_block held[KEEP] = { { 0 } };
    uint32_t tags[KEEP] = { 0 };
    for (int i = 0; i < 2500; i++) {
        uint32_t r = rnd_r(&w->seed);
        int slot = (int)(r % KEEP);
        if (held[slot].rx) {
            verify(held[slot], tags[slot]);
            wi_jit_free(held[slot]);
            held[slot].rx = NULL;
        }
        size_t size = r % 16 == 0 ? 64 * KB + (rnd_r(&w->seed) % (192 * KB)) : 32 + rnd_r(&w->seed) % 6000;
        uint32_t tag = (uint32_t)(w->id * 5000 + i);
        held[slot] = take(size, r % 5 == 0 ? PAGE : 16, tag);
        tags[slot] = tag;
        if (!held[slot].rx) w->fails++;
    }
    for (int i = 0; i < KEEP; i++)
        if (held[i].rx) { verify(held[i], tags[i]); wi_jit_free(held[i]); }
    return NULL;
}
static void t_threads(void) {
    atomic_store(&dbg_us_per_page, 4);
    wi_jit_options o = { .reserve = 48 * MB, .prime_chunk = 1 * MB, .initial = 1 * MB, .low_water = 512 * KB, .reclaim_idle = true };
    must_init(&o);
    enum { T = 6 };
    pthread_t th[T];
    worker w[T];
    for (int i = 0; i < T; i++) {
        w[i] = (worker){ .id = i, .seed = (uint32_t)(i * 7919 + 1) };
        pthread_create(&th[i], NULL, worker_main, &w[i]);
    }
    for (int i = 0; i < 50; i++) { usleep(2000); consistent(); }
    size_t fails = 0;
    for (int i = 0; i < T; i++) { pthread_join(th[i], NULL); fails += w[i].fails; }
    wi_jit_settle();
    consistent();
    wi_jit_status s = wi_jit_get_status();
    CHECK(fails == 0, "%zu allocations failed: %s", fails, wi_jit_error());
    CHECK(s.used == 0 && wi_jit_test_free_nodes() == 1, "leak: used %zu, %zu free nodes", s.used, wi_jit_test_free_nodes());
    CHECK(s.grows >= 2 && s.primed > 2 * MB && s.primed < s.reserve, "grows %u, primed %zu KB", s.grows, s.primed >> 10);
    CHECK(s.peak_used <= s.primed, "peak %zu above primed %zu", s.peak_used, s.primed);
    printf("    (%u grows, %u blocking, %u waits, peak %zu KB, primed %zu KB)\n", s.grows, s.grows_blocking, s.alloc_waits, s.peak_used >> 10, s.primed >> 10);
    shutdown_pool();
}

// Freed blocks are used again before the pool grows; a request no hole can take grows it.
static void t_reuse(void) {
    wi_jit_options o = { .reserve = 32 * MB, .prime_chunk = 1 * MB, .initial = 2 * MB, .low_water = 512 * KB };
    must_init(&o);
    enum { N = 128 };
    wi_jit_block b[N];
    for (uint32_t i = 0; i < N; i++) { b[i] = take(64 * KB, PAGE, i); CHECK(b[i].rx, "alloc %u: %s", i, wi_jit_error()); }
    wi_jit_settle();
    wi_jit_status s0 = wi_jit_get_status();
    for (int i = 0; i < N; i++) wi_jit_free(b[i]);
    consistent();
    for (uint32_t i = 0; i < N; i++) { b[i] = take(64 * KB, PAGE, i + 500); CHECK(b[i].rx, "again %u: %s", i, wi_jit_error()); }
    wi_jit_settle();
    wi_jit_status s1 = wi_jit_get_status();
    CHECK(s1.primed == s0.primed && s1.grows == s0.grows, "freed space was not reused: primed %zu -> %zu KB", s0.primed >> 10, s1.primed >> 10);
    // holes: every other block
    for (int i = 0; i < N; i += 2) wi_jit_free(b[i]);
    consistent();
    CHECK(wi_jit_test_free_nodes() == N / 2 + 1, "%zu free nodes", wi_jit_test_free_nodes());
    void *lowest = b[0].rx;
    for (uint32_t i = 0; i < N; i += 2) { b[i] = take(64 * KB, PAGE, i + 900); CHECK(b[i].rx, "hole %u: %s", i, wi_jit_error()); }
    CHECK(b[0].rx == lowest, "first fit should start with the lowest hole");
    wi_jit_settle();
    wi_jit_status s2 = wi_jit_get_status();
    CHECK(s2.primed == s0.primed, "holes were not reused: primed %zu -> %zu KB", s0.primed >> 10, s2.primed >> 10);
    for (int i = 0; i < N; i += 2) wi_jit_free(b[i]);
    wi_jit_block big = take(1 * MB, PAGE, 77);   // 64 KB holes can't take it
    CHECK(big.rx && (uint8_t *)big.rx >= (uint8_t *)b[N - 1].rx + 64 * KB, "1 MB block must go behind the last block");
    wi_jit_settle();
    s2 = wi_jit_get_status();
    // 4 MB of holes are free: no reason to prime ahead, although the room at the end is gone
    CHECK(s2.primed == s0.primed && s2.grows == s0.grows, "primed ahead although %zu KB are free", (s2.primed - s2.used) >> 10);
    wi_jit_block big2 = take(1 * MB, PAGE, 78);  // ... but a block that needs the room gets it
    CHECK(big2.rx, "second 1 MB block: %s", wi_jit_error());
    s2 = wi_jit_get_status();
    CHECK(s2.primed > s0.primed && s2.grows_blocking == s0.grows_blocking + 1, "the pool should have grown for the second 1 MB block");
    for (uint32_t i = 1; i < N; i += 2) verify(b[i], i + 500);
    verify(big, 77);
    verify(big2, 78);
    consistent();
    shutdown_pool();
}

// The configured maximum is a hard ceiling; a range that is not a whole number of chunks.
static void t_exhaust(void) {
    wi_jit_set_log(keep_log);
    wi_jit_options o = { .reserve = 8 * MB + 3 * PAGE, .prime_chunk = 3 * MB, .initial = 1 * MB, .low_water = 1 * MB };
    must_init(&o);
    wi_jit_block b[16];
    int n = 0;
    for (;; n++) {
        b[n] = take(1 * MB, PAGE, (uint32_t)n);
        if (!b[n].rx) break;
        CHECK(n < 8, "more than the range was handed out");
    }
    CHECK(n == 8 && strstr(wi_jit_error(), "code cache full (8 MB at most"), "%d blocks, then: %s", n, wi_jit_error());
    wi_jit_settle();
    wi_jit_status s = wi_jit_get_status();
    CHECK(s.primed == s.reserve && s.reserve == 8 * MB + 3 * PAGE, "primed %zu of %zu", s.primed, s.reserve);
    CHECK(atomic_load(&dbg_pages) == s.reserve / PAGE, "%llu pages prepared for a range of %zu", atomic_load(&dbg_pages), s.reserve / PAGE);
    wi_jit_block last = take(3 * PAGE, PAGE, 50);
    CHECK(last.rx && !wi_jit_alloc(16, 16).rx, "the last 3 pages, then nothing");
    CHECK(logged("code cache full"), "exhaustion is logged once");
    wi_jit_free(b[3]);
    b[3] = take(1 * MB, PAGE, 33);
    CHECK(b[3].rx, "a freed block is usable at the ceiling: %s", wi_jit_error());
    for (uint32_t i = 0; i < 8; i++) verify(b[i], i == 3 ? 33 : i);
    unsigned prepares = atomic_load(&dbg_prepares);
    CHECK(!wi_jit_alloc(2 * MB, PAGE).rx && atomic_load(&dbg_prepares) == prepares, "a full pool must not ask the debugger");
    consistent();
    shutdown_pool();
}

// After wi_jit_detach(false): what is prepared keeps working, nothing more is prepared,
// and nothing traps (the fake debugger dies on a trap after detach).
static void t_detach(void) {
    wi_jit_set_log(keep_log);
    wi_jit_options o = { .reserve = 8 * MB, .prime_chunk = 1 * MB, .initial = 1 * MB, .low_water = 256 * KB };
    must_init(&o);
    wi_jit_block keep = take(64, 16, 77);
    wi_jit_settle();
    size_t primed = wi_jit_get_status().primed;
    CHECK(wi_jit_detach(false), "detach: %s", wi_jit_error());
    CHECK(wi_jit_detach(true), "a second detach is a no-op");
    wi_jit_status s = wi_jit_get_status();
    CHECK(s.detached && !s.traced && s.primed == primed && atomic_load(&dbg_detaches) == 1, "status after detach");
    verify(keep, 77);
    put_ret(keep.rw, 78);
    wi_jit_flush(keep.rx, 8);
    CHECK(call(keep.rx) == 78, "rewrite after detach");
    wi_jit_block nb = take(256 * KB, PAGE, 79);
    CHECK(nb.rx, "prepared room must stay usable after detach: %s", wi_jit_error());
    verify(nb, 79);
    wi_jit_block more = wi_jit_alloc(2 * MB, PAGE);
    CHECK(!more.rx && strstr(wi_jit_error(), "before detaching"), "growth after detach: %s", wi_jit_error());
    int count = 0;
    while (wi_jit_alloc(64 * KB, PAGE).rx) count++;
    wi_jit_settle();   // the primer thread must not try either
    s = wi_jit_get_status();
    CHECK(s.primed == primed && s.used <= primed && s.grow_failures == 0, "the pool grew after detach (%zu -> %zu)", primed, s.primed);
    CHECK(logged("code cache exhausted (only 1 MB was prepared before detaching)"), "refusal is logged once");
    void *fresh = mmap(NULL, PAGE, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
    CHECK(!wi_jit_make_executable_at(fresh, PAGE) && strstr(wi_jit_error(), "finalized"), "make_executable_at after detach: %s", wi_jit_error());
    CHECK(!wi_jit_set_prime_mode("pair"), "prime mode after detach");
    consistent();
    shutdown_pool();
    CHECK(wi_jit_init(1 * MB) && strstr(wi_jit_error(), "finalized"), "init after detach must fail");
    (void)count;
}

// wi_jit_detach(true) prepares all the rest first. And a detach that arrives while the
// primer thread is in the middle of a chunk waits for it.
static void t_detach_rest(void) {
    atomic_store(&dbg_us_per_page, 200);
    wi_jit_options o = { .reserve = 6 * MB, .prime_chunk = 1 * MB, .initial = 1 * MB, .low_water = 512 * KB };
    must_init(&o);
    wi_jit_block a = take(768 * KB, PAGE, 1);   // makes the primer start a chunk (64 pages x 200 us)
    CHECK(a.rx, "%s", wi_jit_error());
    usleep(1000);
    CHECK(wi_jit_detach(true), "detach(prime_rest): %s", wi_jit_error());
    wi_jit_status s = wi_jit_get_status();
    CHECK(s.primed == s.reserve && s.detached, "all of the range must be prepared: %zu of %zu", s.primed, s.reserve);
    CHECK(atomic_load(&dbg_pages) == s.reserve / PAGE, "pages prepared: %llu", atomic_load(&dbg_pages));
    wi_jit_block rest = take(5 * MB, PAGE, 2);
    CHECK(rest.rx, "the whole range is usable after detach(true): %s", wi_jit_error());
    verify(a, 1);
    verify(rest, 2);
    consistent();
    shutdown_pool();
}

// The debugger goes away without being asked (lldb crashed), comes back; a prepare
// request that is answered with an error.
static void t_lost(void) {
    wi_jit_options o = { .reserve = 16 * MB, .prime_chunk = 1 * MB, .initial = 1 * MB, .low_water = 512 * KB };
    must_init(&o);
    atomic_store(&dbg_attached, false);
    wi_jit_block a = take(600 * KB, PAGE, 1);   // fits; the primer becomes due and must not trap
    CHECK(a.rx, "prepared memory must stay usable: %s", wi_jit_error());
    wi_jit_settle();
    wi_jit_block b = wi_jit_alloc(1 * MB, PAGE);
    CHECK(!b.rx && strstr(wi_jit_error(), "no longer attached"), "growth without a debugger: %s", wi_jit_error());
    wi_jit_status s = wi_jit_get_status();
    CHECK(s.primed == 1 * MB && s.grow_failures >= 2, "primed %zu, %u failures", s.primed, s.grow_failures);
    atomic_store(&dbg_attached, true);
    b = take(1 * MB, PAGE, 2);
    CHECK(b.rx, "after the debugger is back: %s", wi_jit_error());
    wi_jit_settle();
    s = wi_jit_get_status();
    CHECK(s.primed - s.used >= o.low_water, "the primer thread did not resume (room %zu KB)", (s.primed - s.used) >> 10);
    // the debugger answers a prepare with 0 (e.g. a write failed)
    atomic_store(&dbg_fail_prepares, 1);
    wi_jit_block c = wi_jit_alloc(4 * MB, PAGE);
    CHECK(!c.rx && strstr(wi_jit_error(), "didn't prepare"), "failed prepare: %s", wi_jit_error());
    c = take(4 * MB, PAGE, 3);
    CHECK(c.rx, "retry after a failed prepare: %s", wi_jit_error());
    verify(a, 1); verify(b, 2); verify(c, 3);
    // no debugger at all
    shutdown_pool();
    atomic_store(&dbg_cs, false);
    CHECK(wi_jit_init(1 * MB) && strstr(wi_jit_error(), "No debugger attached"), "init without a debugger: %s", wi_jit_error());
    consistent();
}

// reclaim_idle: whole pages of freed blocks are marked reusable and taken back on reuse.
static void t_reclaim(void) {
    wi_jit_options o = { .reserve = 16 * MB, .prime_chunk = 2 * MB, .initial = 2 * MB, .low_water = 1 * MB, .reclaim_idle = true };
    must_init(&o);
    wi_jit_block a = take(4 * MB, PAGE, 1), b = take(100, 16, 2), c = take(3 * PAGE - 200, 16, 3), d = take(64, 16, 4);
    CHECK(a.rx && b.rx && c.rx && d.rx, "%s", wi_jit_error());
    memset(a.rw, 0xd4, a.size);
    wi_jit_free(a);
    consistent();
    CHECK(wi_jit_get_status().reusable == 4 * MB, "reusable after freeing 4 MB: %zu KB", wi_jit_get_status().reusable >> 10);
    wi_jit_free(c);   // shares its first page with b and its last with d: only the page between is whole
    consistent();
    CHECK(wi_jit_get_status().reusable == 4 * MB + PAGE, "reusable: %zu KB", wi_jit_get_status().reusable >> 10);
    wi_jit_free(b);   // now c's first page is free as a whole
    consistent();
    CHECK(wi_jit_get_status().reusable == 4 * MB + 2 * PAGE, "reusable: %zu KB", wi_jit_get_status().reusable >> 10);
    a = take(4 * MB, PAGE, 5);
    CHECK(a.rx && wi_jit_get_status().reusable == 2 * PAGE, "reuse: %zu KB still marked", wi_jit_get_status().reusable >> 10);
    for (size_t off = 0; off < a.size; off += PAGE) put_ret((uint8_t *)a.rw + off, (uint32_t)(off / PAGE));
    wi_jit_flush(a.rx, a.size);
    for (size_t off = 0; off < a.size; off += PAGE)
        CHECK(call((uint8_t *)a.rx + off) == (int)(off / PAGE), "reused page %zu does not run", off / PAGE);
    verify(d, 4);
    uint32_t r = 5;
    wi_jit_block h[200] = { { 0 } };
    for (int i = 0; i < 4000; i++) {
        int k = (int)(rnd_r(&r) % 200);
        if (h[k].rx) { wi_jit_free(h[k]); h[k].rx = NULL; }
        else h[k] = take(rnd_r(&r) % 3 ? 16 + rnd_r(&r) % 40000 : PAGE * (1 + rnd_r(&r) % 6), rnd_r(&r) % 2 ? 16 : PAGE, (uint32_t)i);
        if (i % 97 == 0) consistent();
    }
    consistent();
    shutdown_pool();
}

// ntdll primes images (wi_jit_make_executable_at) while Box64 fills the code cache:
// requests from both sides, never two at once.
static void *fixed_main(void *arg) {
    (void)arg;
    for (uint32_t i = 0; i < 60; i++) {
        size_t len = (1 + i % 5) * PAGE;
        uint8_t *p = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        CHECK(p != MAP_FAILED && (uintptr_t)p + len <= LIMIT, "mmap for an image: %p", (void *)p);
        if (i % 2) put_ret(p + 0x100, i);   // contents written before it becomes executable
        uint8_t *rw = wi_jit_make_executable_at(p, len);
        CHECK(rw, "make_executable_at: %s", wi_jit_error());
        if (i % 2) CHECK(call(p + 0x100) == (int)i, "contents lost");
        put_ret(rw + len - 16, i + 1000);
        wi_jit_flush(p, len);
        CHECK(call(p + len - 16) == (int)(i + 1000), "code written through the alias does not run");
        CHECK(wi_jit_rx_to_rw(p + 8) == rw + 8, "translation of a fixed range");
        CHECK(wi_jit_release_alias(p), "release_alias");
        munmap(p, len);
    }
    return NULL;
}
static void t_fixed_and_pool(void) {
    atomic_store(&dbg_us_per_page, 30);
    atomic_store(&dbg_allow_again, true);   // munmap'ed image addresses come back
    wi_jit_options o = { .reserve = 64 * MB, .prime_chunk = 1 * MB, .initial = 1 * MB, .low_water = 512 * KB };
    must_init(&o);
    pthread_t th[2];
    for (int i = 0; i < 2; i++) pthread_create(&th[i], NULL, fixed_main, NULL);
    wi_jit_block b[40];
    for (uint32_t i = 0; i < 40; i++) { b[i] = take(1 * MB, PAGE, i); CHECK(b[i].rx, "alloc %u: %s", i, wi_jit_error()); }
    for (int i = 0; i < 2; i++) pthread_join(th[i], NULL);
    for (uint32_t i = 0; i < 40; i++) verify(b[i], i);
    wi_jit_settle();
    wi_jit_status s = wi_jit_get_status();
    CHECK(s.fixed_bytes == 2 * 12 * 15 * PAGE && s.fixed_seconds > 0, "fixed bytes %zu", s.fixed_bytes);
    CHECK(s.prime_seconds >= s.fixed_seconds, "debugger time");
    consistent();
    shutdown_pool();
}

// Address space: a range that can't fit below 64 GB is cut down instead of failing; a
// base hint above 64 GB is not used.
static void t_range(void) {
    wi_jit_set_log(keep_log);
    wi_jit_options o = { .reserve = (size_t)96 << 30, .prime_chunk = 1 * MB, .initial = 1 * MB, .low_water = 512 * KB,
                         .base_hint = (void *)0x2000000000ull };
    must_init(&o);
    wi_jit_status s = wi_jit_get_status();
    CHECK(s.reserve < o.reserve && s.reserve >= 1 * MB && (uintptr_t)s.rx_base + s.reserve <= LIMIT, "range %zu MB at %p", s.reserve >> 20, s.rx_base);
    CHECK(logged("MB of address space for code are free below 64 GB"), "the cut is logged");
    wi_jit_block b = take(3 * MB, PAGE, 1);
    CHECK(b.rx, "%s", wi_jit_error());
    verify(b, 1);
    shutdown_pool();
    // a fixed pool is all or nothing
    CHECK(wi_jit_init((size_t)96 << 30) && wi_jit_error()[0], "a 96 GB fixed pool can't be below 64 GB");
    // initial larger than the range, odd sizes
    wi_jit_options small = { .reserve = 100 * KB, .prime_chunk = 5 * KB, .initial = 1 * MB, .low_water = 1 * MB };
    must_init(&small);
    s = wi_jit_get_status();
    CHECK(s.reserve == 7 * PAGE && s.primed == 7 * PAGE && s.low_water == 0, "tiny pool: range %zu primed %zu", s.reserve, s.primed);
    shutdown_pool();
}

// Pools come and go (the diagnostics JIT test, then Wine's pool) while the primer works.
static void t_cycles(void) {
    atomic_store(&dbg_us_per_page, 10);
    for (uint32_t i = 0; i < 40; i++) {
        wi_jit_options o = { .reserve = 8 * MB, .prime_chunk = 1 * MB, .initial = 1 * MB, .low_water = 768 * KB };
        must_init(&o);
        wi_jit_block b = take(512 * KB + (i % 3) * 256 * KB, PAGE, i);
        CHECK(b.rx, "cycle %u: %s", i, wi_jit_error());
        if (i % 2) usleep(300 * (i % 5));
        if (i % 4 == 0) wi_jit_settle();
        verify(b, i);
        shutdown_pool();
        CHECK(!wi_jit_is_initialized() && !wi_jit_alloc(16, 16).rx, "pool still there after shutdown");
    }
    char line[300];
    wi_jit_status_line(line, sizeof(line));
    CHECK(strstr(line, "no code cache"), "status line without a pool: %s", line);
}

// Prime modes are a matter between the app and WiniOS's lldb server.
static void t_modes(void) {
    CHECK(wi_jit_set_prime_mode("pair") && atomic_load(&dbg_mode) == 2, "pair: %s", wi_jit_error());
    CHECK(wi_jit_set_prime_mode("pair-raw") && atomic_load(&dbg_mode) == 4, "pair-raw: %s", wi_jit_error());
    CHECK(!wi_jit_set_prime_mode("fast") && strstr(wi_jit_error(), "unknown prime mode"), "unknown mode: %s", wi_jit_error());
    wi_jit_set_log(keep_log);
    CHECK(!wi_jit_init(1 * MB), "%s", wi_jit_error());
    CHECK(logged("prime mode pair-raw") && logged("lldb server"), "init line names the mode");
    shutdown_pool();
}
static void t_stikdebug(void) {
    atomic_store(&dbg_server, 1);
    CHECK(!wi_jit_set_prime_mode("pair") && strstr(wi_jit_error(), "not WiniOS's lldb server"), "stock StikDebug: %s", wi_jit_error());
    wi_jit_options o = { .reserve = 16 * MB, .prime_chunk = 1 * MB, .initial = 1 * MB, .low_water = 512 * KB };
    must_init(&o);
    CHECK(!wi_jit_get_status().server_extensions, "server detection");
    wi_jit_block b = take(5 * MB, PAGE, 9);
    CHECK(b.rx, "%s", wi_jit_error());
    verify(b, 9);
    shutdown_pool();
}

// "Prepare N MB, then detach" (docs/m5/jit-detach.md), as the launcher does it.
static void make_pool(size_t reserve, size_t pool, bool reclaim) {
    wi_jit_set_log(keep_log);
    wi_jit_options o = { .reserve = reserve, .prime_chunk = 4 * MB, .initial = 16 * MB, .rw_hint = WI_JIT_RW_HIGH, .reclaim_idle = reclaim };
    must_init(&o);
    CHECK(wi_jit_prepare_pool(pool), "prepare_pool: %s", wi_jit_error());
    CHECK(wi_jit_detach(false), "detach: %s", wi_jit_error());
    wi_jit_status s = wi_jit_get_status();
    CHECK(s.primed == pool && s.detached && s.debugger_left && s.reserve == reserve, "pool: prepared %zu MB of %zu", s.primed >> 20, s.reserve >> 20);
    consistent();
}

// Several Windows processes (slots) with Box64's pattern: 128 KB, then 2 MB at a time, several
// threads each. A process that ends gives all its blocks back at once (ntdll's teardown).
typedef struct { pthread_mutex_t lock; wi_jit_block b[64]; uint32_t tag[64]; int n, id; atomic_int refused; } slot_t;
static void *slot_thread(void *arg) {
    slot_t *s = arg;
    for (int i = 0; i < 12; i++) {
        uint32_t tag = (uint32_t)(s->id * 1000 + i * 2);
        wi_jit_block b = take(i ? 2 * MB : 128 * KB, PAGE, tag);
        if (!b.rx) { atomic_fetch_add(&s->refused, 1); usleep(200); continue; }
        pthread_mutex_lock(&s->lock);
        s->b[s->n] = b;
        s->tag[s->n++] = tag;
        pthread_mutex_unlock(&s->lock);
        usleep(100);
        verify(b, tag);
    }
    return NULL;
}
static void *slot_main(void *arg) {
    slot_t *s = arg;
    for (int life = 0; life < 6; life++) {
        pthread_t th[3];
        s->n = 0;
        for (int i = 0; i < 3; i++) pthread_create(&th[i], NULL, slot_thread, s);
        for (int i = 0; i < 3; i++) pthread_join(th[i], NULL);
        for (int i = 0; i < s->n; i++) { verify(s->b[i], s->tag[i]); wi_jit_free(s->b[i]); }
    }
    return NULL;
}
static void run_slots(int count, int *refused) {
    static slot_t slots[6];
    pthread_t th[6];
    for (int i = 0; i < count; i++) {
        slots[i].id = i + 1;
        atomic_store(&slots[i].refused, 0);
        pthread_mutex_init(&slots[i].lock, NULL);
        pthread_create(&th[i], NULL, slot_main, &slots[i]);
    }
    for (int i = 0; i < 30; i++) { usleep(1000); consistent(); }
    *refused = 0;
    for (int i = 0; i < count; i++) { pthread_join(th[i], NULL); *refused += atomic_load(&slots[i].refused); }
    consistent();
    wi_jit_status s = wi_jit_get_status();
    CHECK(s.used == 0 && wi_jit_test_free_nodes() == 1, "a slot left memory behind: %zu KB, %zu free nodes", s.used >> 10, wi_jit_test_free_nodes());
    CHECK(s.grows == 0 && s.grow_failures == 0, "%u grows, %u failed: nobody is there to ask", s.grows, s.grow_failures);
}
static void t_pool_slots(void) {
    int refused;
    make_pool(640 * MB, 448 * MB, false);           // 6 slots x 3 threads x 22 MB = 407 MB at most
    CHECK(atomic_load(&dbg_prepares) == 8, "16 MB, then steps of 64: %u requests", atomic_load(&dbg_prepares));
    CHECK(logged("pool: 448 MB prepared (+432 MB in"), "the pool's log line");
    run_slots(6, &refused);
    wi_jit_status s = wi_jit_get_status();
    CHECK(refused == 0 && s.refused == 0, "%d requests refused although there was room", refused);
    CHECK(atomic_load(&dbg_detaches) == 1, "detaches");
    printf("    (6 slots, peak %zu of %zu MB)\n", s.peak_used >> 20, s.primed >> 20);
    shutdown_pool();
}
static void t_pool_short(void) {
    int refused;
    make_pool(640 * MB, 64 * MB, true);
    run_slots(6, &refused);
    wi_jit_status s = wi_jit_get_status();
    CHECK(refused > 0 && s.refused == (unsigned)refused && s.refused_bytes >= (size_t)refused * 128 * KB, "%d refused, %u counted", refused, s.refused);
    CHECK(s.primed == 64 * MB && s.peak_used <= s.primed, "prepared %zu, peak %zu", s.primed, s.peak_used);
    CHECK(logged("code cache exhausted (only 64 MB was prepared before detaching): ") && logged("is interpreted"), "exhaustion is logged");
    CHECK(atomic_load(&g_log_n) < 20, "%d log lines for %d refusals", atomic_load(&g_log_n), refused);
    char line[640];
    wi_jit_status_line(line, sizeof(line));
    CHECK(strstr(line, "; detached, ") && strstr(line, " refused"), "status line: %s", line);
    // all of it can be had again, in one piece
    wi_jit_block all = take(64 * MB, PAGE, 9);
    CHECK(all.rx, "the whole pool after the slots ended: %s", wi_jit_error());
    verify(all, 9);
    printf("    (%d of 1296 requests refused, %d log lines)\n", refused, atomic_load(&g_log_n));
    shutdown_pool();
}

// The next program of the same app run: the pool as it is, or more after JIT was enabled again.
static void t_pool_again(void) {
    make_pool(64 * MB, 20 * MB, false);
    wi_jit_block a = take(18 * MB, PAGE, 1);
    CHECK(!wi_jit_alloc(4 * MB, PAGE).rx, "4 MB can't fit");
    CHECK(!wi_jit_prepare_pool(40 * MB) && strstr(wi_jit_error(), "finalized"), "prepare after detach: %s", wi_jit_error());
    CHECK(!wi_jit_reattach() && wi_jit_get_status().detached, "no debugger to go back to");
    atomic_store(&dbg_attached, true);
    atomic_store(&dbg_server, 1);                   // another one: StikDebug this time
    CHECK(!wi_jit_alloc(4 * MB, PAGE).rx, "a debugger that nobody announced must not be asked");
    CHECK(wi_jit_reattach(), "reattach: %s", wi_jit_error());
    CHECK(wi_jit_prepare_pool(40 * MB), "more: %s", wi_jit_error());
    CHECK(!wi_jit_get_status().server_extensions && atomic_load(&dbg_pings) == 2, "the new debugger is asked what it is");
    CHECK(!wi_jit_prepare_pool(100 * MB) && strstr(wi_jit_error(), "address space"), "beyond the range: %s", wi_jit_error());
    CHECK(wi_jit_get_status().primed == 64 * MB, "the range is used up to its end");
    CHECK(wi_jit_detach(false) && atomic_load(&dbg_detaches) == 2, "second detach");
    wi_jit_block b = take(40 * MB, PAGE, 3);
    CHECK(b.rx, "%s", wi_jit_error());
    verify(a, 1);
    verify(b, 3);
    consistent();
    shutdown_pool();
}

// The debugger takes its time to leave, never leaves, or dies while it prepares.
static void t_pool_leave(void) {
    atomic_store(&dbg_leave_us, 100000);
    make_pool(32 * MB, 16 * MB, false);
    wi_jit_status s = wi_jit_get_status();
    CHECK(s.detach_seconds >= 0.09 && s.detach_seconds < 1.5, "waited %.3f s", s.detach_seconds);
    shutdown_pool();
    atomic_store(&dbg_attached, true);
    CHECK(wi_jit_reattach(), "%s", wi_jit_error());
    atomic_store(&dbg_leave_us, UINT_MAX);
    wi_jit_options o = { .reserve = 32 * MB, .prime_chunk = 1 * MB, .initial = 2 * MB };
    must_init(&o);
    CHECK(wi_jit_detach(false), "%s", wi_jit_error());
    s = wi_jit_get_status();
    CHECK(s.detached && s.traced && !s.debugger_left && logged("still attached"), "a debugger that does not leave is reported");
    unsigned prepares = atomic_load(&dbg_prepares);
    CHECK(!wi_jit_alloc(4 * MB, PAGE).rx && !wi_jit_reattach() && atomic_load(&dbg_prepares) == prepares, "and never asked again");
    CHECK(take(1 * MB, PAGE, 5).rx, "%s", wi_jit_error());
    shutdown_pool();
    atomic_store(&dbg_attached, false);
    CHECK(!wi_jit_reattach(), "gone at last");
    atomic_store(&dbg_attached, true);
    CHECK(wi_jit_reattach(), "%s", wi_jit_error());
    must_init(&(wi_jit_options){ .reserve = 256 * MB, .prime_chunk = 1 * MB, .initial = 2 * MB });
    CHECK(wi_jit_prepare_pool(66 * MB), "%s", wi_jit_error());
    atomic_store(&dbg_fail_prepares, 1);
    CHECK(!wi_jit_prepare_pool(200 * MB) && strstr(wi_jit_error(), "didn't prepare"), "failed step: %s", wi_jit_error());
    CHECK(wi_jit_get_status().primed == 66 * MB && take(60 * MB, PAGE, 6).rx, "what was prepared before stays usable");
    consistent();
    shutdown_pool();
}

// reclaim_idle: the unused part of the pool is marked too, and comes back page by page.
static void t_pool_reclaim(void) {
    make_pool(64 * MB, 32 * MB, true);
    CHECK(wi_jit_get_status().reusable == 32 * MB, "%zu KB marked", wi_jit_get_status().reusable >> 10);
    wi_jit_block a = take(2 * MB, PAGE, 1);
    CHECK(wi_jit_get_status().reusable == 30 * MB, "%zu KB marked", wi_jit_get_status().reusable >> 10);
    verify(a, 1);
    wi_jit_free(a);
    consistent();
    CHECK(wi_jit_get_status().reusable == 32 * MB, "%zu KB marked", wi_jit_get_status().reusable >> 10);
    shutdown_pool();
}

static const struct { const char *name; void (*run)(void); const char *what; } TESTS[] = {
    { "fixed", t_fixed, "fixed pool: one prepare, 3000 blocks, free/realloc, errors" },
    { "lazy", t_lazy, "prime_chunk only: chunks prepared by the allocating thread" },
    { "ahead", t_ahead, "Box64 pattern: the primer thread stays ahead, nobody waits" },
    { "dry", t_dry, "requests beyond what is prepared wait and are served" },
    { "threads", t_threads, "6 threads allocate/run/free while the pool grows" },
    { "reuse", t_reuse, "freed blocks and holes are used before the pool grows" },
    { "exhaust", t_exhaust, "the maximum is a hard ceiling" },
    { "detach", t_detach, "after detach: no growth, no trap, prepared room still works" },
    { "detach-rest", t_detach_rest, "detach(prime_rest) during a grow in flight" },
    { "lost", t_lost, "debugger lost and back, failed prepare, no debugger" },
    { "reclaim", t_reclaim, "MADV_FREE_REUSABLE bookkeeping of freed pages" },
    { "fixed+pool", t_fixed_and_pool, "make_executable_at from 2 threads while the pool grows" },
    { "range", t_range, "address range cut to what is free below 64 GB" },
    { "cycles", t_cycles, "40 init/shutdown cycles with the primer running" },
    { "modes", t_modes, "prime mode command" },
    { "stikdebug", t_stikdebug, "stock StikDebug: no extensions" },
    { "pool-slots", t_pool_slots, "prepare and detach: 6 slots of 3 threads share the pool, 6 lives each" },
    { "pool-short", t_pool_short, "the same with too little: refused, counted, reused, never a trap" },
    { "pool-again", t_pool_again, "a later program: same pool, or more with a new debugger" },
    { "pool-leave", t_pool_leave, "the debugger leaves late, never, or fails half way" },
    { "pool-reclaim", t_pool_reclaim, "unused pool pages marked reusable" },
};

extern char **environ;

int main(int argc, char **argv) {
    size_t n = sizeof(TESTS) / sizeof(*TESTS);
    if (argc > 1) {
        dbg_prepared = calloc(LIMIT / PAGE, 1);
        for (size_t i = 0; i < n; i++)
            if (!strcmp(argv[1], TESTS[i].name)) { TESTS[i].run(); return 0; }
        fprintf(stderr, "unknown test %s\n", argv[1]);
        return 2;
    }
    int failed = 0;
    for (size_t i = 0; i < n; i++) {
        printf("  %-12s %s\n", TESTS[i].name, TESTS[i].what);
        fflush(stdout);
        char *args[] = { argv[0], (char *)TESTS[i].name, NULL };
        pid_t pid;
        int status = 0;
        if (posix_spawn(&pid, argv[0], NULL, NULL, args, environ) != 0) { perror("posix_spawn"); return 2; }
        waitpid(pid, &status, 0);
        if (!WIFEXITED(status) || WEXITSTATUS(status)) {
            printf("    FAILED (%s %d)\n", WIFSIGNALED(status) ? "signal" : "exit", WIFSIGNALED(status) ? WTERMSIG(status) : WEXITSTATUS(status));
            failed++;
        }
    }
    if (failed) printf("%d of %zu tests FAILED\n", failed, n);
    else printf("all %zu tests passed\n", n);
    return failed != 0;
}
