// Host test (macOS arm64) for vendor/wine/dlls/ntdll/unix/winios_store.c: real stores
// to an r-x page fault, the SIGBUS/SIGSEGV handler emulates them through an RW alias
// (as ntdll does on iOS for 4 KB data pages that share a 16 KB host page with code).
#include <mach/mach.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/ucontext.h>

typedef int BOOL;
extern BOOL winios_emulate_store(ucontext_t *ctx);

static const size_t PG = 16384;
static unsigned char *page, *alias;
static int faults, failures, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

// stand-in for virtual.c: the page is "primed" and every 4 KB page of it is writable
BOOL virtual_winios_write(void *addr, const void *data, size_t size, BOOL check_only) {
    unsigned char *p = addr;
    if (p < page || p + size > page + PG) return 0;
    if (!check_only) memcpy(alias + (p - page), data, size);
    return 1;
}

// the rest of what winios_store.c needs from ntdll; the emulation tested here uses none of it
void *user_shared_data = (void *)0x707ffe0000;      // not mapped, and no store below goes there
BOOL virtual_winios_trylock(void) { return 1; }
void virtual_winios_unlock(void) {}
BOOL winios_jit_available(void) { return 0; }
void winios_log(int level, const char *format, ...) { (void)level; (void)format; }

static void handler(int sig, siginfo_t *si, void *uc) {
    (void)sig; faults++;
    if (!winios_emulate_store(uc)) {
        printf("FAIL: store at %p not emulated (insn %08x)\n", si->si_addr,
               *(uint32_t *)((ucontext_t *)uc)->uc_mcontext->__ss.__pc);
        exit(1);
    }
}

static uint64_t rd64(size_t off) { uint64_t v; memcpy(&v, page + off, 8); return v; }

