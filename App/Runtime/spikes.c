// M1 feasibility spikes. Each step logs *before* it runs so a crash leaves the
// failing step as the last line of the log file.
#include "spikes.h"
#include "winios_runtime.h"

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <mach/mach.h>
#include <mach/vm_map.h>
#include <os/proc.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

static char g_log_path[1024];
static struct timeval g_start;

void wi_spike_set_log(const char *path) {
    strlcpy(g_log_path, path, sizeof(g_log_path));
    gettimeofday(&g_start, NULL);
}

void wi_spike_log_line(const char *line);
static void L(const char *fmt, ...);
void wi_spike_log_line(const char *line) { L("%s", line); }

static void L(const char *fmt, ...) {
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    struct timeval now;
    gettimeofday(&now, NULL);
    double t = (double)(now.tv_sec - g_start.tv_sec) + (now.tv_usec - g_start.tv_usec) / 1e6;
    FILE *f = fopen(g_log_path, "a");
    if (f) {
        fprintf(f, "[%6.2fs] %s\n", t, msg);
        fflush(f);
        fsync(fileno(f));
        fclose(f);
    }
    fprintf(stderr, "[spike] %s\n", msg);
}

static double now_s(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (double)tv.tv_sec + tv.tv_usec / 1e6;
}

static const uint32_t CODE42[] = { 0x52800540, 0xd65f03c0 }; // mov w0,#42; ret
static const uint32_t CODE9[]  = { 0x52800120, 0xd65f03c0 }; // mov w0,#9;  ret
#define CODE_LEN 8
#define REGION   16384

// ---------------------------------------------------------------- JIT write paths

static void *alloc_rx_region(int prime) {
    L("alloc: debugger allocates %d bytes r-x", REGION);
    void *r = wi_dbg_alloc(REGION, 5);
    L("alloc: -> %p", r);
    if (r && prime) {
        L("prime: debugger writes mov w0,#42");
        wi_dbg_copy(r, CODE42, CODE_LEN);
        L("prime: call -> %d (42 = ok)", wi_call_code(r, CODE_LEN));
    }
    return r;
}

static void write_via_alias(void *r, vm_address_t alias) {
    L("alias: app writes mov w0,#9 through %p", (void *)alias);
    memcpy((void *)alias, CODE9, CODE_LEN);
    L("alias: write ok; calling original %p", r);
    int v = wi_call_code(r, CODE_LEN);
    L("RESULT: call -> %d (9 = app-written code ran: FAST JIT POSSIBLE)", v);
}

static void spike_mirror(int prime) {
    void *r = alloc_rx_region(prime);
    if (!r) return;
    vm_address_t alias = 0;
    vm_prot_t cur = 0, max = 0;
    L("remap: vm_remap shared alias");
    kern_return_t kr = vm_remap(mach_task_self(), &alias, REGION, 0, VM_FLAGS_ANYWHERE,
                                mach_task_self(), (vm_address_t)r, FALSE, &cur, &max, VM_INHERIT_NONE);
    L("remap: kr=%d alias=%p cur=%d max=%d", kr, (void *)alias, cur, max);
    if (kr != KERN_SUCCESS) return;
    kr = vm_protect(mach_task_self(), alias, REGION, FALSE, VM_PROT_READ | VM_PROT_WRITE);
    L("remap: vm_protect alias RW kr=%d (%s)", kr, mach_error_string(kr));
    if (kr != KERN_SUCCESS) {
        kr = vm_protect(mach_task_self(), alias, REGION, TRUE, VM_PROT_READ | VM_PROT_WRITE);
        L("remap: raise max to RW kr=%d", kr);
        if (kr == KERN_SUCCESS)
            kr = vm_protect(mach_task_self(), alias, REGION, FALSE, VM_PROT_READ | VM_PROT_WRITE);
        L("remap: retry alias RW kr=%d", kr);
        if (kr != KERN_SUCCESS) return;
    }
    write_via_alias(r, alias);
}

