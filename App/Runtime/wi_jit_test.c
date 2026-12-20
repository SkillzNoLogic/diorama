// Device tests for the wi_jit API (launch arg -spike=jitapi | jitapi-grow | jitapi-lazy |
// prime-bench | prime-modes).
// Each step logs before it runs, so a crash leaves the failing step last in the log.
#include "wi_jit.h"
#include "spikes.h"
#include "winios_runtime.h"

#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/time.h>
#include <mach/mach.h>
#include <mach/vm_map.h>

static void L(const char *fmt, ...) {
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    wi_spike_log_line(msg);
}

static double now_s(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (double)tv.tv_sec + tv.tv_usec / 1e6;
}

static uint32_t movz_w0(uint32_t v) { return 0x52800000 | ((v & 0xffff) << 5); }
#define RET 0xd65f03c0u

static void put_ret(void *rw, uint32_t v) {
    uint32_t code[2] = { movz_w0(v), RET };
    memcpy(rw, code, sizeof(code));
}
static int call(void *rx) { return ((int (*)(void))rx)(); }

static void log_status(const char *when) {
    wi_jit_status s = wi_jit_get_status();
    char line[512];
    L("status %s: cs_debugged=%d traced=%d winios_server=%d init=%d detached=%d reserve=%zuMB primed=%zuMB used=%zuKB prime=%.2fs",
      when, s.cs_debugged, s.traced, s.server_extensions, s.initialized, s.detached,
      s.reserve >> 20, s.primed >> 20, s.used >> 10, s.prime_seconds);
    wi_jit_status_line(line, sizeof(line));
    L("status %s: %s", when, line);
}

static void pool_log(const char *line) { L("jit: %s", line); }

// ---------------------------------------------------------------- blocks

static uint32_t rng_state = 12345;
static uint32_t rnd(void) { rng_state = rng_state * 1103515245 + 12345; return rng_state >> 8; }

static bool test_blocks(void) {
    enum { N = 20000 };
    static const size_t aligns[] = { 16, 64, 256, 4096 };
    wi_jit_block *b = calloc(N, sizeof(*b));
    double t = now_s();
    for (int i = 0; i < N; i++) {
        b[i] = wi_jit_alloc(16 + rnd() % 2048, aligns[rnd() % 4]);
        if (!b[i].rx) { L("blocks: alloc %d failed: %s", i, wi_jit_error()); return false; }
        put_ret(b[i].rw, (uint32_t)i);
        wi_jit_flush(b[i].rx, 8);
    }
    double ta = now_s() - t;
    t = now_s();
    for (int i = 0; i < N; i++) {
        int v = call(b[i].rx);
        if (v != (i & 0xffff)) { L("blocks: block %d returned %d (overlap or stale)", i, v); return false; }
        if (wi_jit_rx_to_rw(b[i].rx) != b[i].rw || wi_jit_rw_to_rx(b[i].rw) != b[i].rx) {
            L("blocks: address translation wrong for block %d", i); return false;
        }
    }
    L("RESULT blocks: %d allocs+writes %.3f s, %d calls+checks %.3f s, used %zu KB",
      N, ta, N, now_s() - t, wi_jit_get_status().used >> 10);
    for (int i = 0; i < N; i += 2) { wi_jit_free(b[i]); b[i].rx = NULL; }
    for (int i = 0; i < N; i += 2) {
        b[i] = wi_jit_alloc(16 + rnd() % 2048, aligns[rnd() % 4]);
        if (!b[i].rx) { L("blocks: realloc %d failed: %s", i, wi_jit_error()); return false; }
        put_ret(b[i].rw, (uint32_t)(i + 7));
        wi_jit_flush(b[i].rx, 8);
    }
    for (int i = 0; i < N; i++) {
        int want = (i % 2 ? i : i + 7) & 0xffff;
        if (call(b[i].rx) != want) { L("blocks: after free/realloc block %d wrong", i); return false; }
    }
    L("RESULT blocks: freed half, reallocated, all %d verified, used %zu KB", N, wi_jit_get_status().used >> 10);
    for (int i = 0; i < N; i++) wi_jit_free(b[i]);
    L("blocks: all freed, used %zu KB (0 = no leak)", wi_jit_get_status().used >> 10);
    free(b);
    return true;
}

