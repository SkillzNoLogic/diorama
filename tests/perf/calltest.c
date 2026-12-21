/* Correctness checks for Box64EC's x64 <-> ARM64EC call paths (docs/perf/call-cost.md):
 * XMM6-15 and the nonvolatile GPRs across native calls with and without x64 callbacks,
 * direct calls of ntdll syscall stubs (stack arguments, an x64 APC during an alertable wait),
 * MXCSR control bits set by native code. Prints PASS/FAIL lines and "ALL PASSED: 0 failures";
 * exit code = number of failures.
 *   vendor/llvm-mingw/bin/x86_64-w64-mingw32-clang -O2 -Wall -o tests/perf/build/calltest-x86_64.exe \
 *       tests/perf/calltest.c -lntdll
 *   tests/perf/host-run.sh --log-all --box64ec <box64ec.dll> tests/perf/build/calltest-x86_64.exe
 * (not built by build.sh; host-run.sh reports it as FAILED because it prints no [perf] lines) */
#include <windows.h>
#include <winternl.h>
#include <stdio.h>
#include <stdlib.h>
#include <float.h>
#include <string.h>

NTSYSAPI NTSTATUS NTAPI NtDelayExecution(BOOLEAN, const LARGE_INTEGER *);
typedef void (NTAPI *PNTAPCFUNC)(ULONG_PTR, ULONG_PTR, ULONG_PTR);
NTSYSAPI NTSTATUS NTAPI NtQueueApcThread(HANDLE, PNTAPCFUNC, ULONG_PTR, ULONG_PTR, ULONG_PTR);
NTSYSAPI NTSTATUS NTAPI NtQueryPerformanceCounter(LARGE_INTEGER *, LARGE_INTEGER *);
NTSYSAPI NTSTATUS NTAPI NtAllocateVirtualMemory(HANDLE, PVOID *, ULONG_PTR, SIZE_T *, ULONG, ULONG);
NTSYSAPI NTSTATUS NTAPI NtFreeVirtualMemory(HANDLE, PVOID *, SIZE_T *, ULONG);
NTSYSAPI NTSTATUS NTAPI NtCreateEvent(PHANDLE, ACCESS_MASK, const OBJECT_ATTRIBUTES *, int, BOOLEAN);
NTSYSAPI NTSTATUS NTAPI NtSetEvent(HANDLE, LONG *);
NTSYSAPI NTSTATUS NTAPI NtWriteFile(HANDLE, HANDLE, PIO_APC_ROUTINE, PVOID, PIO_STATUS_BLOCK, const void *, ULONG, PLARGE_INTEGER, PULONG);
NTSYSAPI NTSTATUS NTAPI NtReadFile(HANDLE, HANDLE, PIO_APC_ROUTINE, PVOID, PIO_STATUS_BLOCK, void *, ULONG, PLARGE_INTEGER, PULONG);

static int fails;
#define CHECK(c, ...) do { if (c) printf("PASS "); else { printf("FAIL "); fails++; } printf(__VA_ARGS__); printf("\n"); } while (0)

static volatile int cmp_calls;
static int __cdecl cmp(const void *a, const void *b)
{
    /* clobber the volatile XMM registers and use some nonvolatile ones (saved by the compiler) */
    __asm__ volatile("pxor %%xmm0,%%xmm0; pcmpeqd %%xmm1,%%xmm1; pcmpeqd %%xmm4,%%xmm4; pcmpeqd %%xmm5,%%xmm5" ::: "xmm0","xmm1","xmm4","xmm5");
    cmp_calls++;
    return *(const int *)a - *(const int *)b;
}