static void spike_memory_entry(int prime) {
    void *r = alloc_rx_region(prime);
    if (!r) return;
    memory_object_size_t size = REGION;
    mach_port_t entry = MACH_PORT_NULL;
    L("entry: mach_make_memory_entry_64 RW on r-x region");
    kern_return_t kr = mach_make_memory_entry_64(mach_task_self(), &size, (memory_object_offset_t)(uintptr_t)r,
                                                 VM_PROT_READ | VM_PROT_WRITE, &entry, MACH_PORT_NULL);
    L("entry: kr=%d (%s)", kr, mach_error_string(kr));
    if (kr != KERN_SUCCESS) return;
    vm_address_t alias = 0;
    kr = vm_map(mach_task_self(), &alias, REGION, 0, VM_FLAGS_ANYWHERE, entry, 0, FALSE,
                VM_PROT_READ | VM_PROT_WRITE, VM_PROT_READ | VM_PROT_WRITE, VM_INHERIT_NONE);
    L("entry: vm_map kr=%d alias=%p", kr, (void *)alias);
    if (kr != KERN_SUCCESS) return;
    write_via_alias(r, alias);
}

static void spike_protect(void) {
    void *r = alloc_rx_region(1);
    if (!r) return;
    L("protect: vm_protect region RW");
    kern_return_t kr = vm_protect(mach_task_self(), (vm_address_t)r, REGION, FALSE, VM_PROT_READ | VM_PROT_WRITE);
    L("protect: kr=%d (%s)", kr, mach_error_string(kr));
    if (kr != KERN_SUCCESS) return;
    L("protect: app writes mov w0,#9");
    memcpy(r, CODE9, CODE_LEN);
    kr = vm_protect(mach_task_self(), (vm_address_t)r, REGION, FALSE, VM_PROT_READ | VM_PROT_EXECUTE);
    L("protect: back to r-x kr=%d; calling", kr);
    L("RESULT: call -> %d (9 = app-written code ran: FAST JIT POSSIBLE)", wi_call_code(r, CODE_LEN));
}

// Rewriting at scale: how many separate debugger writes per second, and does a
// large (64 MB) code cache allocate fine?
static void spike_codecache(void) {
    size_t big = 64u << 20;
    double t = now_s();
    L("cache: debugger allocates 64 MB r-x");
    void *r = wi_dbg_alloc(big, 5);
    L("cache: -> %p in %.3f s", r, now_s() - t);
    if (!r) return;
    // fill a 1 MB staging block with `ret`, push it in one write, run a function at its end
    size_t mb = 1u << 20;
    uint32_t *stage = malloc(mb);
    for (size_t i = 0; i < mb / 4; i++) stage[i] = 0xd65f03c0;
    memcpy((char *)stage + mb - CODE_LEN, CODE42, CODE_LEN);
    t = now_s();
    int ok = wi_dbg_copy((char *)r + big - mb, stage, mb);
    L("cache: 1 MB write ok=%d in %.3f s", ok, now_s() - t);
    L("cache: call end-of-cache -> %d (42 = ok)", wi_call_code((char *)r + big - CODE_LEN, CODE_LEN));
    free(stage);
}

// Make code that returns `v` (mov w0,#v ; ret), v < 65536.
static void make_ret(uint32_t out[2], uint32_t v) {
    out[0] = 0x52800000 | (v << 5);
    out[1] = 0xd65f03c0;
}

static vm_address_t rw_alias(void *r, size_t size) {
    vm_address_t alias = 0;
    vm_prot_t cur = 0, max = 0;
    kern_return_t kr = vm_remap(mach_task_self(), &alias, size, 0, VM_FLAGS_ANYWHERE,
                                mach_task_self(), (vm_address_t)r, FALSE, &cur, &max, VM_INHERIT_NONE);
    if (kr != KERN_SUCCESS) { L("alias: vm_remap kr=%d", kr); return 0; }
    kr = vm_protect(mach_task_self(), alias, size, FALSE, VM_PROT_READ | VM_PROT_WRITE);
    if (kr != KERN_SUCCESS) { L("alias: vm_protect kr=%d", kr); return 0; }
    return alias;
}

