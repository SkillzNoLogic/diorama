// Host test (macOS arm64) for the WiniOS box64ec port, built by run.sh against
// Box64's real src/custommem.c compiled with -DBOX64EC -DBOX64_JIT_DUALMAP.
//
// Part A, dual-mapped JIT memory: the dynarec chunk provider below plays
// __wine_winios_jit_alloc: one region mapped r-x (max protection r-x: it can never
// become writable) plus an rw- alias (max rw-: never executable) made with
// mach_vm_remap, rw = rx + constant delta. Box64's allocator (AllocDynarecMap,
// FreeDynarecMap, FindDynablockFromNativeAddress, its blocklist_t/blockmark_t
// metadata) runs on top; blocks are laid out as dynarec_native.c does, code is
// written through JITRW() and run at the RX address, the jmpnext stub is emitted
// by the real CreateJmpNext. Any store through the RX view faults (test dies).
//
// Part B, 16 KB host pages: Box64EC's mixed-page code protection. A fake "Wine"
// keeps 4 KB protections and applies their union to each real 16 KB host page of
// the Mac (as dlls/ntdll/unix/virtual.c does on iOS). Guest code writes are caught
// by a SIGBUS/SIGSEGV handler doing what box64ec_exception.c handle_smc_write does.
#include <assert.h>
#include <dlfcn.h>
#include <libkern/OSCacheControl.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include "debug.h"
#include "env.h"
#include "box64context.h"
#include "custommem.h"
#include "os.h"
#include "dynablock.h"
#include "dynablock_private.h"
#define JMPNEXT_SIZE (4 * sizeof(void*))   // dynarec_arch.h, ARM64

void CreateJmpNext(void* addr, void* next);

static int failures = 0;
#define CHECK(c, ...) do { if (!(c)) { ++failures; printf("FAIL %s:%d: %s: ", __FILE__, __LINE__, #c); printf(__VA_ARGS__); printf("\n"); } } while (0)

