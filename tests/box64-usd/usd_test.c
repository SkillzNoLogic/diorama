// Host test (macOS arm64) for box64ec's KUSER_SHARED_DATA redirect (WiniOS), built by
// run.sh with -DWINIOS_USD_REDIRECT -DWINIOS_USD_ADDRESS=<addr>.
//
// A. winios_usd.h helpers: range edges, redirect/unredirect, fault classification.
// B. Interpreter: Box64's real GetEd/GetEb/GetEx/GetEA (x64run_private.c) decode x86-64
//    ModRM/SIB operands; memory operands in 0x7ffe0000..0x7ffe0fff come back relocated
//    and are read from a fake KUSER page mapped read-only at WINIOS_USD_ADDRESS; LEA
//    (GetEA) keeps the Windows address; other addresses are untouched.
// C. Dynarec: Box64's real geted() (dynarec_arm64_helper.c, pass 3) emits the address
//    computation of an operand into an executable buffer; the emitted ARM64 code is run
//    and must yield the relocated address (absolute disp32, RIP-relative, 0x67 prefix
//    with a guest-register hint), the Windows address for LEA, and no relocation for
//    other constants or register-based operands.
// D. Faults: in a child process an unredirected read of 0x7ffe0308 faults (the Mac's
//    __PAGEZERO, like iOS); the handler classifies it as "interpret" and re-runs the
//    access through the interpreter decoding, as box64ec's fallback does. A write
//    through a relocated operand faults on the read-only page and is classified
//    "report" with the Windows address.
#include <libkern/OSCacheControl.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include "debug.h"
#include "box64context.h"
#include "emu/x64emu_private.h"
#include "emu/x64run_private.h"
#include "dynarec_arch.h"
#include "arm64/dynarec_arm64_private.h"
#include "arm64/arm64_mapping.h"
#include "winios_usd.h"

// pass-3 instance of geted() (dynarec_arm64_helper.c is compiled once per STEP)
uintptr_t geted3(dynarec_arm_t* dyn, uintptr_t addr, int ninst, uint8_t nextop, uint8_t* ed, uint8_t hint,
                int64_t* fixaddress, int* unscaled, int absmax, uint32_t mask, rex_t rex, int* l, int s, int delta);

static int failures = 0, checks = 0;
#define CHECK(c, ...) do { ++checks; if (!(c)) { ++failures; printf("FAIL %s:%d: %s: ", __FILE__, __LINE__, #c); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define GUEST(off) (WINIOS_USD_WINDOWS_ADDRESS + (off))
#define HOST(off)  (WINIOS_USD_ADDRESS + (off))
static uint8_t* usd;     // the fake KUSER_SHARED_DATA page (read-only)

static void* map_at(uintptr_t want, size_t size, int prot, int flags)
{
    void* p = mmap((void*)want, size, prot, flags | MAP_PRIVATE | MAP_ANON, -1, 0);
    if (p == MAP_FAILED) return NULL;
    if ((uintptr_t)p != want) { munmap(p, size); return NULL; }
    return p;
}

// ------------------------------------------------------------------- A. helpers
static void test_helpers(void)
{
    CHECK(WINIOS_USD_ACTIVE == 1, "redirect not compiled in");
    CHECK(WINIOS_USD_GUEST_DELTA == WINIOS_USD_ADDRESS - 0x7ffe0000ull, "delta %llx", (unsigned long long)WINIOS_USD_GUEST_DELTA);
    CHECK(winios_usd_redirect(0x7ffdffff) == 0x7ffdffff, "below");
    CHECK(winios_usd_redirect(GUEST(0)) == HOST(0), "first byte");
    CHECK(winios_usd_redirect(GUEST(0x308)) == HOST(0x308), "0x308");
    CHECK(winios_usd_redirect(GUEST(0xfff)) == HOST(0xfff), "last byte");
    CHECK(winios_usd_redirect(GUEST(0x1000)) == GUEST(0x1000), "above");
    CHECK(winios_usd_redirect(0) == 0 && winios_usd_redirect(~(uintptr_t)0) == ~(uintptr_t)0, "extremes");
    CHECK(winios_usd_redirect(HOST(0x10)) == HOST(0x10), "host address is not redirected twice");
    CHECK(winios_usd_unredirect(HOST(0x308)) == GUEST(0x308), "unredirect");
    CHECK(winios_usd_unredirect(HOST(0x1000)) == HOST(0x1000), "unredirect above");
    CHECK(winios_usd_unredirect(GUEST(0x308)) == GUEST(0x308), "unredirect guest");
    CHECK(winios_usd_classify_fault(0, GUEST(0x308), 1) == WINIOS_USD_FAULT_INTERPRET, "read in JIT");
    CHECK(winios_usd_classify_fault(0, GUEST(0x308), 0) == WINIOS_USD_FAULT_NONE, "read outside JIT");
    CHECK(winios_usd_classify_fault(1, GUEST(0x308), 1) == WINIOS_USD_FAULT_NONE, "write to the Windows address stays an AV");
    CHECK(winios_usd_classify_fault(1, HOST(0x300), 0) == WINIOS_USD_FAULT_REPORT, "write to relocated page");
    CHECK(winios_usd_classify_fault(1, HOST(0x300), 1) == WINIOS_USD_FAULT_REPORT, "write to relocated page from JIT");
    CHECK(winios_usd_classify_fault(0, 0x12345678, 1) == WINIOS_USD_FAULT_NONE, "unrelated");
    CHECK(winios_usd_classify_fault(0, GUEST(0x1000), 1) == WINIOS_USD_FAULT_NONE, "next page");
}

