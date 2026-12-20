// Host test (macOS arm64) for vendor/wine/dlls/ntdll/unix/winios.c: the host hook
// table, the primed-range list, and prime/unprime with a Mac stand-in for wi_jit.
// Run: tests/ntdll-winios/run.sh
#include <assert.h>
#include <errno.h>
#include <libkern/OSCacheControl.h>
#include <mach/mach.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include "wine/winios_host.h"

typedef int BOOL;
extern int __wine_winios_set_host_hooks(const struct winios_host_hooks *);
extern void winios_init(uintptr_t page_size);
extern BOOL winios_exec_is_primed(const void *);
extern BOOL winios_exec_any_primed(const void *, const void *);
extern BOOL winios_exec_all_primed(const void *, const void *);
extern void winios_exec_add(void *, void *);
extern void winios_exec_remove(void *, void *);
extern void *winios_prime(void *, size_t, const char *);
extern void winios_prime_done(void *, size_t);
extern void winios_exec_forget(void *, void *);
extern void *winios_alias_for(const void *);
extern uintptr_t winios_exec_limit(void);
extern BOOL winios_jit_available(void);

// ---- stubs for what winios.c uses from the rest of ntdll.so ----
void *anon_mmap_fixed(void *start, size_t size, int prot, int flags) {
    return mmap(start, size, prot, MAP_PRIVATE | MAP_ANON | MAP_FIXED | flags, -1, 0);
}
void *anon_mmap_alloc(size_t size, int prot) { return mmap(NULL, size, prot, MAP_PRIVATE | MAP_ANON, -1, 0); }
unsigned char __wine_dbg_get_channel_flags(void *ch) { (void)ch; return 0; }
int __wine_dbg_header(int cls, void *ch, const char *fn) { (void)cls; (void)ch; (void)fn; return 0; }
int __wine_dbg_output(const char *s) { return fputs(s, stderr); }
const char *__wine_dbg_strdup(const char *s) { return s; }

static int failures, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static const size_t PG = 16384;

// ---- a Mac stand-in for wi_jit_make_executable_at: move-and-copy, r-x + RW alias ----
static int make_exec_calls, release_calls, flush_calls, available = 1;
static char last_log[1024];
static void *h_make_exec(void *addr, size_t len) {
    make_exec_calls++;
    if (!available) return NULL;
    void *copy = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    memcpy(copy, addr, len);  // caller made it readable
    if (mmap(addr, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0) != addr) return NULL;
    vm_address_t alias = 0; vm_prot_t cur, max;
    if (vm_remap(mach_task_self(), &alias, len, 0, VM_FLAGS_ANYWHERE, mach_task_self(), (vm_address_t)addr,
                 FALSE, &cur, &max, VM_INHERIT_NONE)) return NULL;
    memcpy((void *)alias, copy, len);
    munmap(copy, len);
    if (mprotect(addr, len, PROT_READ | PROT_EXEC)) return NULL;
    if (mprotect((void *)alias, len, PROT_READ | PROT_WRITE)) return NULL;
    return (void *)alias;
}
static void *last_alias; static size_t last_len;
static void *h_make_exec_track(void *a, size_t n) { last_alias = h_make_exec(a, n); last_len = n; return last_alias; }
static int h_release(void *addr) { (void)addr; release_calls++; if (last_alias) munmap(last_alias, last_len); last_alias = NULL; return 1; }
static void h_flush(void *rx, size_t n) { flush_calls++; sys_icache_invalidate(rx, n); }
static int h_available(void) { return available; }
static void h_log(int lvl, const char *m) { (void)lvl; snprintf(last_log, sizeof last_log, "%s", m); }
static const char *h_err(void) { return "stand-in error"; }

// ---- model for the range list fuzz ----
#define NPAGES 256
static unsigned char model[NPAGES];
static char *fuzz_base;

static void check_model(void) {
    for (int i = 0; i < NPAGES; i++) {
        BOOL p = winios_exec_is_primed(fuzz_base + i * PG);
        if (p != model[i]) { CHECK(0, "page %d primed %d model %d", i, p, model[i]); return; }
    }
    for (int t = 0; t < 20; t++) {
        int a = rand() % NPAGES, b = a + 1 + rand() % (NPAGES - a);
        int any = 0, all = 1;
        for (int i = a; i < b; i++) { any |= model[i]; all &= model[i]; }
        if (!!winios_exec_any_primed(fuzz_base + a * PG, fuzz_base + b * PG) != any) { CHECK(0, "any %d-%d", a, b); return; }
        if (!!winios_exec_all_primed(fuzz_base + a * PG, fuzz_base + b * PG) != all) { CHECK(0, "all %d-%d", a, b); return; }
    }
}