// Does one debugger write prime the whole region, or only the page it touched?
// Primes page 0 only, then tries page 0 (expected ok) and page 1.
static void spike_mirror_partial(void) {
    size_t size = 4 * REGION;
    void *r = wi_dbg_alloc(size, 5);
    L("partial: 64 KB r-x at %p; debugger primes page 0 only", r);
    if (!r) return;
    wi_dbg_copy(r, CODE42, CODE_LEN);
    vm_address_t a = rw_alias(r, size);
    if (!a) return;
    uint32_t code[2];
    make_ret(code, 10);
    memcpy((void *)a, code, CODE_LEN);
    L("partial: page 0 app-written -> %d (10 = ok)", wi_call_code(r, CODE_LEN));
    make_ret(code, 11);
    memcpy((char *)a + REGION, code, CODE_LEN);
    L("partial: page 1 (unprimed) app-written, calling...");
    L("RESULT partial: page 1 -> %d (11 = whole region primed by one write)",
      wi_call_code((char *)r + REGION, CODE_LEN));
}

// Scale: 8 MB region primed by ONE bulk debugger write, then the app writes and
// runs code on every page, then rewrites one spot many times (JIT patching rate).
static void spike_mirror_scale(void) {
    size_t size = 8u << 20, pages = size / REGION;
    void *r = wi_dbg_alloc(size, 5);
    L("scale: 8 MB r-x at %p", r);
    if (!r) return;
    void *zero = calloc(1, size);
    double t = now_s();
    int ok = wi_dbg_copy(r, zero, size);
    L("scale: one bulk prime write ok=%d %.2f s", ok, now_s() - t);
    free(zero);
    vm_address_t a = rw_alias(r, size);
    if (!a) return;
    uint32_t code[2];
    size_t good = 0;
    t = now_s();
    for (size_t p = 0; p < pages; p++) {
        make_ret(code, (uint32_t)(p & 0xffff));
        memcpy((char *)a + p * REGION, code, CODE_LEN);
        if (wi_call_code((char *)r + p * REGION, CODE_LEN) == (int)(p & 0xffff)) good++;
        else { L("scale: page %zu returned wrong value", p); break; }
    }
    L("RESULT scale: %zu / %zu pages app-written and ran, %.3f s", good, pages, now_s() - t);
    t = now_s();
    int last = 0;
    for (uint32_t i = 0; i < 100000; i++) {
        make_ret(code, i & 0xffff);
        memcpy((void *)a, code, CODE_LEN);
        last = wi_call_code(r, CODE_LEN);
        if (last != (int)(i & 0xffff)) { L("scale: rewrite %u returned stale %d", i, last); break; }
    }
    double dt = now_s() - t;
    L("RESULT scale: 100000 rewrite+invalidate+call cycles in %.3f s (%.2f us each)", dt, dt / 100000 * 1e6);
}