// ------------------------------------------------------------------- B. interpreter
static x64emu_t* new_emu(void)
{
    x64emu_t* emu = calloc(1, sizeof(*emu));
    for (int i = 0; i < 16; ++i) emu->sbiidx[i] = &emu->regs[i];
    emu->sbiidx[4] = &emu->zero;    // as x64emu.c: index 4 = no index
    return emu;
}

// decode the operand of `bytes` (ModRM first) with GetEd; return the address it gives
static uintptr_t interp_ed(x64emu_t* emu, const uint8_t* bytes, rex_t rex)
{
    uintptr_t addr = (uintptr_t)bytes;
    uint8_t nextop = *(uint8_t*)addr++;
    return (uintptr_t)GetEd(emu, &addr, rex, nextop, 0);
}

static void test_interpreter(void)
{
    x64emu_t* emu = new_emu();
    rex_t rex = {0};
    uintptr_t a;

    // testb $1, 0x7ffe0308 (Wine's x64 syscall thunk): f6 04 25 08 03 fe 7f 01
    static const uint8_t testb[] = { 0x04, 0x25, 0x08, 0x03, 0xfe, 0x7f, 0x01 };
    {
        uintptr_t addr = (uintptr_t)testb;
        uint8_t nextop = *(uint8_t*)addr++;
        a = (uintptr_t)GetEb(emu, &addr, rex, nextop, 1);
        CHECK(a == HOST(0x308), "testb abs: %lx", a);
        CHECK(addr == (uintptr_t)testb + 6, "decoder position %lx", addr - (uintptr_t)testb);
        CHECK((*(uint8_t*)a & 1) == (usd[0x308] & 1), "read through it");
    }
    // mov eax, [0x7ffe0320]: 8b 04 25 20 03 fe 7f
    static const uint8_t abs320[] = { 0x04, 0x25, 0x20, 0x03, 0xfe, 0x7f };
    a = interp_ed(emu, abs320, rex);
    CHECK(a == HOST(0x320) && *(uint32_t*)a == *(uint32_t*)(usd + 0x320), "mov eax,[abs] %lx", a);
    // mov eax, [rcx+0x14] with rcx = 0x7ffe0000 (runtime address): 8b 41 14
    static const uint8_t rcx14[] = { 0x41, 0x14 };
    emu->regs[_CX].q[0] = GUEST(0);
    a = interp_ed(emu, rcx14, rex);
    CHECK(a == HOST(0x14) && *(uint32_t*)a == *(uint32_t*)(usd + 0x14), "[rcx+0x14] %lx", a);
    // mov eax, [rcx+rdx*8+0x8] (SIB, runtime): 8b 44 d1 08
    static const uint8_t sib[] = { 0x44, 0xd1, 0x08 };
    emu->regs[_DX].q[0] = 0x40;
    a = interp_ed(emu, sib, rex);
    CHECK(a == HOST(0x208), "[rcx+rdx*8+8] %lx", a);
    // the same operand pointing outside the page: untouched
    emu->regs[_CX].q[0] = GUEST(0x1000);
    a = interp_ed(emu, rcx14, rex);
    CHECK(a == GUEST(0x1014), "outside %lx", a);
    emu->regs[_CX].q[0] = 0x123456789000;
    CHECK(interp_ed(emu, rcx14, rex) == 0x123456789014, "ordinary address");
    // 0x67 prefix (32-bit address size), absolute: 67 8b 04 25 08 03 fe 7f
    rex.is67 = 1;
    a = interp_ed(emu, testb, rex);
    CHECK(a == HOST(0x308), "0x67 abs %lx", a);
    // 0x67, register base with a 64-bit garbage top half: [ecx+0x14] -> 0x7ffe0014
    emu->regs[_CX].q[0] = 0xdead00007ffe0000ull;
    a = interp_ed(emu, rcx14, rex);
    CHECK(a == HOST(0x14), "0x67 [ecx+0x14] %lx", a);
    rex.is67 = 0;
    // SSE operand: movdqu xmm0, [0x7ffe0300]: f3 0f 6f 04 25 00 03 fe 7f
    static const uint8_t ex[] = { 0x04, 0x25, 0x00, 0x03, 0xfe, 0x7f };
    {
        uintptr_t addr = (uintptr_t)ex;
        uint8_t nextop = *(uint8_t*)addr++;
        a = (uintptr_t)GetEx(emu, &addr, rex, nextop, 0);
        CHECK(a == HOST(0x300) && !memcmp((void*)a, usd + 0x300, 16), "GetEx %lx", a);
    }
    // LEA rax, [0x7ffe0308] and LEA rax, [rcx+0x14]: the Windows address, not relocated
    {
        uintptr_t addr = (uintptr_t)testb;
        uint8_t nextop = *(uint8_t*)addr++;
        a = GetEA(emu, &addr, rex, nextop, 0);
        CHECK(a == GUEST(0x308), "LEA abs %lx", a);
        emu->regs[_CX].q[0] = GUEST(0);
        addr = (uintptr_t)rcx14;
        nextop = *(uint8_t*)addr++;
        a = GetEA(emu, &addr, rex, nextop, 0);
        CHECK(a == GUEST(0x14), "LEA [rcx+0x14] %lx", a);
        rex.is67 = 1;
        addr = (uintptr_t)testb;
        nextop = *(uint8_t*)addr++;
        a = GetEA(emu, &addr, rex, nextop, 0);
        CHECK(a == GUEST(0x308), "LEA 0x67 abs %lx", a);
        rex.is67 = 0;
    }
    // register operand (mod=3): unchanged
    {
        static const uint8_t r[] = { 0xc1 };
        a = interp_ed(emu, r, rex);
        CHECK(a == (uintptr_t)&emu->regs[_CX], "register operand");
    }
    free(emu);
}