/* load XMM6-15 and RBX/RSI/RDI/R12-R15 with patterns, call fn(a,b,c,d), check them after */
typedef void (*fn4)(void *, size_t, size_t, void *);
static int call_preserving(void *fn, void *a, size_t b, size_t c, void *d)
{
    static const unsigned long long pat[20] = {
        0x0606060606060606ull, 0x1616161616161616ull, 0x0707070707070707ull, 0x1717171717171717ull,
        0x0808080808080808ull, 0x1818181818181818ull, 0x0909090909090909ull, 0x1919191919191919ull,
        0x0a0a0a0a0a0a0a0aull, 0x1a1a1a1a1a1a1a1aull, 0x0b0b0b0b0b0b0b0bull, 0x1b1b1b1b1b1b1b1bull,
        0x0c0c0c0c0c0c0c0cull, 0x1c1c1c1c1c1c1c1cull, 0x0d0d0d0d0d0d0d0dull, 0x1d1d1d1d1d1d1d1dull,
        0x0e0e0e0e0e0e0e0eull, 0x1e1e1e1e1e1e1e1eull, 0x0f0f0f0f0f0f0f0full, 0x1f1f1f1f1f1f1f1full };
    unsigned long long out[20], gout[7];
    struct { const void *pat; void *out; void *gout; void *fn, *a; size_t b, c; void *d; } p = { pat, out, gout, fn, a, b, c, d };
    __asm__ volatile(
        "push %%rbx; push %%rsi; push %%rdi; push %%r12; push %%r13; push %%r14; push %%r15; push %%rbp\n\t"
        "sub $0x50, %%rsp\n\t"
        "mov %[p], %%rax\n\t"
        "mov %%rax, 0x30(%%rsp)\n\t"
        "mov 0x00(%%rax), %%r10\n\t"
        "movdqu 0x00(%%r10), %%xmm6\n\t"  "movdqu 0x10(%%r10), %%xmm7\n\t"
        "movdqu 0x20(%%r10), %%xmm8\n\t"  "movdqu 0x30(%%r10), %%xmm9\n\t"
        "movdqu 0x40(%%r10), %%xmm10\n\t" "movdqu 0x50(%%r10), %%xmm11\n\t"
        "movdqu 0x60(%%r10), %%xmm12\n\t" "movdqu 0x70(%%r10), %%xmm13\n\t"
        "movdqu 0x80(%%r10), %%xmm14\n\t" "movdqu 0x90(%%r10), %%xmm15\n\t"
        "mov 0x20(%%rax), %%rcx\n\t" "mov 0x28(%%rax), %%rdx\n\t" "mov 0x30(%%rax), %%r8\n\t" "mov 0x38(%%rax), %%r9\n\t"
        "mov 0x18(%%rax), %%rax\n\t"
        "mov $0x1111, %%rbx; mov $0x2222, %%rsi; mov $0x3333, %%rdi; mov $0x4444, %%r12\n\t"
        "mov $0x5555, %%r13; mov $0x6666, %%r14; mov $0x7777, %%r15\n\t"
        "call *%%rax\n\t"
        "mov 0x30(%%rsp), %%rax\n\t"
        "mov 0x08(%%rax), %%r10\n\t"
        "movdqu %%xmm6, 0x00(%%r10)\n\t"  "movdqu %%xmm7, 0x10(%%r10)\n\t"
        "movdqu %%xmm8, 0x20(%%r10)\n\t"  "movdqu %%xmm9, 0x30(%%r10)\n\t"
        "movdqu %%xmm10, 0x40(%%r10)\n\t" "movdqu %%xmm11, 0x50(%%r10)\n\t"
        "movdqu %%xmm12, 0x60(%%r10)\n\t" "movdqu %%xmm13, 0x70(%%r10)\n\t"
        "movdqu %%xmm14, 0x80(%%r10)\n\t" "movdqu %%xmm15, 0x90(%%r10)\n\t"
        "mov 0x10(%%rax), %%r10\n\t"
        "mov %%rbx, 0(%%r10); mov %%rsi, 8(%%r10); mov %%rdi, 16(%%r10); mov %%r12, 24(%%r10)\n\t"
        "mov %%r13, 32(%%r10); mov %%r14, 40(%%r10); mov %%r15, 48(%%r10)\n\t"
        "add $0x50, %%rsp\n\t"
        "pop %%rbp; pop %%r15; pop %%r14; pop %%r13; pop %%r12; pop %%rdi; pop %%rsi; pop %%rbx\n\t"
        :
        : [p] "r"(&p)
        : "rax", "rcx", "rdx", "r8", "r9", "r10", "r11", "memory", "cc",
          "xmm0","xmm1","xmm2","xmm3","xmm4","xmm5","xmm6","xmm7","xmm8","xmm9","xmm10","xmm11","xmm12","xmm13","xmm14","xmm15");
    int bad = 0;
    for (int i = 0; i < 20; i++) if (out[i] != pat[i]) bad |= 1 << (i / 2);
    static const unsigned long long g[7] = { 0x1111, 0x2222, 0x3333, 0x4444, 0x5555, 0x6666, 0x7777 };
    for (int i = 0; i < 7; i++) if (gout[i] != g[i]) bad |= 0x10000 << i;
    return bad;
}

