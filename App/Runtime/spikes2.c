// More M2 device tests, from docs/IDEAS.md §11.
#include "spikes.h"
#include "wi_jit.h"
#include "winios_runtime.h"

#include <errno.h>
#include <libkern/OSCacheControl.h>
#include <mach/mach.h>
#include <mach/vm_map.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

extern char wi_signed_blob[], wi_signed_blob_end[];
#define LOG(...) do { char b_[256]; snprintf(b_, sizeof b_, __VA_ARGS__); wi_spike_log_line(b_); } while (0)
#define BLOB 32768

static int call_at(void *p) { return ((int (*)(void))p)(); }

static vm_address_t remap(void *src, size_t len, vm_address_t at, int flags, boolean_t copy, kern_return_t *kr_out) {
    vm_address_t a = at;
    vm_prot_t cur = 0, max = 0;
    *kr_out = vm_remap(mach_task_self(), &a, len, 0, flags, mach_task_self(),
                       (vm_address_t)src, copy, &cur, &max, VM_INHERIT_NONE);
    LOG("signed:   vm_remap(copy=%d) kr=%d -> %p cur=%d max=%d", copy, *kr_out, (void *)a, cur, max);
    return a;
}

// Test 1 (no debugger): signed code pages, remapped.
void wi_spike_run_signed(void) {
    LOG("signed: blob at %p..%p (%ld bytes), debugged=%d", wi_signed_blob, wi_signed_blob_end,
        (long)(wi_signed_blob_end - wi_signed_blob), wi_process_is_debugged());
    LOG("signed: direct call -> %d (77)", call_at(wi_signed_blob));

    kern_return_t kr;
    vm_address_t a = remap(wi_signed_blob, BLOB, 0, VM_FLAGS_ANYWHERE, FALSE, &kr);
    if (kr == KERN_SUCCESS) { LOG("signed: [shared remap] calling"); LOG("RESULT signed shared remap -> %d (77)", call_at((void *)a)); }

    a = remap(wi_signed_blob, BLOB, 0, VM_FLAGS_ANYWHERE, TRUE, &kr);
    if (kr == KERN_SUCCESS) { LOG("signed: [copy remap] calling"); LOG("RESULT signed copy remap -> %d (77)", call_at((void *)a)); }

    // Realistic image layout: reserve [code 32K][data 16K] at a PE-style base, put the
    // signed code over the first 32K, write data into the last 16K, run code that reads it.
    void *base = (void *)0x150000000;
    void *r = mmap(base, BLOB + 16384, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
    LOG("signed: reserved image range at %p (%s)", r, r == base ? "ok" : "FAILED");
    if (r != base) return;
    a = remap(wi_signed_blob, BLOB, (vm_address_t)base, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, FALSE, &kr);
    if (kr != KERN_SUCCESS) return;
    *(volatile uint32_t *)((char *)base + BLOB) = 0x1234;
    LOG("signed: [fixed 0x150000000] page0 calling");
    LOG("RESULT signed fixed remap page0 -> %d (77)", call_at(base));
    LOG("signed: [fixed] page1 (reads adjacent RW data page) calling");
    LOG("RESULT signed fixed remap + adjacent data -> 0x%x (0x1234)", call_at((char *)base + 16384));
}

// Test 2 (debugger): can a primed page be purged/released and stay executable?
static int mincore_resident(void *p) {
    char v = 0;
    if (mincore(p, 16384, &v) != 0) return -1;
    return v & 1;
}

void wi_spike_run_purge(void) {
    const char *err = wi_jit_init(1 << 20);
    LOG("purge: wi_jit_init(1 MB) -> %s", err ? err : "ok");
    if (err) return;
    wi_jit_block b = wi_jit_alloc(16384, 16384);
    LOG("purge: block rx=%p rw=%p", b.rx, b.rw);
    if (!b.rx) return;
    uint32_t code[2] = { 0, 0xd65f03c0 };
    #define PUT(v) do { code[0] = 0x52800000 | ((v) << 5); memcpy(b.rw, code, 8); wi_jit_flush(b.rx, 8); } while (0)

    PUT(42);
    LOG("purge: baseline call -> %d (42); resident rx=%d rw=%d", call_at(b.rx), mincore_resident(b.rx), mincore_resident(b.rw));

    int rc = madvise(b.rw, 16384, MADV_FREE_REUSABLE);
    LOG("purge: MADV_FREE_REUSABLE(rw) -> %d errno=%d; resident rx=%d rw=%d", rc, rc ? errno : 0,
        mincore_resident(b.rx), mincore_resident(b.rw));
    rc = madvise(b.rw, 16384, MADV_FREE_REUSE);
    LOG("purge: MADV_FREE_REUSE -> %d; rewriting 43", rc);
    PUT(43);
    LOG("purge: calling after FREE_REUSABLE/REUSE");
    LOG("RESULT purge reusable -> %d (43)", call_at(b.rx));

    rc = madvise(b.rw, 16384, MADV_DONTNEED);
    LOG("purge: MADV_DONTNEED(rw) -> %d errno=%d; first word now 0x%x; resident rx=%d rw=%d", rc, rc ? errno : 0,
        *(volatile uint32_t *)b.rw, mincore_resident(b.rx), mincore_resident(b.rw));
    PUT(44);
    LOG("purge: calling after DONTNEED");
    LOG("RESULT purge dontneed -> %d (44)", call_at(b.rx));

    kern_return_t kr = vm_behavior_set(mach_task_self(), (vm_address_t)b.rw, 16384, VM_BEHAVIOR_REUSABLE);
    LOG("purge: vm_behavior REUSABLE kr=%d; resident rx=%d", kr, mincore_resident(b.rx));
    vm_behavior_set(mach_task_self(), (vm_address_t)b.rw, 16384, VM_BEHAVIOR_REUSE);
    PUT(45);
    LOG("purge: calling after vm_behavior reusable/reuse");
    LOG("RESULT purge vm_behavior -> %d (45)", call_at(b.rx));
}

#include <os/proc.h>
#include <mach/task_info.h>

static double footprint_mb(void) {
    task_vm_info_data_t info;
    mach_msg_type_number_t n = TASK_VM_INFO_COUNT;
    if (task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&info, &n) != KERN_SUCCESS) return -1;
    return info.phys_footprint / 1048576.0;
}