int main(void) {
    page = mmap(NULL, PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    vm_address_t a = 0; vm_prot_t cur, max;
    if (vm_remap(mach_task_self(), &a, PG, 0, VM_FLAGS_ANYWHERE, mach_task_self(), (vm_address_t)page,
                 FALSE, &cur, &max, VM_INHERIT_NONE)) { printf("vm_remap failed\n"); return 1; }
    alias = (unsigned char *)a;
    mprotect(page, PG, PROT_READ | PROT_EXEC);  // the "primed" page: never writable here
    struct sigaction sa = { 0 };
    sa.sa_sigaction = handler; sa.sa_flags = SA_SIGINFO;
    sigaction(SIGBUS, &sa, NULL); sigaction(SIGSEGV, &sa, NULL);

    unsigned char *p = page;
    uint64_t x1 = 0x1122334455667788ull, x2 = 0x99aabbccddeeff00ull, base;

    printf("== STR/STRB/STRH/STR w (unsigned imm)\n");
    __asm__ volatile("str %0, [%1, #8]\n strb %w0, [%1, #1]\n strh %w0, [%1, #2]\n str %w0, [%1, #4]"
                     :: "r"(x1), "r"(p) : "memory");
    CHECK(rd64(8) == x1, "str x");
    CHECK(p[1] == 0x88 && *(uint16_t *)(p + 2) == 0x7788 && *(uint32_t *)(p + 4) == 0x55667788, "narrow stores");

    printf("== STUR, pre/post-index (writeback), register offset (LSL, SXTW)\n");
    __asm__ volatile("stur %0, [%1, #-8]" :: "r"(x2), "r"(p + 32) : "memory");
    CHECK(rd64(24) == x2, "stur");
    base = (uint64_t)(p + 32);
    __asm__ volatile("str %1, [%0, #16]!" : "+r"(base) : "r"(x1) : "memory");
    CHECK(base == (uint64_t)(p + 48) && rd64(48) == x1, "pre-index");
    __asm__ volatile("str %1, [%0], #8" : "+r"(base) : "r"(x2) : "memory");
    CHECK(base == (uint64_t)(p + 56) && rd64(48) == x2, "post-index");
    __asm__ volatile("str %0, [%1, %2, lsl #3]" :: "r"(x1), "r"(p), "r"((uint64_t)8) : "memory");
    CHECK(rd64(64) == x1, "reg lsl");
    __asm__ volatile("str %0, [%1, %w2, sxtw]" :: "r"(x2), "r"(p + 80), "r"(-8) : "memory");
    CHECK(rd64(72) == x2, "reg sxtw");

    printf("== STP x / w, STP q, STR q/d/s, STNP\n");
    __asm__ volatile("stp %0, %1, [%2, #96]" :: "r"(x1), "r"(x2), "r"(p) : "memory");
    CHECK(rd64(96) == x1 && rd64(104) == x2, "stp x");
    __asm__ volatile("stp %w0, %w1, [%2, #112]" :: "r"(x1), "r"(x2), "r"(p) : "memory");
    CHECK(*(uint32_t *)(p + 112) == 0x55667788 && *(uint32_t *)(p + 116) == 0xddeeff00, "stp w");
    __asm__ volatile("ldr q0, [%0]\n ldr q1, [%0, #16]\n stp q0, q1, [%1, #128]\n str q1, [%1, #160]\n"
                     "str d0, [%1, #176]\n str s1, [%1, #184]\n stnp x0, x1, [%1, #192]"
                     :: "r"((uint64_t[]){x1, x2, x2, x1}), "r"(p) : "memory", "v0", "v1");
    CHECK(rd64(128) == x1 && rd64(136) == x2 && rd64(144) == x2 && rd64(152) == x1, "stp q");
    CHECK(rd64(160) == x2 && rd64(168) == x1 && rd64(176) == x1 && *(uint32_t *)(p + 184) == (uint32_t)x2, "str q/d/s");

    printf("== LDXR/STXR loop, STLR, LDADD, SWP, CAS\n");
    uint64_t *ctr = (uint64_t *)(p + 256), old, status;
    __asm__ volatile("1: ldxr %0, [%2]\n add %0, %0, #5\n stxr %w1, %0, [%2]\n cbnz %w1, 1b"
                     : "=&r"(old), "=&r"(status) : "r"(ctr) : "memory");
    CHECK(*ctr == 5, "stxr loop: %llu", (unsigned long long)*ctr);
    __asm__ volatile("stlr %0, [%1]" :: "r"(x1), "r"(p + 264) : "memory");
    CHECK(rd64(264) == x1, "stlr");
    __asm__ volatile(".arch_extension lse\n ldadd %1, %0, [%2]" : "=r"(old) : "r"((uint64_t)10), "r"(ctr) : "memory");
    CHECK(old == 5 && *ctr == 15, "ldadd old %llu new %llu", (unsigned long long)old, (unsigned long long)*ctr);
    __asm__ volatile(".arch_extension lse\n swp %1, %0, [%2]" : "=r"(old) : "r"((uint64_t)42), "r"(ctr) : "memory");
    CHECK(old == 15 && *ctr == 42, "swp");
    uint64_t cmp = 42;
    __asm__ volatile(".arch_extension lse\n cas %0, %1, [%2]" : "+r"(cmp) : "r"((uint64_t)7), "r"(ctr) : "memory");
    CHECK(cmp == 42 && *ctr == 7, "cas hit");
    cmp = 1;
    __asm__ volatile(".arch_extension lse\n cas %0, %1, [%2]" : "+r"(cmp) : "r"((uint64_t)9), "r"(ctr) : "memory");
    CHECK(cmp == 7 && *ctr == 7, "cas miss");

    printf("== DC ZVA, memset, memcpy, struct copy (compiler-chosen stores)\n");
    memset(alias + 512, 0xff, 256);
    __asm__ volatile("dc zva, %0" :: "r"(p + 512) : "memory");
    uint64_t dczid; __asm__("mrs %0, dczid_el0" : "=r"(dczid));
    size_t zsz = 4u << (dczid & 15); int zero = 1;
    for (size_t i = 0; i < zsz; i++) zero &= p[512 + i] == 0;
    CHECK(zero && p[512 + zsz] == 0xff, "dc zva (%zu bytes)", zsz);
    memset(p + 1024, 0x5a, 1000);
    int ok = 1; for (int i = 0; i < 1000; i++) ok &= p[1024 + i] == 0x5a;
    CHECK(ok, "memset");
    char msg[200]; for (int i = 0; i < 200; i++) msg[i] = (char)i;
    memcpy(p + 3001, msg, 200);
    CHECK(!memcmp(p + 3001, msg, 200), "memcpy");
    struct { uint64_t a, b, c; uint32_t d; } s1 = { 1, 2, 3, 4 };
    *(volatile __typeof__(s1) *)(p + 4096 + 8) = s1;
    CHECK(rd64(4104) == 1 && rd64(4120) == 3, "struct");

    printf("%s: %d checks, %d failures, %d faults emulated\n", failures ? "FAILED" : "PASSED", checks, failures, faults);
    return failures != 0;
}