// ---------------------------------------------------------------- globals Box64 expects
uintptr_t box64_pagesize = 16384;
int box64_is32bits = 0, box64_isAddressSpace32 = 0, box64_mapclean = 1, box64_unittest_mode = 1, box64_wine = 1;
box64env_t box64env = {0};
static box64context_t ctx;
box64context_t* my_context = &ctx;
void* __libc_calloc(size_t n, size_t s) { return calloc(n, s); }
void __libc_free(void* p) { free(p); }
void* __libc_realloc(void* p, size_t s) { return realloc(p, s); }
void enter_critical_section(void) {}
void leave_critical_section(void) {}
int GetTID(void) { return (int)pthread_mach_thread_np(pthread_self()); }
void ShowNativeBT(int l) { (void)l; }
void PrintfFtrace(int prefix, const char* fmt, ...) { va_list a; va_start(a, fmt); vprintf(fmt, a); va_end(a); (void)prefix; }
mmaplist_t* GetMmaplistByAddr(uintptr_t a) { (void)a; return NULL; }
int ApplyRelocs(dynablock_t* b, intptr_t d, intptr_t dm, uintptr_t s) { (void)b; (void)d; (void)dm; (void)s; return 0; }
int RelocsHaveCancel(dynablock_t* b) { (void)b; return 0; }
uintptr_t RelocGetNext(void) { return 0; }
void DeferFreeDynablockClearRange(void* a, size_t s) { (void)a; (void)s; }
int arm64_lock_inc(volatile void* p) { return __atomic_fetch_add((uint32_t*)p, 1, __ATOMIC_SEQ_CST); }
int arm64_lock_decifnot0(volatile void* p) { uint32_t v = *(volatile uint32_t*)p; while (v && !__atomic_compare_exchange_n((uint32_t*)p, &v, v - 1, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) ; return v; }
void arm64_lock_store_dd(void* p, uint64_t v) { __atomic_store_n((uint64_t*)p, v, __ATOMIC_SEQ_CST); }
void* arm64_lock_storeifref(void* p, void* val, void* ref) { void* r = ref; return __atomic_compare_exchange_n((void**)p, &r, val, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST) ? val : r; }
void* arm64_lock_storeifref2(void* p, void* val, void* ref) { void* r = ref; __atomic_compare_exchange_n((void**)p, &r, val, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); return r; }
// native_next: the jump table's default target; like arm64_next.S, 8 zero bytes precede it (getDB reads them)
__asm__(".text\n.p2align 4\n.quad 0\n.globl _arm64_next\n_arm64_next:\n ret\n");

// dynablock invalidations seen by cleanDBFromAddressRange (custommem.c)
static volatile int marked = 0;   // volatile: changed by the fault handler behind a plain store
void MarkRangeDynablock(dynablock_t* db, uintptr_t a, uintptr_t s) { (void)db; (void)a; (void)s; ++marked; }
void MarkCRCRangeDynablock(dynablock_t* db, uintptr_t a, uintptr_t s) { (void)db; (void)a; (void)s; ++marked; }
int FreeRangeDynablock(dynablock_t* db, uintptr_t a, uintptr_t s) { (void)db; (void)a; (void)s; ++marked; return 0; }

void ClearCache(void* start, size_t len) { sys_icache_invalidate(start, len); }
void* InternalMmap(void* addr, unsigned long len, int prot, int flags, int fd, ssize_t off) { return mmap(addr, len, prot, flags, fd, off); }
int InternalMunmap(void* addr, unsigned long len) { return munmap(addr, len); }

// ---------------------------------------------------------------- A: __wine_winios_jit_alloc stand-in
#define POOL_SIZE (64u << 20)
static uintptr_t pool_rx, pool_rw, pool_used;
intptr_t box64_jit_rw_delta;    // defined by os_wine.c in box64ec.dll
static int unwind_calls, unwind_bad;

static void pool_init(void)
{
    mach_vm_address_t rx = 0, rw = 0;
    vm_prot_t cur, max;
    kern_return_t kr = mach_vm_allocate(mach_task_self(), &rx, POOL_SIZE, VM_FLAGS_ANYWHERE);
    assert(kr == KERN_SUCCESS);
    kr = mach_vm_remap(mach_task_self(), &rw, POOL_SIZE, 0, VM_FLAGS_ANYWHERE, mach_task_self(), rx, FALSE, &cur, &max, VM_INHERIT_NONE);
    assert(kr == KERN_SUCCESS);
    // rx: r-x now and forever; rw: rw- and never executable
    kr = mach_vm_protect(mach_task_self(), rx, POOL_SIZE, TRUE, VM_PROT_READ | VM_PROT_EXECUTE);
    assert(kr == KERN_SUCCESS);
    kr = mach_vm_protect(mach_task_self(), rx, POOL_SIZE, FALSE, VM_PROT_READ | VM_PROT_EXECUTE);
    assert(kr == KERN_SUCCESS);
    kr = mach_vm_protect(mach_task_self(), rw, POOL_SIZE, TRUE, VM_PROT_READ | VM_PROT_WRITE);
    assert(kr == KERN_SUCCESS);
    pool_rx = rx; pool_rw = rw;
    box64_jit_rw_delta = (intptr_t)(rw - rx);
    printf("pool: rx %p (r-x, max r-x), rw %p (rw-, max rw-), delta 0x%llx\n", (void*)rx, (void*)rw, (long long)box64_jit_rw_delta);
}

void* InternalMmapDynarec(size_t length, void** rw)
{
    length = (length + 16383) & ~(size_t)16383;
    if (pool_used + length > POOL_SIZE) { *rw = MAP_FAILED; return MAP_FAILED; }
    void* rx = (void*)(pool_rx + pool_used);
    *rw = (void*)(pool_rw + pool_used);
    pool_used += length;
    return rx;
}
int InternalMunmapDynarec(void* rx, size_t len) { (void)rx; (void)len; return 0; }
int RegisterDynarecUnwind(void* code, size_t size, box64ec_dynarec_unwind_t* unwind, void** table)
{
    ++unwind_calls;
    // the code range must be RX, the tables are written at their RW address inside the chunk
    if ((uintptr_t)code < pool_rx || (uintptr_t)code >= pool_rx + POOL_SIZE) ++unwind_bad;
    if ((uintptr_t)unwind < (uintptr_t)code + box64_jit_rw_delta || (uintptr_t)unwind >= (uintptr_t)code + box64_jit_rw_delta + size) ++unwind_bad;
    memset(unwind, 0, sizeof(*unwind));  // must not fault: RW
    *table = NULL;
    return 1;
}
void UnregisterDynarecUnwind(void* t) { (void)t; }

static int in_rx(void* p) { return (uintptr_t)p >= pool_rx && (uintptr_t)p < pool_rx + POOL_SIZE; }

// a block as dynarec_native.c lays it out: [dynablock_t*][code][jmpnext: dynablock_t*, stub, target][dynablock_t]
static uint64_t jmpnext_target(void) { return 0x5a5a; }
typedef struct { void* rx; dynablock_t* db; uint32_t value; } tblock_t;

static int make_block(tblock_t* t, uint32_t value, size_t code_words)
{
    size_t code = (code_words * 4 + 7) & ~(size_t)7;
    size_t total = sizeof(void*) + code + JMPNEXT_SIZE + sizeof(dynablock_t);
    uint8_t* rx = (uint8_t*)AllocDynarecMap(0x401000, total, 1);
    if (!rx) return 0;
    CHECK(in_rx(rx), "AllocDynarecMap returned %p, not in the RX pool", rx);
    uint8_t* w = JITRW(rx);
    dynablock_t* db = (dynablock_t*)(w + sizeof(void*) + code + JMPNEXT_SIZE);
    memset(db, 0, sizeof(*db));
    db->actual_block = rx;
    db->block = rx + sizeof(void*);
    db->jmpnext = rx + sizeof(void*) + code + sizeof(void*);
    db->size = (int)total;
    *(dynablock_t**)w = db;
    // code: movz w0, #value; nops; ret
    uint32_t* c = (uint32_t*)(w + sizeof(void*));
    c[0] = 0x52800000u | ((value & 0xffff) << 5);
    for (size_t i = 1; i + 1 < code_words; ++i) c[i] = 0xd503201fu;
    c[code_words - 1] = 0xd65f03c0u;
    // jmpnext: self pointer, LDR x2/BR x2 stub (real CreateJmpNext, PC-relative), target
    uint8_t* next = w + sizeof(void*) + code;
    *(dynablock_t**)next = db;
    void** target = (void**)(next + JMPNEXT_SIZE - sizeof(void*));
    *target = (void*)jmpnext_target;
    CreateJmpNext(next + sizeof(void*), target);
    ClearCache(db->block, code + JMPNEXT_SIZE);
    t->rx = rx; t->db = db; t->value = value & 0xffff;
    return 1;
}

static void part_a(void)
{
    pool_init();
    enum { N = 6000 };
    static tblock_t b[N];
    for (int i = 0; i < N; ++i)
        CHECK(make_block(&b[i], (uint32_t)i * 7, 4 + (i % 97)), "alloc %d", i);
    printf("A: %d blocks in %zu KB of pool (%d chunks, unwind registered %d times)\n", N, (size_t)(pool_used >> 10), unwind_calls, unwind_calls);
    CHECK(unwind_calls >= 2 && !unwind_bad, "unwind registration: %d calls, %d with wrong views", unwind_calls, unwind_bad);
    int ran = 0;
    for (int i = 0; i < N; ++i) {
        uint32_t (*fn)(void) = (uint32_t (*)(void))b[i].db->block;
        uint64_t (*jn)(void) = (uint64_t (*)(void))b[i].db->jmpnext;
        CHECK(fn() == b[i].value, "block %d returned %u", i, fn());
        CHECK(jn() == 0x5a5a, "jmpnext %d", i);
        // PC -> dynablock: rbt_dynmem keyed on RX, marks walked through RW, RW dynablock_t* back
        CHECK(FindDynablockFromNativeAddress((uint8_t*)b[i].db->block + 4) == b[i].db, "lookup %d", i);
        CHECK(*(dynablock_t**)((uint8_t*)b[i].db->jmpnext - sizeof(void*)) == b[i].db, "self ptr via RX %d", i);
        ++ran;
    }
    // runtime patch as dynablock.c/box64ec_exception.c do: write at JITRW(pc), flush at pc
    for (int i = 0; i < N; i += 3) {
        uint32_t* pc = (uint32_t*)b[i].db->block;
        *(uint32_t*)JITRW(pc) = 0x52800000u | (0x77u << 5);
        ClearCache(pc, 4);
        CHECK(((uint32_t (*)(void))pc)() == 0x77, "patched %d", i);
    }
    // free every other block, reallocate (coalescing through the RW marks), all still valid
    for (int i = 0; i < N; i += 2) { FreeDynarecMap((uintptr_t)b[i].rx); b[i].rx = NULL; }
    CHECK(FindDynablockFromNativeAddress((uint8_t*)b[0].db->block + 4) == NULL, "freed block still found");
    size_t used = pool_used;
    for (int i = 0; i < N; i += 2) CHECK(make_block(&b[i], (uint32_t)i + 1, 4 + (i % 53)), "realloc %d", i);
    CHECK(pool_used == used, "reallocation took new chunks (%zu -> %zu KB)", used >> 10, (size_t)pool_used >> 10);
    for (int i = 0; i < N; ++i) {
        uint32_t want = (i % 2 == 0) ? (uint32_t)i + 1 : ((i % 3 == 0) ? 0x77 : (uint32_t)i * 7) & 0xffff;
        CHECK(((uint32_t (*)(void))b[i].db->block)() == want, "after realloc %d", i);
        CHECK(FindDynablockFromNativeAddress(b[i].db->block) == b[i].db, "lookup after realloc %d", i);
    }
    // oversized block (> one 2 MB chunk)
    tblock_t big;
    CHECK(make_block(&big, 4242, (3u << 20) / 4), "3 MB block");
    CHECK(((uint32_t (*)(void))big.db->block)() == 4242, "3 MB block run");
    printf("A: ran %d blocks + jmpnext stubs at RX, patched %d via RW, freed/reallocated %d\n", ran, (N + 2) / 3, N / 2);
    // negative controls: a store through the RX view, or a jump into the RW view, must kill the process
    for (int k = 0; k < 2; ++k) {
        pid_t pid = fork();
        if (!pid) {
            signal(SIGBUS, SIG_DFL); signal(SIGSEGV, SIG_DFL);
            if (k == 0) *(volatile uint32_t*)b[1].db->block = 0xd503201fu;
            else ((uint32_t (*)(void))JITRW(b[1].db->block))();
            _exit(0);
        }
        int st = 0;
        waitpid(pid, &st, 0);
        CHECK(WIFSIGNALED(st), "%s did not fault", k ? "executing the RW alias" : "writing the RX view");
    }
    printf("A: W^X enforced by the harness: store to RX and execution of RW both fault\n");
}

// ---------------------------------------------------------------- B: fake Wine with 4 KB pages on 16 KB host pages
static uint8_t* arena;          // 2 host pages
#define ARENA (2 * 16384)
static uint32_t vprot[ARENA / 4096];
static int (*real_mprotect)(void*, size_t, int);
static volatile int smc_faults, unexpected_faults;

static void apply_union(uintptr_t host)
{
    uint32_t u = 0;
    for (int i = 0; i < 4; ++i) u |= vprot[(host - (uintptr_t)arena) / 4096 + i];
    real_mprotect((void*)host, 16384, (int)(u & (PROT_READ | PROT_WRITE)));  // never exec: data in this test
}
// Box64 (custommem.c) calls mprotect, i.e. NtProtectVirtualMemory: 4 KB granularity, host gets the union
int mprotect(void* addr, size_t len, int prot)
{
    if (!real_mprotect) real_mprotect = dlsym(RTLD_NEXT, "mprotect");
    uintptr_t a = (uintptr_t)addr;
    if (a < (uintptr_t)arena || a >= (uintptr_t)arena + ARENA)
        return real_mprotect(addr, len, prot);
    if ((a & 4095) || (len & 4095) || !prot) return -1;  // Wine refuses PAGE_NOACCESS from prot 0 as Box64 maps it
    for (uintptr_t p = a; p < a + len; p += 4096) vprot[(p - (uintptr_t)arena) / 4096] = (uint32_t)prot;
    for (uintptr_t h = a & ~(uintptr_t)16383; h < a + len; h += 16384) apply_union(h);
    return 0;
}
uint32_t Box64EC_QueryGuestProtection(uintptr_t page) { return vprot[(page - (uintptr_t)arena) / 4096]; }

// a guest protection change, as Wine reports it to Box64EC (NotifyMemoryProtect pre + post)
static void guest_protect(int page, uint32_t prot)
{
    uintptr_t a = (uintptr_t)arena + page * 4096;
    unprotectDB(a, 4096, 1);                           // pre hook
    vprot[page] = prot;
    apply_union(a & ~(uintptr_t)16383);                // Wine applies it
    updateGuestPageProtection(a, 4096, prot);          // post hook: set_guest_protection
}

// box64ec_exception.c handle_smc_write
static void on_fault(int sig, siginfo_t* si, void* uc)
{
    (void)sig; (void)uc;
    uintptr_t addr = (uintptr_t)si->si_addr;
    uint32_t prot = getProtection(addr);
    if (prot & PROT_DYNAREC) { ++smc_faults; unprotectDB(addr, 1, 1); return; }
    ++unexpected_faults;
    real_mprotect((void*)(addr & ~(uintptr_t)16383), 16384, PROT_READ | PROT_WRITE);   // let the test go on
}

static dynablock_t fake_db[2];
static void add_guest_block(uintptr_t x64, int i)
{
    // a jump table entry whose dynablock_t* (stored 8 bytes before the native entry) cleanDBFromAddressRange finds
    static uint64_t entries[2][2];
    entries[i][0] = (uint64_t)&fake_db[i];
    fake_db[i].x64_addr = (void*)x64; fake_db[i].x64_size = 16; fake_db[i].done = 1;
    addJumpTableIfDefault64((void*)x64, &entries[i][1]);
}

static void part_b(void)
{
    struct sigaction sa = {0};
    sa.sa_sigaction = on_fault; sa.sa_flags = SA_SIGINFO;
    sigaction(SIGBUS, &sa, NULL); sigaction(SIGSEGV, &sa, NULL);
    real_mprotect = dlsym(RTLD_NEXT, "mprotect");
    arena = mmap(NULL, ARENA, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    assert(((uintptr_t)arena & 16383) == 0 && getpagesize() == 16384);
    for (int i = 0; i < 8; ++i) vprot[i] = PROT_READ | PROT_WRITE;
    volatile uint8_t* p0 = arena;            // guest code (JIT-ing guest: RWX)
    volatile uint8_t* p1 = arena + 4096;     // same 16 KB host page

    // B1: code page with read-only / no-access neighbours: write-protectable
    guest_protect(0, PROT_READ | PROT_WRITE | PROT_EXEC);
    guest_protect(1, PROT_READ);
    guest_protect(2, PROT_READ);
    guest_protect(3, 0);                                 // guard / no access
    add_guest_block((uintptr_t)p0, 0);
    protectDB((uintptr_t)p0, 16);
    uint32_t pr = getProtection((uintptr_t)p0);
    CHECK((pr & PROT_DYNAREC) && !(pr & PROT_NEVERCLEAN), "B1 page not write-protected: 0x%x", pr);
    CHECK(vprot[0] == (PROT_READ | PROT_EXEC) && vprot[1] == PROT_READ && vprot[3] == 0,
          "B1 Wine 4 KB protections wrong: %x %x %x %x", vprot[0], vprot[1], vprot[2], vprot[3]);
    marked = 0;
    p0[1] = 0x90;                                        // guest SMC
    if (getenv("JT_DEBUG")) printf("B1 after write: p0[1]=%x faults=%d marked=%d prot=%x vprot=%x %x %x %x\n", p0[1], smc_faults, marked, getProtection((uintptr_t)p0), vprot[0], vprot[1], vprot[2], vprot[3]);
    CHECK(smc_faults == 1 && marked >= 1 && p0[1] == 0x90, "B1 SMC not caught: faults %d, marked %d", smc_faults, marked);
    CHECK(vprot[3] == 0 && vprot[1] == PROT_READ, "B1 neighbours changed: %x %x", vprot[1], vprot[3]);
    printf("B1: code page + R/no-access neighbours: write-protected, SMC write faulted and invalidated the block\n");

    // B2: a neighbour 4 KB page in the same host page becomes writable: protection is
    // impossible, the code page's blocks go NEVERCLEAN (hash-checked on each run)
    protectDB((uintptr_t)p0, 16);
    marked = 0;
    guest_protect(1, PROT_READ | PROT_WRITE);
    protectDB((uintptr_t)p0, 16);
    pr = getProtection((uintptr_t)p0);
    CHECK((pr & PROT_NEVERCLEAN) && (pr & PROT_NEVERCLEAN_MIXED), "B2 not in mixed mode: 0x%x", pr);
    int f = smc_faults;
    p1[0] = 1;                                           // data write: must not fault
    p0[2] = 0x90;                                        // code write: cannot fault, blocks are hash-checked
    CHECK(smc_faults == f && unexpected_faults == 0, "B2 faults %d->%d, unexpected %d", f, smc_faults, unexpected_faults);
    CHECK(vprot[3] == 0, "B2 guard page lost");
    printf("B2: writable neighbour: host page left writable, blocks marked NEVERCLEAN|MIXED (always hash-checked)\n");

    // B3: the neighbour turns read-only again: the next protectDB write-protects again
    guest_protect(1, PROT_READ);
    protectDB((uintptr_t)p0, 16);
    pr = getProtection((uintptr_t)p0);
    if (getenv("JT_DEBUG")) printf("B3 prot=%x vprot=%x %x %x %x\n", pr, vprot[0], vprot[1], vprot[2], vprot[3]);
    CHECK((pr & PROT_DYNAREC) && !(pr & PROT_NEVERCLEAN_MIXED), "B3 not protected again: 0x%x", pr);
    f = smc_faults;
    p0[3] = 0x90;
    CHECK(smc_faults == f + 1, "B3 SMC not caught");
    printf("B3: neighbour read-only again: back to write protection, SMC caught\n");

    // B4: a code page alone in its 16 KB host page (other host page) behaves as on 4 KB hosts
    for (int i = 4; i < 8; ++i) guest_protect(i, PROT_READ | PROT_EXEC);
    guest_protect(4, PROT_READ | PROT_WRITE | PROT_EXEC);
    add_guest_block((uintptr_t)arena + 4 * 4096, 1);
    protectDB((uintptr_t)arena + 4 * 4096, 16);
    f = smc_faults;
    arena[4 * 4096 + 8] = 1;
    CHECK(smc_faults == f + 1 && unexpected_faults == 0, "B4 SMC not caught");
    printf("B4: second host page independent: SMC caught (unexpected faults: %d)\n", unexpected_faults);
}

int main(void)
{
    box64env.dynarec = 1;
    box64env.dynarec_callret = 0;
    init_custommem_helper(&ctx);
    part_a();
    part_b();
    printf(failures ? "FAILED: %d checks\n" : "OK: all checks passed\n", failures);
    return failures != 0;
}