// Test 2b: does marking a primed pool reusable drop it from the footprint, and does
// it stay executable after the kernel actually reclaims it under memory pressure?
void wi_spike_run_purge_pool(void) {
    size_t size = 64u << 20, pages = size / 16384;
    double f0 = footprint_mb();
    const char *err = wi_jit_init(size);
    LOG("pool: wi_jit_init(64 MB) -> %s; footprint %.0f -> %.0f MB", err ? err : "ok", f0, footprint_mb());
    if (err) return;
    wi_jit_block b = wi_jit_alloc(size - 16384, 16384);
    if (!b.rx) { b = wi_jit_alloc(size / 2, 16384); pages = (size / 2) / 16384; }
    LOG("pool: block rx=%p rw=%p pages=%zu", b.rx, b.rw, pages);
    if (!b.rx) return;
    uint32_t code[2] = { 0, 0xd65f03c0 };
    size_t ok = 0;
    for (size_t p = 0; p < pages; p++) {
        code[0] = 0x52800000 | ((uint32_t)(p & 0xffff) << 5);
        memcpy((char *)b.rw + p * 16384, code, 8);
        wi_jit_flush((char *)b.rx + p * 16384, 8);
        if (call_at((char *)b.rx + p * 16384) == (int)(p & 0xffff)) ok++;
    }
    LOG("pool: %zu/%zu pages ran; footprint %.0f MB", ok, pages, footprint_mb());

    int rc = madvise(b.rw, pages * 16384, MADV_FREE_REUSABLE);
    LOG("pool: MADV_FREE_REUSABLE -> %d; footprint %.0f MB", rc, footprint_mb());

    // Create real memory pressure so the kernel reclaims reusable pages.
    size_t chunk = 128u << 20, held = 0;
    void *hold[64];
    int nh = 0;
    while (nh < 64 && os_proc_available_memory() > (400u << 20)) {
        char *m = mmap(NULL, chunk, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (m == MAP_FAILED) break;
        for (size_t o = 0; o < chunk; o += 16384) m[o] = 1;
        hold[nh++] = m; held += chunk;
    }
    char v = 0; size_t resident = 0;
    for (size_t p = 0; p < pages; p++) { mincore((char *)b.rx + p * 16384, 16384, &v); resident += v & 1; }
    LOG("pool: pressure: held %zu MB, available %.0f MB; pool pages still resident %zu/%zu",
        held >> 20, os_proc_available_memory() / 1048576.0, resident, pages);
    for (int i = 0; i < nh; i++) munmap(hold[i], chunk);

    rc = madvise(b.rw, pages * 16384, MADV_FREE_REUSE);
    LOG("pool: MADV_FREE_REUSE -> %d; first word page0 now 0x%x; rewriting + calling all pages", rc, *(volatile uint32_t *)b.rw);
    ok = 0;
    for (size_t p = 0; p < pages; p++) {
        code[0] = 0x52800000 | ((uint32_t)((p + 7) & 0xffff) << 5);
        memcpy((char *)b.rw + p * 16384, code, 8);
        wi_jit_flush((char *)b.rx + p * 16384, 8);
        if (p % 1024 == 0) LOG("pool:   page %zu calling", p);
        if (call_at((char *)b.rx + p * 16384) == (int)((p + 7) & 0xffff)) ok++;
    }
    LOG("RESULT pool after reclaim: %zu/%zu pages still executable; footprint %.0f MB", ok, pages, footprint_mb());
}

#include <dlfcn.h>
#include <pthread.h>
#include <dispatch/dispatch.h>
#include <mach-o/dyld.h>

static uint64_t tsd_slot(int slot) {
    uint64_t base;
    __asm__ volatile("mrs %0, tpidrro_el0" : "=r"(base));
    return ((uint64_t *)(base & ~7ull))[slot];
}
static void *slot_thread(void *p) { *(uint64_t *)p = tsd_slot(6); return NULL; }
extern int pthread_key_init_np(int, void (*)(void *));

// Wine on device: is TSD slot 6 free, and does the bundled ntdll.so load?
void wi_spike_run_winelib(void) {
    LOG("tsd6: main thread slot 6 = 0x%llx", (unsigned long long)tsd_slot(6));
    uint64_t vals[8] = {0};
    pthread_t th[8];
    for (int i = 0; i < 8; i++) pthread_create(&th[i], NULL, slot_thread, &vals[i]);
    int nonzero = 0;
    for (int i = 0; i < 8; i++) { pthread_join(th[i], NULL); nonzero += vals[i] != 0; }
    __block int gcd_nonzero = 0;
    dispatch_group_t g = dispatch_group_create();
    for (int i = 0; i < 16; i++)
        dispatch_group_async(g, dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0), ^{ if (tsd_slot(6)) __sync_fetch_and_add(&gcd_nonzero, 1); });
    dispatch_group_wait(g, DISPATCH_TIME_FOREVER);
    LOG("tsd6: 8 pthreads non-zero=%d, 16 GCD blocks non-zero=%d (want 0,0)", nonzero, gcd_nonzero);
    LOG("tsd6: pthread_key_init_np(6) -> %d (non-zero = libpthread refuses to hand it out, good)", pthread_key_init_np(6, NULL));

    char path[1024];
    uint32_t len = sizeof path;
    _NSGetExecutablePath(path, &len);
    char *slash = strrchr(path, '/');
    // Staged runtime layout (scripts/stage-wine-runtime.sh); older builds had Frameworks/ntdll.so.
    if (slash) strcpy(slash, "/wine/lib/wine/aarch64-unix/ntdll.so");
    if (slash && access(path, R_OK) != 0) strcpy(slash, "/Frameworks/ntdll.so");
    LOG("ntdll: dlopen %s", path);
    double t0 = 0; (void)t0;
    void *h = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!h) { LOG("RESULT ntdll: dlopen FAILED: %s", dlerror()); return; }
    LOG("RESULT ntdll: dlopen ok (%p)", h);
    const char *syms[] = { "__wine_main", "wine_server_call", "__wine_unix_call_funcs", "ntdll_init_syscalls", NULL };
    for (int i = 0; syms[i]; i++) LOG("ntdll: dlsym %s -> %p", syms[i], dlsym(h, syms[i]));
}

