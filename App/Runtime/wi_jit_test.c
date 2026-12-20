// Device tests for the wi_jit API (launch arg -spike=jitapi | jitapi-lazy | prime-bench).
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
    L("status %s: cs_debugged=%d traced=%d winios_server=%d init=%d detached=%d reserve=%zuMB primed=%zuMB used=%zuKB prime=%.2fs",
      when, s.cs_debugged, s.traced, s.server_extensions, s.initialized, s.detached,
      s.reserve >> 20, s.primed >> 20, s.used >> 10, s.prime_seconds);
}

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

static void test_detach(wi_jit_block keep) {
    L("detach: wi_jit_detach(prime_rest=1)");
    double t = now_s();
    bool ok = wi_jit_detach(true);
    L("detach: -> %d in %.3f s (%s)", ok, now_s() - t, ok ? "" : wi_jit_error());
    log_status("after detach");
    L("detach: calling existing block");
    L("RESULT detach: existing code -> %d (77 = runs after detach)", call(keep.rx));
    put_ret(keep.rw, 78);
    wi_jit_flush(keep.rx, 8);
    L("RESULT detach: rewritten via alias -> %d (78 = JIT keeps working after detach)", call(keep.rx));
    wi_jit_block nb = wi_jit_alloc(4096, 16);
    if (nb.rx) {
        put_ret(nb.rw, 79);
        wi_jit_flush(nb.rx, 8);
        L("RESULT detach: new block after detach -> %d (79 = ok)", call(nb.rx));
    }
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
    wi_jit_block keep = wi_jit_alloc(64, 16);
    put_ret(keep.rw, 77);
    wi_jit_flush(keep.rx, 8);
    log_status("before detach");
    test_detach(keep);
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
    else if (!strcmp(name, "jitapi-lazy")) jitapi_lazy();
    else if (!strcmp(name, "prime-bench")) prime_bench();
}