static void leaf(void *a, size_t b, size_t c, void *d) { (void)a; (void)b; (void)c; (void)d; }

static volatile LONG apc_ran;
static void NTAPI apc(ULONG_PTR a, ULONG_PTR b, ULONG_PTR c)
{
    double x = (double)a * 1.5;     /* some x64 FP work inside the callback */
    __asm__ volatile("pcmpeqd %%xmm6,%%xmm6; pcmpeqd %%xmm8,%%xmm8" ::: "xmm6", "xmm8");
    if (x == 63.0 && b == 2 && c == 3) InterlockedIncrement(&apc_ran);
}

int main(void)
{
    int arr[512], i, bad;
    for (i = 0; i < 512; i++) arr[i] = (i * 7919) % 512;

    /* native call, no callback: x64 -> GetTickCount-like leaf (GetCurrentThreadId has no args) */
    bad = call_preserving((void *)GetTickCount, 0, 0, 0, 0);
    CHECK(!bad, "XMM6-15/GPRs across a native call without callbacks (mask %x)", bad);

    /* native call with callbacks: CRT qsort calls cmp, which clobbers XMM0/1/4/5 */
    cmp_calls = 0;
    bad = call_preserving((void *)qsort, arr, 512, sizeof(int), (void *)cmp);
    for (i = 1; i < 512 && arr[i - 1] <= arr[i]; i++);
    CHECK(!bad && i == 512 && cmp_calls > 512, "XMM6-15/GPRs across qsort with %d callbacks (mask %x, sorted %d)", cmp_calls, bad, i == 512);

    /* x64 -> x64 leaf for comparison */
    bad = call_preserving((void *)leaf, 0, 0, 0, 0);
    CHECK(!bad, "XMM6-15/GPRs across an x64 call (mask %x)", bad);

    /* direct ntdll syscalls */
    LARGE_INTEGER c1, f1, c2;
    NTSTATUS st = NtQueryPerformanceCounter(&c1, &f1);
    st |= NtQueryPerformanceCounter(&c2, NULL);
    CHECK(!st && f1.QuadPart > 0 && c2.QuadPart >= c1.QuadPart, "NtQueryPerformanceCounter (status %lx, freq %lld)", (long)st, f1.QuadPart);

    PVOID base = NULL; SIZE_T size = 0x10000;
    st = NtAllocateVirtualMemory(GetCurrentProcess(), &base, 0, &size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);  /* 6 args: 2 on the stack */
    int ok = !st && base && size >= 0x10000;
    if (ok) { memset(base, 0x5a, 0x10000); size = 0; st = NtFreeVirtualMemory(GetCurrentProcess(), &base, &size, MEM_RELEASE); ok = !st; }
    CHECK(ok, "NtAllocateVirtualMemory/NtFreeVirtualMemory (status %lx)", (long)st);

    HANDLE ev; LONG prev = -1; LARGE_INTEGER zero = { .QuadPart = 0 };
    st = NtCreateEvent(&ev, EVENT_ALL_ACCESS, NULL, 0 /* NotificationEvent */, FALSE);
    NTSTATUS w1 = NtWaitForSingleObject(ev, FALSE, &zero);
    NtSetEvent(ev, &prev);
    NTSTATUS w2 = NtWaitForSingleObject(ev, FALSE, &zero);
    NtClose(ev);
    CHECK(!st && w1 == STATUS_TIMEOUT && w2 == 0 && prev == 0, "NtCreateEvent/NtWaitForSingleObject/NtSetEvent (%lx %lx %lx %ld)", (long)st, (long)w1, (long)w2, prev);

    /* file I/O through NtCreateFile (11 arguments), NtWriteFile/NtReadFile (9) */
    WCHAR path[MAX_PATH], ntpath[MAX_PATH + 8];
    GetTempPathW(MAX_PATH, path); lstrcatW(path, L"calltest.tmp");
    lstrcpyW(ntpath, L"\\??\\"); lstrcatW(ntpath, path);
    UNICODE_STRING us; RtlInitUnicodeString(&us, ntpath);
    OBJECT_ATTRIBUTES oa; InitializeObjectAttributes(&oa, &us, OBJ_CASE_INSENSITIVE, NULL, NULL);
    IO_STATUS_BLOCK io; HANDLE fh = NULL; char buf[64] = { 0 }; LARGE_INTEGER off = { .QuadPart = 0 };
    st = NtCreateFile(&fh, GENERIC_READ | GENERIC_WRITE | DELETE | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, 0,
                      FILE_OVERWRITE_IF, FILE_SYNCHRONOUS_IO_NONALERT | FILE_DELETE_ON_CLOSE, NULL, 0);
    NTSTATUS sw = -1, sr = -1;
    if (!st) {
        sw = NtWriteFile(fh, NULL, NULL, NULL, &io, "box64ec syscall path", 20, &off, NULL);
        sr = NtReadFile(fh, NULL, NULL, NULL, &io, buf, sizeof(buf), &off, NULL);
        NtClose(fh);
    }
    CHECK(!st && !sw && !sr && !memcmp(buf, "box64ec syscall path", 20), "NtCreateFile/NtWriteFile/NtReadFile (%lx %lx %lx '%s')", (long)st, (long)sw, (long)sr, buf);

    /* an x64 APC delivered during an alertable NtDelayExecution: a callback during a direct syscall */
    apc_ran = 0;
    st = NtQueueApcThread(GetCurrentThread(), (PNTAPCFUNC)apc, 42, 2, 3);
    LARGE_INTEGER t = { .QuadPart = -10000 * 50 };
    NTSTATUS sd = NtDelayExecution(TRUE, &t);
    CHECK(!st && sd == STATUS_USER_APC && apc_ran == 1, "APC during alertable NtDelayExecution (%lx %lx ran %ld)", (long)st, (long)sd, apc_ran);

    /* the same with XMM6-15 checked around it: SleepEx is a native call */
    apc_ran = 0;
    NtQueueApcThread(GetCurrentThread(), (PNTAPCFUNC)apc, 42, 2, 3);
    bad = call_preserving((void *)SleepEx, (void *)50, TRUE, 0, 0);
    CHECK(!bad && apc_ran == 1, "XMM6-15/GPRs across SleepEx with an x64 APC (mask %x, ran %ld)", bad, apc_ran);

    /* MXCSR control bits set by native code are seen by x64 code */
    unsigned int old = _controlfp(0, 0);
    _controlfp(_RC_UP, _MCW_RC);
    unsigned int m; __asm__ volatile("stmxcsr %0" : "=m"(m));
    volatile double one = 1.0, three = 3.0; double q = one / three;
    _controlfp(old & _MCW_RC, _MCW_RC);
    unsigned int m2; __asm__ volatile("stmxcsr %0" : "=m"(m2));
    CHECK(((m >> 13) & 3) == 2 && ((m2 >> 13) & 3) == 0 && q > 0.3 , "MXCSR rounding from native _controlfp (%x then %x)", m, m2);

    printf("%s: %d failures\n", fails ? "FAILED" : "ALL PASSED", fails);
    return fails ? 1 : 0;
}
