// Host test (macOS arm64) of the signed-code part of dlls/ntdll/unix/winios.c (branch
// winios/m3-signed), driven by the real app-side implementation (App/Runtime/wi_signed.c)
// and real code dylibs: hook table versions, lookup validation, signed range tracking,
// recovery when mapping fails, and replacing signed pages with primed copies.
// Run: tests/signed-dlls/run.sh
#include <errno.h>
#include <fcntl.h>
#include <libkern/OSCacheControl.h>
#include <mach/mach.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "wine/winios_host.h"
#include "wi_signed.h"

typedef int BOOL;
extern void winios_init(uintptr_t page_size);
extern BOOL winios_exec_is_primed(const void *);
extern BOOL winios_exec_all_primed(const void *, const void *);
extern BOOL winios_exec_any_signed(const void *, const void *);
extern void winios_exec_forget(void *, void *);
extern void *winios_alias_for(const void *);
extern BOOL winios_signed_find(const char *name, int fd, BOOL ec_view, struct winios_signed_image *image);
extern BOOL winios_signed_map(const struct winios_signed_image *image, void *base);
extern BOOL winios_unsign(void *start, void *end);

// ---- what winios.c uses from the rest of ntdll.so ----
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

// ---- Mac stand-in for wi_jit (as in tests/ntdll-winios/test.c): fresh pages -> r-x + RW alias ----
static int available = 1, prime_calls;
static char last_log[1024];
static void *h_make_exec(void *addr, size_t len) {
    prime_calls++;
    if (!available) return NULL;
    void *copy = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    memcpy(copy, addr, len);
    if (mmap(addr, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0) != addr) return NULL;
    vm_address_t alias = 0;
    vm_prot_t cur, max;
    if (vm_remap(mach_task_self(), &alias, len, 0, VM_FLAGS_ANYWHERE, mach_task_self(), (vm_address_t)addr,
                 FALSE, &cur, &max, VM_INHERIT_NONE)) return NULL;
    memcpy((void *)alias, copy, len);
    munmap(copy, len);
    if (mprotect(addr, len, PROT_READ | PROT_EXEC)) return NULL;
    if (mprotect((void *)alias, len, PROT_READ | PROT_WRITE)) return NULL;
    return (void *)alias;
}
static int h_release(void *addr) { (void)addr; return 1; }
static void h_flush(void *rx, size_t n) { sys_icache_invalidate(rx, n); }
static int h_available(void) { return available; }
static void h_log(int lvl, const char *m) { (void)lvl; snprintf(last_log, sizeof last_log, "%s", m); }
static const char *h_err(void) { return "stand-in error"; }

// ---- the signed hooks: the app's, with switchable sabotage ----
static enum { GOOD, UNALIGNED, OVERLAP, TOO_MANY, BAD_BASE, MAP_FAILS } mode;
static int t_find(struct winios_signed_image *image) {
    if (!wi_signed_find(image)) return 0;
    switch (mode) {
    case UNALIGNED: image->ranges[0].size += 0x1000; break;
    case OVERLAP:   image->ranges[1] = image->ranges[0]; if (image->count < 2) image->count = 2; break;
    case TOO_MANY:  image->count = WINIOS_SIGNED_MAX_RANGES + 1; break;
    case BAD_BASE:  image->base = (void *)0x7800001000; break;
    default: break;
    }
    return 1;
}
static int t_map(const struct winios_signed_image *image, void *base) {
    if (mode == MAP_FAILS) {
        // half done, then give up: ntdll has to clean up
        struct winios_signed_image part = *image;
        part.count = 1;
        wi_signed_map(&part, base);
        return 0;
    }
    return wi_signed_map(image, base);
}