int main(void) {
    struct winios_host_hooks h = {0};
    printf("== host hooks table\n");
    CHECK(__wine_winios_set_host_hooks(NULL) == -1, "NULL accepted");
    h.size = sizeof h; h.version = WINIOS_HOST_HOOKS_VERSION;
    CHECK(__wine_winios_set_host_hooks(&h) == -1, "missing required hooks accepted");
    h.jit_make_executable_at = h_make_exec_track; h.jit_release_alias = h_release; h.jit_flush = h_flush;
    h.version = 99;
    CHECK(__wine_winios_set_host_hooks(&h) == -1, "bad version accepted");
    h.version = WINIOS_HOST_HOOKS_VERSION; h.size = 8;
    CHECK(__wine_winios_set_host_hooks(&h) == -1, "short size accepted");
    h.size = sizeof h; h.jit_alloc = (void *)1;
    CHECK(__wine_winios_set_host_hooks(&h) == -1, "jit_alloc without jit_free accepted");
    h.jit_alloc = NULL; h.jit_available = h_available; h.log = h_log; h.jit_error = h_err;
    h.version = 1; h.size = WINIOS_HOST_HOOKS_V1_SIZE;
    CHECK(__wine_winios_set_host_hooks(&h) == 0, "v1 table refused");
    h.version = 2; h.size = WINIOS_HOST_HOOKS_V1_SIZE;
    CHECK(__wine_winios_set_host_hooks(&h) == -1, "short v2 table accepted");
    h.size = sizeof h; h.exec_address_limit = 0x7000000000;
    CHECK(__wine_winios_set_host_hooks(&h) == 0, "valid table refused");
    winios_init(PG);
    CHECK(__wine_winios_set_host_hooks(&h) == -2, "set after start accepted");
    CHECK(winios_jit_available(), "jit not available");
    CHECK(winios_exec_limit() == 0x7000000000, "exec limit");

    printf("== primed range list (fuzz vs model)\n");
    fuzz_base = (char *)0x300000000;  // never dereferenced
    srand(1);
    for (int op = 0; op < 20000; op++) {
        int a = rand() % NPAGES, n = 1 + rand() % 16; if (a + n > NPAGES) n = NPAGES - a;
        if (rand() & 1) { winios_exec_add(fuzz_base + a * PG, fuzz_base + (a + n) * PG); memset(model + a, 1, n); }
        else { winios_exec_remove(fuzz_base + a * PG, fuzz_base + (a + n) * PG); memset(model + a, 0, n); }
        if (op % 97 == 0) check_model();
        if (failures) break;
    }
    check_model();
    winios_exec_remove(fuzz_base, fuzz_base + NPAGES * PG);
    memset(model, 0, sizeof model);
    check_model();

    printf("== prime touched pages (move-and-copy), write code through the alias, run it\n");
    char *mem = mmap(NULL, 4 * PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    for (size_t i = 0; i < 4 * PG; i++) mem[i] = (char)(i * 7);
    void *alias = winios_prime(mem + PG, 2 * PG, "test");
    CHECK(alias != NULL, "prime failed: %s", last_log);
    CHECK(winios_exec_is_primed(mem + PG) && winios_exec_is_primed(mem + 2 * PG), "not recorded");
    CHECK(!winios_exec_is_primed(mem) && !winios_exec_is_primed(mem + 3 * PG), "neighbours recorded");
    int same = 1; for (size_t i = PG; i < 3 * PG; i++) same &= mem[i] == (char)(i * 7);
    CHECK(same, "contents not preserved");
    static const unsigned int code[] = { 0x52800540 /* mov w0,#42 */, 0xd65f03c0 /* ret */ };
    memcpy((char *)alias + 100 * 4, code, sizeof code);
    winios_prime_done(mem + PG, 2 * PG);
    CHECK(release_calls == 0 && flush_calls == 1, "done: release %d flush %d", release_calls, flush_calls);
    CHECK(winios_alias_for(mem + PG + 400) == (char *)alias + 400, "alias kept");
    CHECK(winios_alias_for(mem) == NULL, "alias for unprimed page");
    int (*fn)(void) = (int (*)(void))(mem + PG + 400);
    CHECK(fn() == 42, "code didn't run");

    printf("== forget: primed pages unmapped, alias released\n");
    void *saved_alias = last_alias;
    winios_exec_forget(mem + PG, mem + 2 * PG);
    CHECK(release_calls == 1, "release %d", release_calls);
    CHECK(!winios_exec_is_primed(mem + PG) && winios_exec_is_primed(mem + 2 * PG), "list after forget");
    CHECK(winios_alias_for(mem + 2 * PG) == NULL, "alias of the rest released too");
    CHECK(mmap(mem + PG, PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0) == mem + PG, "remap");
    (void)saved_alias;

    printf("== prime written data (VirtualProtect PAGE_EXECUTE_READ on written data)\n");
    memcpy(mem + PG + 400, code, sizeof code);
    mem[PG + 5] = 1;
    alias = winios_prime(mem + PG, PG, "reprime");
    CHECK(alias != NULL, "reprime failed");
    winios_prime_done(mem + PG, PG);
    CHECK(fn() == 42 && mem[PG + 5] == 1, "primed contents/exec");
    CHECK(winios_exec_all_primed(mem + PG, mem + 3 * PG), "ranges not merged");

    printf("== failure path: hook refuses\n");
    available = 0;
    CHECK(!winios_jit_available(), "available");
    CHECK(winios_prime(mem + 3 * PG, PG, "denied") == NULL, "prime succeeded without JIT");
    CHECK(strstr(last_log, "stand-in error") != NULL, "error not logged: %s", last_log);
    CHECK(!winios_exec_is_primed(mem + 3 * PG), "failed prime recorded");

    printf("%s: %d checks, %d failures\n", failures ? "FAILED" : "PASSED", checks, failures);
    return failures != 0;
}