// ------------------------------------------------------------------- C. dynarec geted()
static uint32_t* jit;       // MAP_JIT buffer
#define JIT_SIZE 0x4000

typedef struct { uintptr_t value; int emitted; uint8_t ed; int64_t fix; } geted_result_t;

// run geted() for the operand at `bytes` (ModRM first, guest address `bytes`), append
// "x0 = ed + fix; ret" and run the code (only when ed is not a guest register)
static geted_result_t run_geted(const uint8_t* bytes, rex_t rex, uint8_t hint, int ea_only, int delta, int execute)
{
    geted_result_t r = {0};
    instruction_arm64_t insts[2];
    dynarec_arm_t d;
    dynarec_arm_t* dyn = &d;
    memset(insts, 0, sizeof(insts));
    memset(&d, 0, sizeof(d));
    d.insts = insts;
    d.size = 1;
    d.ea_only = ea_only;
    pthread_jit_write_protect_np(0);
    d.block = jit;
    d.native_start = (uintptr_t)jit;
    d.tablestart = (uintptr_t)jit + JIT_SIZE;
    uintptr_t addr = (uintptr_t)bytes;
    uint8_t nextop = *(uint8_t*)addr++;
    int64_t fix = 0;
    geted3(dyn, addr, 0, nextop, &r.ed, hint, &fix, NULL, 0, 0, rex, NULL, 0, delta);
    r.fix = fix;
    r.emitted = (int)((uintptr_t)d.block - (uintptr_t)jit) / 4;
    uint32_t* p = d.block;
    *p++ = 0xAA0003E0 | ((uint32_t)r.ed << 16);                       // mov x0, x<ed>
    if (fix > 0 && fix < 4096) *p++ = 0x91000000 | ((uint32_t)fix << 10);   // add x0, x0, #fix
    *p++ = 0xD65F03C0;                                                // ret
    pthread_jit_write_protect_np(1);
    sys_icache_invalidate(jit, (char*)p - (char*)jit);
    if (execute)
        r.value = ((uintptr_t(*)(void))jit)();
    return r;
}