static int readable_zero(const char *p, size_t n) { for (size_t i = 0; i < n; i += 256) if (p[i]) return 0; return 1; }

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: %s <code dir> <pe dir>\n", argv[0]); return 2; }
    char path[1200];
    setvbuf(stdout, NULL, _IONBF, 0);
    snprintf(path, sizeof path, "%s/kernel32.dll", argv[2]);
    int fd = open(path, O_RDONLY);
    if (fd < 0) { printf("winios_test: no kernel32.dll in %s, skipped\n", argv[2]); return 0; }
    if (wi_signed_init(argv[1]) <= 0) { printf("FAIL: wi_signed_init: %s\n", wi_signed_error()); return 1; }

    printf("== host hooks table: v1, v2 and v3\n");
    struct winios_host_hooks h = {0};
    h.jit_make_executable_at = h_make_exec; h.jit_release_alias = h_release; h.jit_flush = h_flush;
    h.jit_available = h_available; h.log = h_log; h.jit_error = h_err;
    h.version = 1; h.size = WINIOS_HOST_HOOKS_V1_SIZE;
    CHECK(__wine_winios_set_host_hooks(&h) == 0, "v1 table refused");
    h.version = 2; h.size = WINIOS_HOST_HOOKS_V1_SIZE;
    CHECK(__wine_winios_set_host_hooks(&h) == -1, "short v2 table accepted");
    h.size = WINIOS_HOST_HOOKS_V2_SIZE;
    CHECK(__wine_winios_set_host_hooks(&h) == 0, "v2 table (as built against the v2 header) refused");
    h.signed_image_find = t_find; h.signed_image_map = t_map;   // garbage beyond a v2 table is ignored
    h.size = sizeof h;
    CHECK(__wine_winios_set_host_hooks(&h) == 0, "v2 table with a bigger size refused");
    h.version = 3; h.size = WINIOS_HOST_HOOKS_V2_SIZE;
    CHECK(__wine_winios_set_host_hooks(&h) == -1, "short v3 table accepted");
    h.size = sizeof h; h.signed_image_map = NULL;
    CHECK(__wine_winios_set_host_hooks(&h) == -1, "v3 table with only signed_image_find accepted");
    h.signed_image_find = NULL;
    CHECK(__wine_winios_set_host_hooks(&h) == 0, "v3 table without signed hooks refused");
    h.version = 4;
    CHECK(__wine_winios_set_host_hooks(&h) == -1, "v4 table accepted");

    // a v2 table: no signed code, whatever follows it in memory
    struct winios_signed_image img;
    h.version = 2; h.signed_image_find = t_find; h.signed_image_map = t_map;
    CHECK(__wine_winios_set_host_hooks(&h) == 0, "v2 table refused");
    CHECK(!winios_signed_find("kernel32.dll", fd, 0, &img), "signed hooks of a v2 table used");

    h.version = 3;
    CHECK(__wine_winios_set_host_hooks(&h) == 0, "v3 table refused");
    winios_init(PG);
    CHECK(strstr(last_log, "host hooks v3") && strstr(last_log, "signed code yes"), "init log: %s", last_log);
    CHECK(__wine_winios_set_host_hooks(&h) == -2, "set after start accepted");

    printf("== lookup: answers of the host are validated\n");
    static const char *const names[] = { "", "unaligned range", "overlapping ranges", "too many ranges", "unaligned base" };
    for (mode = UNALIGNED; mode <= BAD_BASE; mode++) {
        last_log[0] = 0;
        CHECK(!winios_signed_find("kernel32.dll", fd, 0, &img), "%s accepted", names[mode]);
        CHECK(strstr(last_log, "invalid ranges") != NULL, "%s not logged: %s", names[mode], last_log);
    }
    mode = GOOD;
    CHECK(winios_signed_find("kernel32.dll", fd, 0, &img), "kernel32.dll not found");
    CHECK(img.count && (img.flags & WINIOS_SIGNED_ALL_CODE) && !img.base, "count %u flags %#x base %p", img.count, img.flags, img.base);
    struct winios_signed_image ec;
    CHECK(winios_signed_find("kernel32.dll", fd, 1, &ec) && ec.view == WINIOS_SIGNED_VIEW_EC, "EC view not found");
    size_t first = img.ranges[0].rva, last_end = img.ranges[img.count - 1].rva + img.ranges[img.count - 1].size;
    size_t view = last_end + 16 * PG;

    printf("== map: recorded as executable and signed, no alias\n");
    char *base = mmap(NULL, view, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    CHECK(winios_signed_map(&img, base), "map failed: %s", last_log);
    CHECK(strstr(last_log, "signed code: kernel32.dll") != NULL, "map log: %s", last_log);
    for (unsigned i = 0; i < img.count; i++) {
        char *s = base + img.ranges[i].rva, *e = s + img.ranges[i].size;
        CHECK(winios_exec_all_primed(s, e), "range %u not executable in the list", i);
        CHECK(winios_exec_any_signed(s, s + PG) && winios_exec_any_signed(e - PG, e), "range %u not signed in the list", i);
        CHECK(!winios_alias_for(s), "signed range %u has an alias", i);
    }
    CHECK(!winios_exec_is_primed(base) && !winios_exec_any_signed(base, base + first), "header pages recorded");
    CHECK(!winios_exec_any_signed(base + last_end, base + view), "pages after the code recorded");
    CHECK(prime_calls == 0, "mapping signed code primed something");
    unsigned insn;
    memcpy(&insn, base + first, 4);
    CHECK(insn != 0, "no code at the start of .text");

    printf("== a signed page that must become writable is replaced with a primed copy\n");
    char *page = base + first + 2 * PG;
    char *saved = malloc(3 * PG);
    memcpy(saved, page - PG, 3 * PG);
    CHECK(winios_unsign(page, page + PG), "unsign failed: %s", last_log);
    CHECK(prime_calls == 1, "prime calls %d", prime_calls);
    CHECK(!winios_exec_any_signed(page, page + PG), "still signed");
    CHECK(winios_exec_is_primed(page), "not primed");
    CHECK(winios_exec_any_signed(page - PG, page) && winios_exec_any_signed(page + PG, page + 2 * PG), "neighbours lost");
    CHECK(!memcmp(saved, page - PG, 3 * PG), "contents changed");
    char *alias = winios_alias_for(page + 100);
    CHECK(alias != NULL, "no alias");
    if (alias) {
        static const unsigned int code[] = { 0x52800540 /* mov w0,#42 */, 0xd65f03c0 /* ret */ };
        memcpy(alias, code, sizeof code);
        sys_icache_invalidate(page + 100, sizeof code);
        CHECK(((int (*)(void))(page + 100))() == 42, "patched code didn't run");
    }
    // an already replaced page, and a range with nothing signed: nothing to do
    CHECK(winios_unsign(page, page + PG) && prime_calls == 1, "second unsign primed again");
    CHECK(winios_unsign(base, base + PG) && prime_calls == 1, "unsign of a data page");

    printf("== without the debugger a signed page can't be replaced\n");
    available = 0;
    char *page2 = base + first + 4 * PG;
    memcpy(saved, page2, PG);
    CHECK(!winios_unsign(page2, page2 + PG), "unsign without JIT succeeded");
    CHECK(winios_exec_any_signed(page2, page2 + PG) && !memcmp(saved, page2, PG), "page not left signed and intact");
    available = 1;

    printf("== unmap: signed pages are unmapped and forgotten\n");
    winios_exec_forget(base, base + view);
    CHECK(!winios_exec_any_signed(base, base + view) && !winios_exec_is_primed(base + first), "still listed");
    CHECK(!winios_alias_for(page), "alias kept");
    CHECK(mmap(base + first, last_end - first, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0) == base + first, "remap");
    CHECK(readable_zero(base + first, last_end - first), "old contents still there");

    printf("== map failure: ranges become fresh anonymous memory again\n");
    mode = MAP_FAILS;
    memset(base + first, 0x5a, PG);   // pretend something else is there: must not survive either
    CHECK(!winios_signed_map(&img, base), "failed map reported as success");
    CHECK(strstr(last_log, "failed") != NULL, "failure not logged: %s", last_log);
    CHECK(!winios_exec_is_primed(base + first) && !winios_exec_any_signed(base, base + view), "failed map recorded");
    CHECK(readable_zero(base + first, last_end - first), "ranges not reset");
    base[first] = 1;   // writable again
    mode = GOOD;
    CHECK(winios_signed_map(&ec, base), "map after a failed map");
    winios_exec_forget(base, base + view);

    free(saved);
    close(fd);
    printf("%s: %d checks, %d failures\n", failures ? "FAILED" : "PASSED", checks, failures);
    return failures != 0;
}