static void *thread_body(void *arg) {
    intptr_t id = (intptr_t)arg, bad = 0;
    for (int i = 0; i < 5000; i++) {
        wi_jit_block b = wi_jit_alloc(64 + (size_t)(i % 7) * 100, 16);
        if (!b.rx) { bad++; continue; }
        uint32_t v = (uint32_t)(id * 10000 + i) & 0xffff;
        put_ret(b.rw, v);
        wi_jit_flush(b.rx, 8);
        if (call(b.rx) != (int)v) bad++;
        if (i % 3) wi_jit_free(b);
    }
    return (void *)bad;
}

static void test_threads(void) {
    pthread_t th[4];
    double t = now_s();
    for (intptr_t i = 0; i < 4; i++) pthread_create(&th[i], NULL, thread_body, (void *)i);
    intptr_t bad = 0;
    for (int i = 0; i < 4; i++) { void *r; pthread_join(th[i], &r); bad += (intptr_t)r; }
    L("RESULT threads: 4 x 5000 alloc/write/call/free, %ld failures, %.3f s", (long)bad, now_s() - t);
}

static void test_rewrite(void) {
    wi_jit_block b = wi_jit_alloc(64, 16);
    if (!b.rx) return;
    double t = now_s();
    for (uint32_t i = 0; i < 100000; i++) {
        put_ret(b.rw, i);
        wi_jit_flush(b.rx, 8);
        if (call(b.rx) != (int)(i & 0xffff)) { L("rewrite: stale at %u", i); return; }
    }
    double dt = now_s() - t;
    L("RESULT rewrite: 100000 write+flush+call %.3f s (%.2f us each)", dt, dt / 1e5 * 1e6);
    wi_jit_free(b);
}

// ---------------------------------------------------------------- fixed address