// Can memory the *app* maps (at a Windows-style image base) become executable?
//   appmap-rx: app maps RW at 0x140000000, app mprotects r-x, debugger writes code, call
//   appmap-rw: app maps RW, app writes code, debugger rewrites same bytes, app mprotects r-x, call
// Then (if that worked) the mirror trick on that page: app writes new code via an RW alias.
static void spike_appmap(int debugger_after_protect) {
    void *want = (void *)0x140000000;
    void *p = mmap(want, REGION, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    L("appmap: mmap hint 0x140000000 -> %p%s", p, p == want ? " (got preferred base)" : "");
    if (p == MAP_FAILED) return;
    if (debugger_after_protect) {
        L("appmap: app mprotect r-x -> %d", mprotect(p, REGION, PROT_READ | PROT_EXEC));
        L("appmap: debugger writes code -> %d", wi_dbg_copy(p, CODE42, CODE_LEN));
    } else {
        memcpy(p, CODE42, CODE_LEN);
        L("appmap: app wrote code; debugger rewrites -> %d", wi_dbg_copy(p, CODE42, CODE_LEN));
        L("appmap: app mprotect r-x -> %d", mprotect(p, REGION, PROT_READ | PROT_EXEC));
    }
    L("appmap: calling");
    L("RESULT appmap: -> %d (42 = app-placed memory can run code)", wi_call_code(p, CODE_LEN));
    vm_address_t a = rw_alias(p, REGION);
    if (!a) return;
    uint32_t code[2];
    make_ret(code, 12);
    memcpy((void *)a, code, CODE_LEN);
    L("appmap: app wrote via alias, calling");
    L("RESULT appmap-mirror: -> %d (12 = fast path works at chosen address)", wi_call_code(p, CODE_LEN));
}

void wi_spike_run_jit(const char *name) {
    L("spike: %s", name);
    if (!strncmp(name, "jitapi", 6)) { wi_jit_run_test(name); return; }   // jitapi, jitapi-grow, jitapi-lazy
    if (!wi_process_is_debugged()) { L("spike: needs a debugger, skipped"); return; }
    if (!strcmp(name, "mirror")) spike_mirror(0);
    else if (!strcmp(name, "mirror-prime")) spike_mirror(1);
    else if (!strcmp(name, "entry")) spike_memory_entry(0);
    else if (!strcmp(name, "entry-prime")) spike_memory_entry(1);
    else if (!strcmp(name, "protect")) spike_protect();
    else if (!strcmp(name, "codecache")) spike_codecache();
    else if (!strcmp(name, "mirror-partial")) spike_mirror_partial();
    else if (!strcmp(name, "mirror-scale")) spike_mirror_scale();
    else if (!strcmp(name, "appmap-rx")) spike_appmap(1);
    else if (!strcmp(name, "appmap-rw")) spike_appmap(0);
    else if (!strcmp(name, "purge")) wi_spike_run_purge();
    else if (!strcmp(name, "purge-pool")) wi_spike_run_purge_pool();
    else if (!strncmp(name, "prime-", 6) || !strncmp(name, "dirty-", 6)) wi_jit_run_test(name);   // prime-bench, prime-modes
    else L("spike: unknown");
}

// ---------------------------------------------------------------- environment

static void *fd_sender(void *arg) {
    int sock = *(int *)arg;
    int p[2];
    if (pipe(p) != 0) return NULL;
    write(p[1], "wineserver-ok", 13);
    close(p[1]);
    char dummy = 'x';
    struct iovec iov = { &dummy, 1 };
    char cbuf[CMSG_SPACE(sizeof(int))];
    struct msghdr msg = { 0 };
    msg.msg_iov = &iov; msg.msg_iovlen = 1;
    msg.msg_control = cbuf; msg.msg_controllen = sizeof(cbuf);
    struct cmsghdr *c = CMSG_FIRSTHDR(&msg);
    c->cmsg_level = SOL_SOCKET; c->cmsg_type = SCM_RIGHTS; c->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(c), &p[0], sizeof(int));
    sendmsg(sock, &msg, 0);
    close(p[0]);
    return NULL;
}

static void env_server_ipc(void) {
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) { L("ipc: socketpair errno=%d", errno); return; }
    pthread_t th;
    pthread_create(&th, NULL, fd_sender, &sv[1]);
    char dummy;
    struct iovec iov = { &dummy, 1 };
    char cbuf[CMSG_SPACE(sizeof(int))];
    struct msghdr msg = { 0 };
    msg.msg_iov = &iov; msg.msg_iovlen = 1;
    msg.msg_control = cbuf; msg.msg_controllen = sizeof(cbuf);
    ssize_t n = recvmsg(sv[0], &msg, 0);
    pthread_join(th, NULL);
    struct cmsghdr *c = CMSG_FIRSTHDR(&msg);
    if (n <= 0 || !c || c->cmsg_type != SCM_RIGHTS) { L("ipc: recvmsg failed errno=%d", errno); return; }
    int fd;
    memcpy(&fd, CMSG_DATA(c), sizeof(int));
    char buf[32] = { 0 };
    read(fd, buf, sizeof(buf) - 1);
    L("ipc: thread + socketpair + SCM_RIGHTS fd passing -> \"%s\"", buf);
    close(fd); close(sv[0]); close(sv[1]);
}