static void test_dynarec(void)
{
    rex_t rex = {0};
    geted_result_t r;

    jit = mmap(NULL, JIT_SIZE, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
    CHECK(jit != MAP_FAILED, "MAP_JIT");
    if (jit == MAP_FAILED) return;

    static const uint8_t testb[] = { 0x04, 0x25, 0x08, 0x03, 0xfe, 0x7f };
    r = run_geted(testb, rex, x1, 0, 0, 1);
    CHECK(r.value == HOST(0x308), "abs disp32: %lx", r.value);
    CHECK(*(uint8_t*)r.value == usd[0x308], "load through emitted address");
    r = run_geted(testb, rex, x1, 1, 0, 1);
    CHECK(r.value == GUEST(0x308), "LEA abs disp32: %lx", r.value);
    // 0x67 prefix with a guest register as hint: the relocated 64-bit address must not be truncated
    rex.is67 = 1;
    r = run_geted(testb, rex, TO_NAT(_AX), 0, 0, 1);
    CHECK(r.value == HOST(0x308), "0x67 abs disp32, GPR hint: %lx", r.value);
    r = run_geted(testb, rex, TO_NAT(_AX), 1, 0, 1);
    CHECK(r.value == GUEST(0x308), "0x67 LEA abs: %lx", r.value);
    rex.is67 = 0;
    // constant just outside the page: not relocated
    static const uint8_t next_page[] = { 0x04, 0x25, 0x08, 0x13, 0xfe, 0x7f };
    r = run_geted(next_page, rex, x1, 0, 0, 1);
    CHECK(r.value == GUEST(0x1308), "next page: %lx", r.value);
    static const uint8_t prev_page[] = { 0x04, 0x25, 0xf8, 0xff, 0xfd, 0x7f };
    r = run_geted(prev_page, rex, x1, 0, 0, 1);
    CHECK(r.value == 0x7ffdfff8, "previous page: %lx", r.value);
    // register based [rcx+0x14]: runtime address, no constant emitted (left to the fault fallback)
    static const uint8_t rcx14[] = { 0x41, 0x14 };
    r = run_geted(rcx14, rex, x2, 0, 0, 0);
    CHECK(r.emitted == 1 && r.ed == x2 && (jit[0] & 0xffc00000) == 0x91000000 && ((jit[0] >> 5) & 31) == TO_NAT(_CX) &&
          ((jit[0] >> 10) & 0xfff) == 0x14, "[rcx+0x14]: %d insts, ed %d, %08x (want add x2, x<rcx>, #0x14)", r.emitted, r.ed, jit[0]);

    // RIP-relative into the page. The x86 code must sit within reach of 0x7ffe0000: place
    // the operand bytes low in the address space; geted's `delta` (bytes to the end of the
    // instruction) carries the rest of the distance.
    uint8_t* lowcode = NULL;
    for (uintptr_t want = 0x110000000; want < 0x170000000 && !lowcode; want += 0x10000000)
        lowcode = map_at(want, 0x4000, PROT_READ | PROT_WRITE, 0);
    CHECK(lowcode != NULL, "no low mapping for the RIP-relative test");
    if (lowcode) {
        // mov eax, [rip+disp32]: modrm 05, disp32; target = (lowcode+5) + disp + delta
        int64_t want_dist = (int64_t)GUEST(0x320) - (int64_t)((uintptr_t)lowcode + 5);
        int32_t disp = INT32_MIN;
        int delta = (int)(want_dist - disp);
        lowcode[0] = 0x05;
        memcpy(lowcode + 1, &disp, 4);
        r = run_geted(lowcode, rex, x1, 0, delta, 1);
        CHECK(r.value == HOST(0x320), "RIP-relative: %lx", r.value);
        r = run_geted(lowcode, rex, x1, 1, delta, 1);
        CHECK(r.value == GUEST(0x320), "RIP-relative LEA: %lx", r.value);
        r = run_geted(lowcode, rex, x1, 0, delta + 0x1000, 1);
        CHECK(r.value == GUEST(0x1320), "RIP-relative next page: %lx", r.value);
        munmap(lowcode, 0x4000);
    }
    munmap(jit, JIT_SIZE);
}

// ------------------------------------------------------------------- D. faults
static sigjmp_buf fault_jmp;
static volatile uintptr_t fault_addr;
static void on_fault(int sig, siginfo_t* si, void* uc)
{
    (void)sig; (void)uc;
    fault_addr = (uintptr_t)si->si_addr;
    siglongjmp(fault_jmp, 1);
}

static int child(int (*fn)(void))
{
    fflush(stdout);
    pid_t pid = fork();
    if (!pid) {
        struct sigaction sa = {0};
        sa.sa_sigaction = on_fault;
        sa.sa_flags = SA_SIGINFO;
        sigaction(SIGSEGV, &sa, NULL);
        sigaction(SIGBUS, &sa, NULL);
        _exit(fn());
    }
    int st = 0;
    waitpid(pid, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 100 + WTERMSIG(st);
}

// what box64ec does for a JIT read of 0x7ffe0308 through a register: fault, classify,
// run the instruction in the interpreter (which relocates)
static int read_fallback(void)
{
    volatile uint32_t v = 0;
    if (!sigsetjmp(fault_jmp, 1)) {
        v = *(volatile uint32_t*)(uintptr_t)GUEST(0x308);      // as the JIT would
        return 1;                                                // must not get here
    }
    if (fault_addr != GUEST(0x308)) return 2;
    if (winios_usd_classify_fault(0, fault_addr, 1) != WINIOS_USD_FAULT_INTERPRET) return 3;
    x64emu_t* emu = new_emu();
    rex_t rex = {0};
    static const uint8_t op[] = { 0x01 };   // mov eax, [rcx] (8b 01), rcx = 0x7ffe0308
    emu->regs[_CX].q[0] = GUEST(0x308);
    uintptr_t addr = (uintptr_t)op;
    uint8_t nextop = *(uint8_t*)addr++;
    v = *(uint32_t*)GetEd(emu, &addr, rex, nextop, 0);
    return v == *(uint32_t*)(usd + 0x308) ? 0 : 4;
}

// a guest write to KUSER_SHARED_DATA: the relocated page is read-only -> AV reported at 0x7ffe0xxx
static int write_report(void)
{
    x64emu_t* emu = new_emu();
    rex_t rex = {0};
    static const uint8_t op[] = { 0x04, 0x25, 0x00, 0x03, 0xfe, 0x7f };  // mov [0x7ffe0300], eax
    uintptr_t addr = (uintptr_t)op;
    uint8_t nextop = *(uint8_t*)addr++;
    uint32_t* p = (uint32_t*)GetEd(emu, &addr, rex, nextop, 0);
    if (!sigsetjmp(fault_jmp, 1)) {
        *(volatile uint32_t*)p = 0x1234;
        return 1;
    }
    if (fault_addr != HOST(0x300)) return 2;
    if (winios_usd_classify_fault(1, fault_addr, 0) != WINIOS_USD_FAULT_REPORT) return 3;
    return winios_usd_unredirect(fault_addr) == GUEST(0x300) ? 0 : 4;
}

static void test_faults(void)
{
    int r = child(read_fallback);
    CHECK(r == 0, "read of 0x7ffe0308 -> fault -> interpreter fallback: child status %d", r);
    r = child(write_report);
    CHECK(r == 0, "write to relocated page -> AV at the Windows address: child status %d", r);
}

int main(void)
{
    printf("KUSER_SHARED_DATA: guest 0x%llx -> host 0x%llx (delta 0x%llx)\n",
           WINIOS_USD_WINDOWS_ADDRESS, (unsigned long long)WINIOS_USD_ADDRESS, (unsigned long long)WINIOS_USD_GUEST_DELTA);
    usd = map_at(WINIOS_USD_ADDRESS & ~(uintptr_t)0x3fff, 0x4000, PROT_READ | PROT_WRITE, 0);
    if (!usd) { printf("FAIL: cannot map the fake KUSER page at 0x%llx\n", (unsigned long long)WINIOS_USD_ADDRESS); return 1; }
    usd += WINIOS_USD_ADDRESS & 0x3fff;
    for (int i = 0; i < 0x1000; ++i) usd[i] = (uint8_t)(i * 7 + 1);
    usd[0x308] = 1;     // SharedUserData->SystemCall (the byte Wine's thunk tests)
    mprotect((void*)((uintptr_t)usd & ~(uintptr_t)0x3fff), 0x4000, PROT_READ);

    test_helpers();
    int f = failures;
    printf("A. helpers:     %s\n", failures == f ? "ok" : "FAILED");
    f = failures; test_interpreter();
    printf("B. interpreter: %s\n", failures == f ? "ok" : "FAILED");
    f = failures; test_dynarec();
    printf("C. dynarec:     %s\n", failures == f ? "ok" : "FAILED");
    f = failures; test_faults();
    printf("D. faults:      %s\n", failures == f ? "ok" : "FAILED");
    printf("%d checks, %d failures\n", checks, failures);
    return failures != 0;
}