#include <fcntl.h>
#include <unistd.h>

// In-process wineserver harness on device: dlopen the harness dylib, run it with
// stdout/stderr redirected into the selftest log.
void wi_spike_run_inproc(const char *log_path) {
    char exe[1024], dir[1024], lib[1100], nls[1100], prefix[1100];
    uint32_t len = sizeof exe;
    _NSGetExecutablePath(exe, &len);
    strlcpy(dir, exe, sizeof dir);
    char *slash = strrchr(dir, '/');
    if (slash) *slash = 0;
    snprintf(lib, sizeof lib, "%s/Frameworks/libinproc_test.dylib", dir);
    snprintf(nls, sizeof nls, "%s/nls", dir);
    const char *home = getenv("HOME");
    snprintf(prefix, sizeof prefix, "%s/Documents/inproc-prefix-%d", home ? home : "/tmp", getpid());
    void *h = dlopen(lib, RTLD_NOW);
    if (!h) { LOG("inproc: dlopen failed: %s", dlerror()); return; }
    int (*harness)(int, char **) = (int (*)(int, char **))dlsym(h, "wi_inproc_harness_main");
    if (!harness) { LOG("inproc: no wi_inproc_harness_main"); return; }
    LOG("inproc: running harness (nls %s, prefix %s)", nls, prefix);
    fflush(stdout); fflush(stderr);
    int fd = open(log_path, O_WRONLY | O_APPEND | O_CREAT, 0644);
    int so = dup(1), se = dup(2);
    dup2(fd, 1); dup2(fd, 2);
    char *argv[] = { "harness", nls, prefix, NULL };
    int rc = harness(3, argv);
    fflush(stdout); fflush(stderr);
    dup2(so, 1); dup2(se, 2); close(fd);
    LOG("RESULT inproc: harness returned %d (0 = all checks passed)", rc);
}