static void test_fixed(uintptr_t base, size_t len, bool verbose) {
    void *want = (void *)base;
    uint8_t *p = mmap(want, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    L("fixed: mmap %zu KB hint %p -> %p%s", len >> 10, want, p, p == want ? " (preferred base)" : "");
    if (p == MAP_FAILED) return;
    // image contents written while RW, before it becomes executable
    put_ret(p, 42);                                   // page 0, offset 0 (prepare clobbers this byte)
    put_ret(p + 0x100, 43);                           // page 0, untouched by prepare
    put_ret(p + len - WI_JIT_PAGE, 44);               // last page, offset 0
    double t = now_s();
    uint8_t *rw = wi_jit_make_executable_at(p, len);
    double dt = now_s() - t;
    if (!rw) { L("RESULT fixed: make_executable_at failed: %s", wi_jit_error()); return; }
    L("fixed: make_executable_at %zu KB in %.3f s (%.1f MB/s), rw alias %p", len >> 10, dt, len / dt / 1048576, rw);
    L("fixed: calling pre-written code");
    int a = call(p), b = call(p + 0x100), c = call(p + len - WI_JIT_PAGE);
    L("RESULT fixed: pre-written code -> %d %d %d (42 43 44 = contents preserved and runnable)", a, b, c);
    put_ret(rw + 0x200, 45);
    wi_jit_flush(p + 0x200, 8);
    L("RESULT fixed: new code via alias -> %d (45 = ok), rx_to_rw ok=%d", call(p + 0x200),
      wi_jit_rx_to_rw(p + 0x200) == rw + 0x200);
    if (verbose) {
        L("fixed: release_alias -> %d; code still runs -> %d", wi_jit_release_alias(p), call(p + 0x100));
    }
}

static void test_errors(void) {
    void *hole = mmap(NULL, WI_JIT_PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    munmap(hole, WI_JIT_PAGE);                                               // nothing mapped there now
    void *r = wi_jit_make_executable_at(hole, WI_JIT_PAGE);
    L("RESULT errors: make_executable_at(unmapped) -> %p, error: %s", r, wi_jit_error());
    wi_jit_block b = wi_jit_alloc(1u << 30, 16);
    L("RESULT errors: alloc(1 GB) -> %p, error: %s", b.rx, wi_jit_error());
}

// ---------------------------------------------------------------- growing pool

// A function at the start of every 16 KB page of the block; all of them are called. A
// page the debugger did not really prepare kills the app here (EXC_BAD_ACCESS), with
// the "calling" line last in the log.
static bool fill_and_run(wi_jit_block b, uint32_t tag, const char *what) {
    uint8_t *rw = b.rw, *rx = b.rx;
    for (size_t off = 0; off + 8 <= b.size; off += WI_JIT_PAGE) put_ret(rw + off, tag + (uint32_t)(off / WI_JIT_PAGE));
    wi_jit_flush(b.rx, b.size);
    for (size_t off = 0; off + 8 <= b.size; off += WI_JIT_PAGE) {
        int v = call(rx + off), want = (int)((tag + off / WI_JIT_PAGE) & 0xffff);
        if (v != want) { L("%s: block %p page %zu returned %d, not %d", what, b.rx, off / WI_JIT_PAGE, v, want); return false; }
    }
    return true;
}

static void *grow_thread_body(void *arg) {
    wi_jit_block *mine = arg;   // 48 slots
    intptr_t bad = 0;
    for (uint32_t i = 0; i < 64; i++) {
        wi_jit_block b = wi_jit_alloc(32768, i % 2 ? WI_JIT_PAGE : 64);
        if (!b.rx || !fill_and_run(b, i * 7, "grow threads")) { bad++; continue; }
        if (i % 4 == 3) wi_jit_free(b);
        else mine[i - i / 4] = b;
    }
    return (void *)bad;
}

// Allocate past the initial pool across several grows, from several threads, free and
// reuse, run into the maximum. Leaves no pool behind.
static bool test_grow(void) {
    enum { N = 160, T = 4 };
    static wi_jit_block b[N], tb[T][48], mb[32];
    const size_t MB = 1u << 20;
    wi_jit_set_log(pool_log);
    wi_jit_options o = { .reserve = 24 * MB, .prime_chunk = 2 * MB, .initial = 2 * MB, .low_water = 1 * MB,
                         .rw_hint = WI_JIT_RW_HIGH };
    L("grow: init, 2 MB of a 24 MB range, 2 MB chunks, prime ahead below 1 MB, RW alias asked above 64 GB");
    const char *err = wi_jit_init_ex(&o);
    if (err) { L("RESULT grow init: FAILED: %s", err); return false; }
    wi_jit_status s = wi_jit_get_status();
    L("RESULT grow init: %zu MB of %zu MB prepared in %.2f s; rx %p, rw %p (%s)", s.primed >> 20, s.reserve >> 20,
      s.init_seconds, s.rx_base, s.rw_base, (uintptr_t)s.rw_base >= (1ull << 36) ? "above 64 GB, as asked" : "below 64 GB: the hint was not usable");

    L("grow: 10 MB in 64 KB blocks, every page written and called");
    double worst = 0, t = now_s();
    for (uint32_t i = 0; i < N; i++) {
        double t1 = now_s();
        b[i] = wi_jit_alloc(65536, WI_JIT_PAGE);
        double d = now_s() - t1;
        if (!b[i].rx) { L("RESULT grow: alloc %u FAILED: %s", i, wi_jit_error()); return false; }
        if (d > worst) worst = d;
        if (!fill_and_run(b[i], i * 4, "grow")) return false;
    }
    double dt = now_s() - t;
    wi_jit_settle();
    s = wi_jit_get_status();
    L("RESULT grow: 10 MB in %.2f s across %u grows (%u blocking, the rest ahead of need), prepared %zu MB, slowest alloc %.3f s, "
      "%u allocations waited %.2f s in all; all %d pages ran", dt, s.grows, s.grows_blocking, s.primed >> 20, worst,
      s.alloc_waits, s.alloc_wait_seconds, N * 4);

    L("grow: 4 threads x 64 blocks of 32 KB while the pool grows");
    pthread_t th[T];
    intptr_t bad = 0;
    memset(tb, 0, sizeof(tb));
    for (int i = 0; i < T; i++) pthread_create(&th[i], NULL, grow_thread_body, tb[i]);
    for (int i = 0; i < T; i++) { void *r; pthread_join(th[i], &r); bad += (intptr_t)r; }
    wi_jit_settle();
    s = wi_jit_get_status();
    L("RESULT grow threads: %ld failures (0 = ok), used %zu KB, prepared %zu MB, %u grows (%u blocking)", (long)bad,
      s.used >> 10, s.primed >> 20, s.grows, s.grows_blocking);

    L("grow: free everything, allocate the 10 MB again");
    for (int i = 0; i < T; i++) for (int k = 0; k < 48; k++) wi_jit_free(tb[i][k]);
    for (int i = 0; i < N; i++) wi_jit_free(b[i]);
    size_t primed = wi_jit_get_status().primed, used = wi_jit_get_status().used;
    for (uint32_t i = 0; i < N; i++) {
        b[i] = wi_jit_alloc(65536, WI_JIT_PAGE);
        if (!b[i].rx) { L("RESULT grow reuse: alloc %u FAILED: %s", i, wi_jit_error()); return false; }
        if (!fill_and_run(b[i], i * 4 + 1, "grow reuse")) return false;
    }
    wi_jit_settle();
    s = wi_jit_get_status();
    L("RESULT grow reuse: used %zu KB after freeing (0 = no leak); 10 MB allocated again, prepared %zu -> %zu MB "
      "(same = freed blocks are used before the pool grows), all pages ran", used >> 10, primed >> 20, s.primed >> 20);

    L("grow: 1 MB blocks until the 24 MB range is full");
    int n = 0;
    for (; n < 32; n++) {
        mb[n] = wi_jit_alloc(1 * MB, WI_JIT_PAGE);
        if (!mb[n].rx) break;
        if (!fill_and_run(mb[n], (uint32_t)n * 64, "grow exhaust")) return false;
    }
    char why[320];
    snprintf(why, sizeof(why), "%s", wi_jit_error());
    wi_jit_settle();
    s = wi_jit_get_status();
    L("RESULT grow exhaust: %d more 1 MB blocks (14 = ok), then: %s", n, n < 32 ? why : "no failure?");
    L("RESULT grow exhaust: prepared %zu of %zu MB (equal = the maximum is reached), %u grows, %u failed", s.primed >> 20,
      s.reserve >> 20, s.grows, s.grow_failures);
    if (n > 0) {
        wi_jit_free(mb[0]);
        mb[0] = wi_jit_alloc(1 * MB, WI_JIT_PAGE);
        L("RESULT grow exhaust: after freeing one block a new one -> %s", mb[0].rx && fill_and_run(mb[0], 999, "grow exhaust") ? "ok" : wi_jit_error());
    }
    log_status("grow");
    wi_jit_shutdown();
    return true;
}

// Detach with a growing pool: what is prepared keeps working, growth is refused.
static void test_grow_detach(void) {
    const size_t MB = 1u << 20;
    wi_jit_options o = { .reserve = 8 * MB, .prime_chunk = 1 * MB, .initial = 1 * MB, .low_water = 256 << 10,
                         .rw_hint = WI_JIT_RW_HIGH };
    const char *err = wi_jit_init_ex(&o);
    if (err) { L("RESULT detach: init FAILED: %s", err); return; }
    wi_jit_block keep = wi_jit_alloc(64, 16);
    put_ret(keep.rw, 77);
    wi_jit_flush(keep.rx, 8);
    wi_jit_block one = wi_jit_alloc(1 * MB, WI_JIT_PAGE);   // does not fit the first chunk: one grow
    if (!one.rx || !fill_and_run(one, 300, "detach")) { L("RESULT detach: 1 MB block before detach FAILED: %s", wi_jit_error()); return; }
    wi_jit_settle();
    size_t primed = wi_jit_get_status().primed;
    L("detach: wi_jit_detach(prime_rest=0) with %zu of 8 MB prepared", primed >> 20);
    double t = now_s();
    bool ok = wi_jit_detach(false);
    L("detach: -> %d in %.3f s (%s)", ok, now_s() - t, ok ? "" : wi_jit_error());
    log_status("after detach");
    L("detach: calling existing block");
    L("RESULT detach: existing code -> %d (77 = runs after detach)", call(keep.rx));
    put_ret(keep.rw, 78);
    wi_jit_flush(keep.rx, 8);
    L("RESULT detach: rewritten via alias -> %d (78 = JIT keeps working after detach)", call(keep.rx));
    wi_jit_block nb = wi_jit_alloc(65536, WI_JIT_PAGE);
    if (nb.rx) {
        put_ret(nb.rw, 79);
        wi_jit_flush(nb.rx, 8);
        L("RESULT detach: new block in prepared room after detach -> %d (79 = ok)", call(nb.rx));
    } else L("RESULT detach: new block in prepared room after detach FAILED: %s", wi_jit_error());
    wi_jit_block big = wi_jit_alloc(2 * MB, WI_JIT_PAGE);
    L("RESULT detach: 2 MB block that needs the pool to grow -> %p, error: %s", big.rx, wi_jit_error());
    int fit = 0;
    while (wi_jit_alloc(65536, WI_JIT_PAGE).rx) fit++;
    wi_jit_status s = wi_jit_get_status();
    L("RESULT detach: %d more 64 KB blocks fit, prepared %zu -> %zu MB (same = no growth after detach), %u grow attempts failed (0 = none was tried)",
      fit, primed >> 20, s.primed >> 20, s.grow_failures);
    void *r = wi_jit_make_executable_at((void *)0x160000000, WI_JIT_PAGE);
    L("RESULT detach: make_executable_at after detach -> %p, error: %s", r, wi_jit_error());
}

// ---------------------------------------------------------------- entry points

static void jitapi(void) {
    log_status("start");
    size_t reserve = 64u << 20;
    L("init: wi_jit_init(64 MB) eager");
    double t = now_s();
    const char *err = wi_jit_init(reserve);
    double dt = now_s() - t;
    if (err) {
        L("RESULT init: FAILED in %.3f s: %s", dt, err);
        L("errors: make_executable_at without init -> %p: %s",
          wi_jit_make_executable_at((void *)0x140000000, WI_JIT_PAGE), wi_jit_error());
        return;
    }
    L("RESULT init: 64 MB ready in %.2f s (debugger prepare %.2f s = %.1f MB/s)", dt,
      wi_jit_get_status().prime_seconds, 64 / wi_jit_get_status().prime_seconds);
    log_status("after init");
    if (!test_blocks()) return;
    test_threads();
    test_rewrite();
    test_fixed(0x140000000, (1u << 20) + WI_JIT_PAGE, true);
    test_fixed(0x150000000, 16u << 20, false);
    test_errors();
    log_status("fixed pool");
    wi_jit_shutdown();
    if (!test_grow()) return;
    test_grow_detach();
}

// The growing pool only (a few seconds instead of jitapi's 64 MB).
static void jitapi_grow(void) {
    log_status("start");
    if (!test_grow()) return;
    test_grow_detach();
}

static void jitapi_lazy(void) {
    log_status("start");
    wi_jit_options o = { .reserve = 64u << 20, .prime_chunk = 1u << 20 };
    double t = now_s();
    const char *err = wi_jit_init_ex(&o);
    if (err) { L("RESULT lazy init: FAILED: %s", err); return; }
    L("RESULT lazy init: 64 MB reserved, first 1 MB chunk ready in %.3f s", now_s() - t);
    size_t primed = wi_jit_get_status().primed;
    double worst = 0;
    int crossings = 0;
    t = now_s();
    for (int i = 0; wi_jit_get_status().used < (8u << 20); i++) {
        double t1 = now_s();
        wi_jit_block b = wi_jit_alloc(4096, 16);
        double d = now_s() - t1;
        if (!b.rx) { L("lazy: alloc %d failed: %s", i, wi_jit_error()); return; }
        put_ret(b.rw, (uint32_t)i);
        wi_jit_flush(b.rx, 8);
        if (call(b.rx) != (i & 0xffff)) { L("lazy: block %d wrong", i); return; }
        if (wi_jit_get_status().primed != primed) {
            crossings++;
            if (d > worst) worst = d;
            primed = wi_jit_get_status().primed;
        }
    }
    L("RESULT lazy: 8 MB of 4 KB blocks in %.2f s; %d chunk preparations, slowest alloc %.3f s",
      now_s() - t, crossings, worst);
    log_status("lazy");
    L("lazy: detach without priming the rest");
    wi_jit_detach(false);
    wi_jit_block b;
    int n = 0;
    do { b = wi_jit_alloc(65536, 16); n++; } while (b.rx);
    L("RESULT lazy: after detach, %d more 64 KB allocs fit, then: %s", n - 1, wi_jit_error());
}

// Raw prepare throughput, debugger-allocated regions (x0 = 0 path of the protocol).
static void prime_bench(void) {
    static const size_t mbs[] = { 1, 4, 16, 64 };
    for (size_t i = 0; i < 4; i++) {
        size_t n = mbs[i] << 20;
        double t = now_s();
        void *r = wi_jit_dbg_prepare(NULL, n);
        double dt = now_s() - t;
        L("RESULT prime-bench: debugger alloc+prepare %zu MB -> %p in %.2f s (%.1f MB/s, %.2f ms/page)",
          mbs[i], r, dt, mbs[i] / dt, dt * 1000 / (n / WI_JIT_PAGE));
    }
}

// The lldb server's ways of preparing pages, timed against each other in one launch, and
// every page checked: the pool is one block with a function at the start and at the end
// of every page. Stock StikDebug has no modes ("not available").
static void prime_modes(void) {
    static const char *const modes[] = { "byte", "pair", "byte-raw", "pair-raw", "zero" };
    const size_t n = 8u << 20, pages = n / WI_JIT_PAGE;
    wi_jit_set_log(pool_log);
    for (size_t m = 0; m < sizeof(modes) / sizeof(*modes); m++) {
        const char *mode = modes[m];
        if (!wi_jit_set_prime_mode(mode)) { L("RESULT prime-modes %s: not available: %s", mode, wi_jit_error()); continue; }
        L("prime-modes %s: wi_jit_init(8 MB)", mode);
        const char *err = wi_jit_init(n);
        if (err) { L("RESULT prime-modes %s: init FAILED: %s", mode, err); continue; }
        double prime_s = wi_jit_get_status().prime_seconds;
        wi_jit_block b = wi_jit_alloc(n, WI_JIT_PAGE);
        if (!b.rx) { L("RESULT prime-modes %s: alloc FAILED: %s", mode, wi_jit_error()); wi_jit_shutdown(); continue; }
        uint8_t *rw = b.rw, *rx = b.rx;
        for (size_t p = 0; p < pages; p++) {
            put_ret(rw + p * WI_JIT_PAGE, (uint32_t)p);
            put_ret(rw + (p + 1) * WI_JIT_PAGE - 8, (uint32_t)p + 1);
        }
        wi_jit_flush(b.rx, n);
        L("prime-modes %s: prepared in %.3f s; calling page 0 (pair: the debugger wrote only its last byte)", mode, prime_s);
        int v0 = call(rx);
        L("prime-modes %s: page 0 -> %d; calling page 1 (pair: the debugger wrote only its first byte)", mode, v0);
        int v1 = call(rx + WI_JIT_PAGE);
        L("prime-modes %s: page 1 -> %d; calling all %zu pages, start and end", mode, v1, pages);
        size_t good = 0;
        for (size_t p = 0; p < pages; p++)
            good += call(rx + p * WI_JIT_PAGE) == (int)(p & 0xffff) && call(rx + (p + 1) * WI_JIT_PAGE - 8) == (int)((p + 1) & 0xffff);
        L("RESULT prime-modes %s: 8 MB (%zu pages) prepared in %.3f s = %.2f ms/page (%.1f MB/s); %zu of %zu pages ran",
          mode, pages, prime_s, prime_s * 1000 / (double)pages, 8 / prime_s, good, pages);
        wi_jit_shutdown();
    }
    if (!wi_jit_set_prime_mode("byte")) L("prime-modes: back to byte: %s", wi_jit_error());
}

// Why does content written while RW not run after r-x + prepare?
//  dirty-a: app writes code while RW -> r-x -> prepare -> call (offset 0x100, untouched by prepare)
//  dirty-b: same, then rewrite the same code through an RW alias -> call
//  dirty-c: page only read (never written) while RW -> r-x -> prepare -> alias write -> call
static void dirty(char v) {
    uint8_t *p = mmap((void *)0x170000000, WI_JIT_PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (v == 'c') { volatile uint8_t x = p[0x100]; (void)x; }
    else put_ret(p + 0x100, 50);
    L("dirty-%c: mprotect r-x -> %d", v, mprotect(p, WI_JIT_PAGE, PROT_READ | PROT_EXEC));
    L("dirty-%c: prepare -> %p", v, wi_jit_dbg_prepare(p, WI_JIT_PAGE));
    if (v != 'a') {
        vm_address_t a = 0; vm_prot_t cur, max;
        kern_return_t kr = vm_remap(mach_task_self(), &a, WI_JIT_PAGE, 0, VM_FLAGS_ANYWHERE, mach_task_self(),
                                    (vm_address_t)p, FALSE, &cur, &max, VM_INHERIT_NONE);
        kr |= vm_protect(mach_task_self(), a, WI_JIT_PAGE, FALSE, VM_PROT_READ | VM_PROT_WRITE);
        L("dirty-%c: alias kr=%d", v, kr);
        put_ret((uint8_t *)a + 0x100, 51);
    }
    wi_jit_flush(p, WI_JIT_PAGE);
    L("dirty-%c: calling", v);
    L("RESULT dirty-%c: -> %d", v, call(p + 0x100));
}

void wi_jit_run_test(const char *name) {
    if (!strncmp(name, "dirty-", 6)) { dirty(name[6]); return; }
    if (!strcmp(name, "jitapi")) jitapi();
    else if (!strcmp(name, "jitapi-grow")) jitapi_grow();
    else if (!strcmp(name, "jitapi-lazy")) jitapi_lazy();
    else if (!strcmp(name, "prime-bench")) prime_bench();
    else if (!strcmp(name, "prime-modes")) prime_modes();
}