static void env_reservations(void) {
    const unsigned long long gbs[] = { 1, 4, 16, 64, 256, 1024 };
    for (size_t i = 0; i < sizeof(gbs) / sizeof(gbs[0]); i++) {
        size_t sz = (size_t)(gbs[i] << 30);
        void *p = mmap(NULL, sz, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (p == MAP_FAILED) { L("reserve %4llu GB: FAILED errno=%d", gbs[i], errno); continue; }
        L("reserve %4llu GB: ok at %p", gbs[i], p);
        munmap(p, sz);
    }
}

static void env_low_memory(void) {
    const struct mach_header *mh = _dyld_get_image_header(0);
    L("lowmem: main image at %p", (void *)mh);
    const uintptr_t addrs[] = { 0x10000, 0x400000, 0x10000000, 0x7fff0000 };
    for (size_t i = 0; i < 4; i++) {
        void *p = mmap((void *)addrs[i], 0x10000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
        L("lowmem: MAP_FIXED at 0x%lx -> %s (errno=%d)", (unsigned long)addrs[i],
          p == MAP_FAILED ? "FAILED" : "ok", p == MAP_FAILED ? errno : 0);
        if (p != MAP_FAILED) munmap(p, 0x10000);
    }
    vm_address_t a = 0x100000;
    kern_return_t kr = vm_allocate(mach_task_self(), &a, 0x10000, VM_FLAGS_FIXED);
    L("lowmem: vm_allocate fixed 0x100000 -> kr=%d (%s)", kr, mach_error_string(kr));
    void *hint = mmap((void *)0x10000, 0x10000, PROT_READ, MAP_PRIVATE | MAP_ANON, -1, 0);
    L("lowmem: hint 0x10000 (no FIXED) -> %p", hint);
    if (hint != MAP_FAILED) munmap(hint, 0x10000);
}

static void env_page_granularity(void) {
    L("pages: getpagesize=%d vm_page_size=%lu", getpagesize(), (unsigned long)vm_page_size);
    char *p = mmap(NULL, 65536, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    int r = mprotect(p + 4096, 4096, PROT_READ);
    L("pages: mprotect 4 KB inside 16 KB page -> %d errno=%d", r, r ? errno : 0);
    r = mprotect(p + 16384, 16384, PROT_READ);
    L("pages: mprotect aligned 16 KB -> %d", r);
    munmap(p, 65536);
}

static void env_processes(void) {
    char path[1024];
    uint32_t len = sizeof(path);
    _NSGetExecutablePath(path, &len);
    pid_t pid = 0;
    char *argv[] = { path, "-noop", NULL };
    int r = posix_spawn(&pid, path, NULL, NULL, argv, environ);
    L("procs: posix_spawn(self) -> %d (%s) pid=%d", r, strerror(r), pid);
    if (r == 0) { kill(pid, SIGKILL); waitpid(pid, NULL, 0); }
    void *h = dlopen("/usr/lib/libSystem.B.dylib", RTLD_NOW);
    L("procs: dlopen system lib -> %s", h ? "ok" : dlerror());
}

static void env_memory(void) {
    L("mem: os_proc_available_memory = %.0f MB", os_proc_available_memory() / 1048576.0);
    size_t chunk = 256u << 20;
    size_t total = 0;
    for (int i = 0; i < 40; i++) {        // up to 10 GB
        char *p = mmap(NULL, chunk, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (p == MAP_FAILED) { L("mem: mmap failed at %zu MB", total >> 20); break; }
        L("mem: touching %zu MB (available %.0f MB)", (total + chunk) >> 20, os_proc_available_memory() / 1048576.0);
        for (size_t o = 0; o < chunk; o += 16384) p[o] = (char)o;   // not freed on purpose
        total += chunk;
    }
    L("mem: touched %zu MB total without being killed", total >> 20);
}

void wi_spike_run_env(void) {
    L("env: start");
    env_page_granularity();
    env_reservations();
    env_low_memory();
    env_server_ipc();
    env_processes();
    env_memory();   // last: may get the app killed by jetsam
    L("env: done");
}