// Is sending our own task port in a Mach message allowed on iOS? (in-proc wineserver step)
void wi_spike_run_machport(void) {
    mach_port_t rcv = MACH_PORT_NULL;
    kern_return_t kr = mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &rcv);
    mach_port_insert_right(mach_task_self(), rcv, rcv, MACH_MSG_TYPE_MAKE_SEND);
    LOG("machport: receive port %u kr=%d", rcv, kr);
    struct {
        mach_msg_header_t header;
        mach_msg_body_t body;
        mach_msg_port_descriptor_t desc;
    } msg;
    const struct { const char *what; mach_port_t port; } tests[] = {
        { "a plain receive-right port", MACH_PORT_NULL },   // filled below
        { "mach_task_self()", mach_task_self() },
    };
    mach_port_t other = MACH_PORT_NULL;
    mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &other);
    mach_port_insert_right(mach_task_self(), other, other, MACH_MSG_TYPE_MAKE_SEND);
    for (int i = 0; i < 2; i++) {
        mach_port_t p = i == 0 ? other : tests[i].port;
        memset(&msg, 0, sizeof msg);
        msg.header.msgh_bits = MACH_MSGH_BITS_SET(MACH_MSG_TYPE_COPY_SEND, 0, 0, MACH_MSGH_BITS_COMPLEX);
        msg.header.msgh_size = sizeof msg;
        msg.header.msgh_remote_port = rcv;
        msg.body.msgh_descriptor_count = 1;
        msg.desc.name = p;
        msg.desc.disposition = MACH_MSG_TYPE_COPY_SEND;
        msg.desc.type = MACH_MSG_PORT_DESCRIPTOR;
        LOG("machport: sending %s (%u)...", tests[i].what, p);
        kr = mach_msg_send(&msg.header);
        LOG("RESULT machport: send %s -> kr=0x%x (%s)", tests[i].what, kr, mach_error_string(kr));
    }
}
