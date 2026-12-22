/* Exception-path and system-font checks for x64 programs on ARM64EC Wine + box64ec.
 * Written for docs/m5/exception-loop.md: Steam's web helper died with EXCEPTION_STACK_OVERFLOW that
 * looked like an exception-dispatch loop; it was a font-initialisation recursion in Chromium (no
 * fonts in the host Wine). Each exception test runs many times and checks that the stack pointer is
 * the same afterwards (a leak per exception would show up as a drifting stack, like a loop).
 * suspend_context: GetThreadContext of a suspended thread must give an Rsp inside its stack
 * (box64ec reported its emulator stack before patches/box64/0033; Chromium's sampling profiler
 * then faulted copying the stack).
 * suspend_state, suspend_set: the registers of a suspended thread survive, and SetThreadContext
 * redirects it (docs/m5/suspend-context.md).
 * suspend_hang: a suspended thread always delivers its context, whatever it was doing (docs/m5/suspend-hang.md).
 * Usage: exceptions-x86_64.exe [test]   (no argument: all tests; exit code = number of failures).
 * EXC_DELAY=<ms>: wait first, to attach a debugger
 * EXC_ROUNDS=<n>: suspends in suspend_context and suspend_state (default 10000; about 25 ms each on
 * the phone with lldb attached, every suspend is a signal that goes through the debugger)
 * HANG_ROUNDS=<n>, HANG_MODE=<bits>, HANG_WAIT=1: see suspend_hang */
#include <winsock2.h>
#include <windows.h>
#include <iphlpapi.h>
#include <dwrite.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdexcept>

static int failures;
#define CHECK(c, ...) do { if (!(c)) { printf("  FAIL: " __VA_ARGS__); printf("\n"); failures++; } } while (0)
static const int N = 2000;
static int suspend_rounds = 10000;   /* EXC_ROUNDS */

static __attribute__((noinline)) void *sp_now(void) { volatile char c; return (void *)&c; }

/* 1. vectored handler fixes an access violation and continues (context modified) */
static volatile LONG veh_hits;
static LONG CALLBACK veh_skip(EXCEPTION_POINTERS *ep)
{
    if (ep->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION)
    {
        InterlockedIncrement(&veh_hits);
        ep->ContextRecord->Rax = 42;              /* result for the faulting function */
        ep->ContextRecord->Rip = *(DWORD64 *)ep->ContextRecord->Rsp; /* return to caller */
        ep->ContextRecord->Rsp += 8;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
#if defined(__x86_64__) && !defined(__arm64ec__)
static __attribute__((noinline, naked)) int fault_read(void)
{
    __asm__("xorl %eax, %eax\n\tmovl (%rax), %eax\n\tret");
}
#else  /* ARM64EC reference build: no x64 code to fix up, skip this test */
static int fault_read(void) { InterlockedIncrement(&veh_hits); return 42; }
#endif
static void test_veh_continue(void)
{
    void *h = AddVectoredExceptionHandler(1, veh_skip);
    void *sp0 = sp_now();
    int sum = 0;
    for (int i = 0; i < N; i++) sum += fault_read();
    CHECK(sum == 42 * N, "sum %d", sum);
    CHECK(veh_hits == N, "hits %ld", veh_hits);
    CHECK(sp_now() == sp0, "stack moved %p -> %p", sp0, sp_now());
    RemoveVectoredExceptionHandler(h);
}

/* 2. guard page touched, STATUS_GUARD_PAGE_VIOLATION handled by a vectored handler */
static volatile LONG guard_hits;
static LONG CALLBACK veh_guard(EXCEPTION_POINTERS *ep)
{
    if (ep->ExceptionRecord->ExceptionCode == STATUS_GUARD_PAGE_VIOLATION)
    {
        InterlockedIncrement(&guard_hits);
        return EXCEPTION_CONTINUE_EXECUTION;   /* guard flag is cleared: the retry succeeds */
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
static void test_guard_page(void)
{
    void *h = AddVectoredExceptionHandler(1, veh_guard);
    char *p = (char *)VirtualAlloc(NULL, 0x10000, MEM_COMMIT, PAGE_READWRITE);
    void *sp0 = sp_now();
    DWORD old;
    for (int i = 0; i < N; i++)
    {
        VirtualProtect(p + 0x1000 * (i % 8), 0x1000, PAGE_READWRITE | PAGE_GUARD, &old);
        ((volatile char *)p)[0x1000 * (i % 8) + 5] = (char)i;
    }
    CHECK(guard_hits == N, "guard hits %ld", guard_hits);
    CHECK(sp_now() == sp0, "stack moved %p -> %p", sp0, sp_now());
    VirtualFree(p, 0, MEM_RELEASE);
    RemoveVectoredExceptionHandler(h);
}

/* 3. C++ throw/catch, also across a native ARM64EC qsort calling an x64 comparator */
static __attribute__((noinline)) void thrower(int i) { throw std::runtime_error(i & 1 ? "odd" : "even"); }
static int cmp_throw(const void *a, const void *b)
{
    if (*(const int *)a == 7 || *(const int *)b == 7) thrower(7);
    return *(const int *)a - *(const int *)b;
}
static void test_cxx(void)
{
    void *sp0 = sp_now();
    int caught = 0, caught_q = 0;
    for (int i = 0; i < N; i++) { try { thrower(i); } catch (const std::exception &e) { caught++; } }
    for (int i = 0; i < N / 10; i++)
    {
        int v[16]; for (int j = 0; j < 16; j++) v[j] = 15 - j;
        try { qsort(v, 16, sizeof(int), cmp_throw); } catch (const std::exception &e) { caught_q++; }
    }
    CHECK(caught == N, "caught %d", caught);
    CHECK(caught_q == N / 10, "caught through qsort %d", caught_q);
    CHECK(sp_now() == sp0, "stack moved %p -> %p", sp0, sp_now());
}

/* 4. exception raised inside a vectored handler (nested), caught by a C++ try in the handler */
static volatile LONG nested_hits;
static LONG CALLBACK veh_nested(EXCEPTION_POINTERS *ep)
{
    if (ep->ExceptionRecord->ExceptionCode == 0xE0000001)
    {
        try { thrower(1); } catch (...) { InterlockedIncrement(&nested_hits); }
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
static void test_nested(void)
{
    void *h = AddVectoredExceptionHandler(1, veh_nested);
    void *sp0 = sp_now();
    for (int i = 0; i < N; i++) RaiseException(0xE0000001, 0, 0, NULL);
    CHECK(nested_hits == N, "nested %ld", nested_hits);
    CHECK(sp_now() == sp0, "stack moved %p -> %p", sp0, sp_now());
    RemoveVectoredExceptionHandler(h);
}

/* 5. stack probes (__chkstk) growing the stack of a fresh thread through its guard page */
static __attribute__((noinline)) int deep(int n)
{
    volatile char buf[12000];   /* > 1 page: __chkstk probes */
    buf[0] = (char)n; buf[sizeof(buf) - 1] = (char)n;
    return n ? deep(n - 1) + buf[0] : buf[sizeof(buf) - 1];
}
static DWORD WINAPI deep_thread(void *arg) { return deep((int)(INT_PTR)arg) >= 0 ? 0 : 1; }
static void test_stack_growth(void)
{
    for (int i = 0; i < 20; i++)
    {
        HANDLE t = CreateThread(NULL, 1 << 20, deep_thread, (void *)(INT_PTR)60, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
        DWORD code = 99;
        WaitForSingleObject(t, INFINITE); GetExitCodeThread(t, &code); CloseHandle(t);
        CHECK(code == 0, "thread exit %lu", code);
    }
}

/* 6. vectored continue handler is called after a handled exception */
static volatile LONG cont_hits;
static LONG CALLBACK vch(EXCEPTION_POINTERS *ep)
{
    if (ep->ExceptionRecord->ExceptionCode == 0xE0000002) InterlockedIncrement(&cont_hits);
    return EXCEPTION_CONTINUE_SEARCH;
}
static LONG CALLBACK veh_e2(EXCEPTION_POINTERS *ep)
{
    return ep->ExceptionRecord->ExceptionCode == 0xE0000002 ? EXCEPTION_CONTINUE_EXECUTION : EXCEPTION_CONTINUE_SEARCH;
}
static void test_continue_handler(void)
{
    void *h1 = AddVectoredExceptionHandler(1, veh_e2), *h2 = AddVectoredContinueHandler(1, vch);
    void *sp0 = sp_now();
    for (int i = 0; i < N; i++) RaiseException(0xE0000002, 0, 0, NULL);
    /* Windows calls continue handlers after a handler returned EXCEPTION_CONTINUE_EXECUTION; Wine's ntdll
     * never calls them (on every architecture), so this is reported, not counted as a failure */
    printf("  continue handler calls: %ld of %d%s\n", cont_hits, N, cont_hits == N ? "" : " (known Wine gap)");
    CHECK(sp_now() == sp0, "stack moved %p -> %p", sp0, sp_now());
    RemoveVectoredContinueHandler(h2); RemoveVectoredExceptionHandler(h1);
}

/* 7. the condition behind Steam's crash 2: the NONCLIENTMETRICS fonts must exist for GDI and DirectWrite.
 * Chromium (gfx::win system fonts) creates each of the five fonts and falls back to the default
 * (message) font when a face is missing, which is the font being initialised: endless recursion. */
static void test_system_fonts(void)
{
    NONCLIENTMETRICSW ncm = { sizeof(ncm) };
    CHECK(SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0), "SPI_GETNONCLIENTMETRICS");
    const LOGFONTW *lf[5] = { &ncm.lfCaptionFont, &ncm.lfSmCaptionFont, &ncm.lfMenuFont, &ncm.lfStatusFont, &ncm.lfMessageFont };
    IDWriteFactory *factory = NULL;
    IDWriteFontCollection *coll = NULL;
    HRESULT hr = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown **)&factory);
    CHECK(SUCCEEDED(hr), "DWriteCreateFactory %#lx", hr);
    if (factory) factory->GetSystemFontCollection(&coll, FALSE);
    printf("  DirectWrite system families: %u\n", coll ? coll->GetFontFamilyCount() : 0);
    CHECK(coll && coll->GetFontFamilyCount() > 0, "no DirectWrite system fonts");
    HDC dc = GetDC(NULL);
    for (int i = 0; i < 5; i++)
    {
        WCHAR face[LF_FACESIZE] = L"";
        HFONT f = CreateFontIndirectW(lf[i]);
        HGDIOBJ old = SelectObject(dc, f);
        GetTextFaceW(dc, LF_FACESIZE, face);
        TEXTMETRICW tm = {};
        BOOL tmok = GetTextMetricsW(dc, &tm);
        SelectObject(dc, old); DeleteObject(f);
        UINT32 index = 0; BOOL exists = FALSE;
        if (coll) coll->FindFamilyName(lf[i]->lfFaceName, &index, &exists);
        printf("  font %d: \"%ls\" %ld -> GDI \"%ls\" height %ld, DirectWrite %s\n", i, lf[i]->lfFaceName,
               lf[i]->lfHeight, face, tmok ? tm.tmHeight : -1, exists ? "found" : "MISSING");
        CHECK(tmok && tm.tmHeight > 0, "GDI has no font for \"%ls\"", lf[i]->lfFaceName);
        CHECK(exists, "DirectWrite has no family \"%ls\"", lf[i]->lfFaceName);
    }
    ReleaseDC(NULL, dc);
    if (coll) coll->Release();
    if (factory) factory->Release();
}

/* 8. owner PID of a loopback TCP connection (Steam's WebUI transport checks the web helper's PID this way) */
static void test_tcp_owner(void)
{
    WSADATA wsa; WSAStartup(MAKEWORD(2, 2), &wsa);
    SOCKET l = socket(AF_INET, SOCK_STREAM, 0), c = socket(AF_INET, SOCK_STREAM, 0), a;
    sockaddr_in sa = {}; int len = sizeof(sa);
    sa.sin_family = AF_INET; sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    bind(l, (sockaddr *)&sa, sizeof(sa)); listen(l, 1); getsockname(l, (sockaddr *)&sa, &len);
    CHECK(!connect(c, (sockaddr *)&sa, sizeof(sa)), "connect %d", WSAGetLastError());
    a = accept(l, NULL, NULL);
    sockaddr_in cl = {}; len = sizeof(cl); getsockname(c, (sockaddr *)&cl, &len);
    DWORD size = 0; GetExtendedTcpTable(NULL, &size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_ALL, 0);
    MIB_TCPTABLE_OWNER_PID *t = (MIB_TCPTABLE_OWNER_PID *)malloc(size + 4096); size += 4096;
    DWORD err = GetExtendedTcpTable(t, &size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_ALL, 0);
    CHECK(!err, "GetExtendedTcpTable %lu", err);
    int found = 0;
    for (DWORD i = 0; !err && i < t->dwNumEntries; i++)
    {
        MIB_TCPROW_OWNER_PID *r = &t->table[i];
        if (r->dwLocalPort != cl.sin_port && r->dwRemotePort != cl.sin_port) continue;
        printf("  %lu.%lu.%lu.%lu:%u -> port %u state %lu pid %lu (self %lu)\n", r->dwLocalAddr & 0xff,
               (r->dwLocalAddr >> 8) & 0xff, (r->dwLocalAddr >> 16) & 0xff, r->dwLocalAddr >> 24,
               ntohs((u_short)r->dwLocalPort), ntohs((u_short)r->dwRemotePort), r->dwState, r->dwOwningPid,
               GetCurrentProcessId());
        found++;
        CHECK(r->dwOwningPid == GetCurrentProcessId(), "owner pid %lu", r->dwOwningPid);
    }
    CHECK(found == 2, "connection rows found: %d (of %lu)", found, err ? 0 : t->dwNumEntries);
    free(t); closesocket(a); closesocket(c); closesocket(l); WSACleanup();
}

/* 9. sampling profiler pattern (Chromium's base::StackSamplingProfiler, found in Steam's web helper):
 * suspend a thread, GetThreadContext, check that Rsp lies inside the thread's stack (TEB StackBase and
 * DeallocationStack), copy from Rsp up to StackBase, resume. The target thread alternates between x64
 * code (busy loop), waits (syscalls) and native calls. */
struct tbi_t { LONG ExitStatus; void *TebBaseAddress; void *pid, *tid; ULONG_PTR AffinityMask; LONG Priority, BasePriority; };
static volatile LONG stop_target;
static DWORD WINAPI sample_target(void *arg)
{
    HANDLE ev = CreateEventW(NULL, FALSE, FALSE, NULL);
    volatile unsigned long x = 0;
    while (!stop_target)
    {
        for (int i = 0; i < 20000; i++) x += i;                 /* x64 code */
        WaitForSingleObject(ev, 1);                               /* syscall */
        SwitchToThread();
        char buf[64]; sprintf(buf, "%lu", (unsigned long)x);      /* native msvcrt/ucrt code */
    }
    CloseHandle(ev);
    return 0;
}
static void test_suspend_context(void)
{
    HANDLE t = CreateThread(NULL, 0, sample_target, NULL, 0, NULL);
    tbi_t tbi;
    typedef LONG (WINAPI *qit_fn)(HANDLE, int, void *, ULONG, ULONG *);
    qit_fn qit = (qit_fn)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationThread");
    Sleep(20);
    CHECK(!qit(t, 0 /* ThreadBasicInformation */, &tbi, sizeof(tbi), NULL), "NtQueryInformationThread");
    NT_TIB *tib = (NT_TIB *)tbi.TebBaseAddress;
    char *base = (char *)tib->StackBase, *dealloc = *(char **)((char *)tbi.TebBaseAddress + 0x1478);
    printf("  target stack %p-%p\n", dealloc, base);
    static char copy[1 << 20];
    int bad = 0, samples = 0;
    for (int i = 0; i < suspend_rounds; i++)
    {
        if (SuspendThread(t) == (DWORD)-1) { CHECK(0, "SuspendThread"); break; }
        CONTEXT ctx = {}; ctx.ContextFlags = CONTEXT_FULL;
        if (GetThreadContext(t, &ctx))
        {
            samples++;
            char *sp = (char *)ctx.Rsp;
            if (sp < dealloc || sp >= base)
            {
                if (bad++ < 5)
                {
                    HMODULE mod = NULL; WCHAR name[MAX_PATH] = L"?";
                    MEMORY_BASIC_INFORMATION mbi = {};
                    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                       (LPCWSTR)ctx.Rip, &mod);
                    if (mod) GetModuleFileNameW(mod, name, MAX_PATH);
                    VirtualQuery(sp, &mbi, sizeof(mbi));
                    printf("  sample %d: Rsp %p outside stack %p-%p, Rip %p = %ls+%#llx, Rbp %p; Rsp in region %p+%#llx state %#lx prot %#lx\n",
                           i, sp, dealloc, base, (void *)ctx.Rip, wcsrchr(name, '\\') ? wcsrchr(name, '\\') + 1 : name,
                           (unsigned long long)(ctx.Rip - (DWORD64)mod), (void *)ctx.Rbp, mbi.AllocationBase,
                           (unsigned long long)((char *)mbi.BaseAddress - (char *)mbi.AllocationBase), mbi.State, mbi.Protect);
                }
            }
            else memcpy(copy, sp, base - sp < (long)sizeof(copy) ? base - sp : sizeof(copy));   /* faults if unreadable */
        }
        ResumeThread(t);
        if (!(i % 16)) Sleep(1);
    }
    stop_target = 1;
    WaitForSingleObject(t, INFINITE); CloseHandle(t);
    printf("  %d samples, %d with Rsp outside the stack\n", samples, bad);
    CHECK(bad == 0, "%d samples with Rsp outside the stack", bad);
    CHECK(samples > 0, "no samples");
}

/* 9b. the registers of a suspended thread survive: x64 loops with known results in integer, SSE and x87
 * registers, and native calls (through the entry and exit thunks), while another thread suspends it. */
static volatile LONG stop_state, state_rounds, state_wrong;
static DWORD WINAPI state_target(void *arg)
{
    HANDLE ev = CreateEventW(NULL, TRUE, TRUE, NULL);
    SetEvent(ev);
    while (!stop_state)
    {
        unsigned long long a = 1, b = 0x123456789abcdefULL;
        double d = 0.0; long double l = 0.0L;
        for (int i = 1; i <= 3000; i++)
        {
            a = a * 6364136223846793005ULL + i; b ^= a >> 7; b = b << 5 | b >> 59;
            d += i * 0.5; l += i;
        }
        static unsigned long long a0, b0;
        if (!a0) { a0 = a; b0 = b; }
        char buf[64];
        int n = sprintf(buf, "%d %s %.1f", 4242, "text", d);
        DWORD w = WaitForSingleObject(ev, 1000);
        LARGE_INTEGER c;
        BOOL q = QueryPerformanceCounter(&c);
        if (a != a0 || b != b0 || d != 2250750.0 || l != 4501500.0L || w || !q ||
            n != 19 || strcmp(buf, "4242 text 2250750.0"))
            if (InterlockedIncrement(&state_wrong) <= 5)
                printf("  wrong: a %llx/%llx b %llx/%llx d %.17g l %.17g (off by %g) wait %lu q %d n %d \"%s\"\n",
                       a, a0, b, b0, d, (double)l, (double)(l - 4501500.0L), w, q, n, buf);
        InterlockedIncrement(&state_rounds);
    }
    CloseHandle(ev);
    return 0;
}
static void test_suspend_state(void)
{
    HANDLE t = CreateThread(NULL, 0, state_target, NULL, 0, NULL);
    while (state_rounds < 3) Sleep(1);
    LONG first = state_rounds;
    int samples = 0;
    for (int i = 0; i < suspend_rounds; i++)
    {
        SuspendThread(t);
        CONTEXT ctx = {}; ctx.ContextFlags = CONTEXT_FULL;
        if (i % 4)                                                  /* or suspend/resume without waiting for it */
        {
            if (GetThreadContext(t, &ctx)) samples++;
            else { CHECK(0, "round %d: GetThreadContext %lu", i, GetLastError()); break; }
        }
        ResumeThread(t);
        if (!(i % 16)) Sleep(1);
    }
    stop_state = 1;
    CHECK(!WaitForSingleObject(t, 20000), "the thread did not end"); CloseHandle(t);
    printf("  %d samples, %ld rounds, %ld wrong\n", samples, state_rounds - first, state_wrong);
    CHECK(samples == suspend_rounds - (suspend_rounds + 3) / 4, "%d samples", samples);
    CHECK(!state_wrong, "%ld rounds with wrong results", state_wrong);
}

#if defined(__x86_64__) && !defined(__arm64ec__)
/* 9c. SetThreadContext of a suspended thread in x64 code (how .NET's GC redirects a thread): the loop
 * only ends when Rbx is changed from outside, then the thread goes on at the new Rip. */
static volatile LONG redirect_state;
static DWORD WINAPI redirect_target(void *arg)
{
    unsigned long long marker = 0;
    __asm__ __volatile__("xorl %%ebx, %%ebx\n\t"
                         "leaq 2f(%%rip), %%rdx\n\t"
                         "movl $1, %1\n"
                         "1:\tincq %%rax\n\t"
                         "testq %%rbx, %%rbx\n\t"
                         "jz 1b\n\t"
                         "xorl %%ebx, %%ebx\n\t"        /* skipped by the new Rip */
                         "2:\tmovq %%rbx, %0\n"
                         : "=r"(marker), "=m"(redirect_state) : : "rax", "rbx", "rdx", "cc", "memory");
    return marker == 0x1122334455667788ULL ? 77 : 1;
}
static void test_suspend_set(void)
{
    int ok = 0;
    for (int i = 0; i < 200; i++)
    {
        redirect_state = 0;
        HANDLE t = CreateThread(NULL, 0, redirect_target, NULL, 0, NULL);
        while (!redirect_state) SwitchToThread();
        for (int n = 0; n < i % 5; n++) SwitchToThread();
        CONTEXT ctx = {}; ctx.ContextFlags = CONTEXT_FULL;
        SuspendThread(t);
        if (GetThreadContext(t, &ctx))
        {
            ctx.Rbx = 0x1122334455667788ULL;
            ctx.Rip = ctx.Rdx;
            CHECK(SetThreadContext(t, &ctx), "SetThreadContext %lu", GetLastError());
        }
        ResumeThread(t);
        DWORD code = 0;
        if (WaitForSingleObject(t, 5000)) { CHECK(0, "round %d: the thread did not leave the loop", i); break; }
        GetExitCodeThread(t, &code); CloseHandle(t);
        ok += code == 77;
    }
    printf("  %d of 200 threads redirected\n", ok);
    CHECK(ok == 200, "%d of 200", ok);
}
#endif

#if defined(__x86_64__) && !defined(__arm64ec__)
/* 9d. a suspended thread must always deliver its context, and must not hold a lock that the suspending
 * thread needs. The target blocks for short times, loads and frees DLLs and runs fresh code (which
 * box64ec must translate, under its lock); three more threads run fresh code too, so that the lock is
 * contended; the sampler itself runs fresh code while the target is suspended, as a real one does the
 * first times. The watchdog (the main thread) reports what every thread was doing when nothing moved
 * for 10 s and ends the process. HANG_MODE: bits of what the target does (1 waits, 2 DLLs, 4 fresh code,
 * 8 VirtualAlloc/VirtualProtect, 16 exceptions, 128 file names), 32 no other threads, 64 no fresh code in the
 * sampler, 256 the sampler looks up a file name while the target is suspended (Windows has no lock there
 * that a suspended thread can hold; Wine's unix code has some). Default 415: all but 32 and 64.
 * HANG_WAIT=1: stay in the hang, to look at it with a debugger. */
static int hang_mode = 415, hang_rounds = 20000;
static volatile LONG hang_stop, hang_step[5], hang_loops[5], hang_samples;
enum { S_IDLE, S_WAIT, S_LOAD, S_FREE, S_FRESH, S_VM, S_EXC, S_FILE, S_SUSPEND, S_GET, S_RESUME, S_COUNT };
static const char *const hang_names[S_COUNT] = { "x64 code", "WaitForSingleObject", "LoadLibrary", "FreeLibrary",
    "fresh code", "VirtualAlloc", "exception", "NtQueryAttributesFile", "SuspendThread", "GetThreadContext", "ResumeThread" };

/* the system call alone: the Win32 functions take the PEB lock, which a suspended thread can hold on Windows too */
struct ustr_t { USHORT len, max; const WCHAR *buf; };
struct objattr_t { ULONG len; HANDLE root; ustr_t *name; ULONG attr; void *sd, *qos; };
static LONG (WINAPI *query_attributes)(objattr_t *, void *);
static void look_up_file(void)
{
    static const WCHAR path[] = L"\\??\\C:\\windows\\system32\\no such file.txt";
    ustr_t name = { sizeof(path) - 2, sizeof(path), path };
    objattr_t attr = { sizeof(attr), NULL, &name, 0x40, NULL, NULL };
    LONGLONG info[8];
    query_attributes(&attr, info);
}

/* new code each time: mov eax,n; add eax,1 ... ; ret, in blocks joined by jumps */
static int run_fresh(unsigned char *page, unsigned *pos, int n)
{
    if (*pos + 256 > 65536) { *pos = 0; }
    unsigned char *c = page + *pos, *p = c;
    *p++ = 0xb8; memcpy(p, &n, 4); p += 4;
    for (int i = 0; i < 12; i++) { *p++ = 0x83; *p++ = 0xc0; *p++ = 0x01; *p++ = 0xeb; *p++ = 0x01; *p++ = 0xcc; }
    *p++ = 0xc3;
    *pos += 256;
    FlushInstructionCache(GetCurrentProcess(), c, 256);
    return ((int (*)(void))c)();
}
static DWORD WINAPI hang_fresh_thread(void *arg)
{
    int id = (int)(INT_PTR)arg, n = 0; unsigned pos = 0;
    unsigned char *page = (unsigned char *)VirtualAlloc(NULL, 65536, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    hang_step[id] = S_FRESH;
    while (!hang_stop)
    {
        if (run_fresh(page, &pos, n) != n + 12) { InterlockedIncrement((LONG *)&failures); break; }
        n++; hang_loops[id]++;
        if (!(n % 64)) Sleep(1);
    }
    hang_step[id] = S_IDLE;
    return 0;
}
static DWORD WINAPI hang_target(void *arg)
{
    static const WCHAR *const dlls[] = { L"version.dll", L"dbghelp.dll", L"winmm.dll", L"dnsapi.dll" };
    HANDLE ev = CreateEventW(NULL, FALSE, FALSE, NULL);
    unsigned char *page = (unsigned char *)VirtualAlloc(NULL, 65536, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    unsigned pos = 0;
    volatile unsigned long x = 0;
    for (int n = 0; !hang_stop; n++)
    {
        hang_step[0] = S_IDLE;
        for (int i = 0; i < 500; i++) x += i;
        if (hang_mode & 1)
        {
            hang_step[0] = S_WAIT;
            for (int i = 0; i < 20; i++) { SetEvent(ev); WaitForSingleObject(ev, INFINITE); }
            WaitForSingleObject(ev, n & 1);
        }
        if ((hang_mode & 2) && !(n % 4))
        {
            hang_step[0] = S_LOAD; HMODULE m = LoadLibraryW(dlls[n / 4 % 4]);
            hang_step[0] = S_FREE; if (m) FreeLibrary(m);
        }
        if (hang_mode & 4)
        {
            hang_step[0] = S_FRESH;
            for (int i = 0; i < 8; i++)
                if (run_fresh(page, &pos, n) != n + 12) InterlockedIncrement((LONG *)&failures);
        }
        if (hang_mode & 8)
        {
            DWORD old;
            hang_step[0] = S_VM;
            void *p = VirtualAlloc(NULL, 65536, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
            VirtualProtect(p, 4096, PAGE_READONLY, &old); VirtualFree(p, 0, MEM_RELEASE);
        }
        if (hang_mode & 16) { hang_step[0] = S_EXC; if (fault_read() != 42) InterlockedIncrement((LONG *)&failures); }
        if (hang_mode & 128) { hang_step[0] = S_FILE; for (int i = 0; i < 30; i++) look_up_file(); }
        hang_loops[0]++;
    }
    CloseHandle(ev);
    return 0;
}
static DWORD WINAPI hang_sampler(void *arg)
{
    HANDLE t = arg;
    unsigned char *page = (unsigned char *)VirtualAlloc(NULL, 65536, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    unsigned pos = 0;
    for (int i = 0; i < hang_rounds && !hang_stop; i++)
    {
        CONTEXT ctx = {}; ctx.ContextFlags = CONTEXT_FULL;
        hang_step[4] = S_SUSPEND; SuspendThread(t);
        hang_step[4] = S_GET; if (!GetThreadContext(t, &ctx)) InterlockedIncrement((LONG *)&failures);
        if (!(hang_mode & 64)) { hang_step[4] = S_FRESH; run_fresh(page, &pos, i); }
        if (hang_mode & 256) { hang_step[4] = S_FILE; look_up_file(); }
        hang_step[4] = S_RESUME; ResumeThread(t);
        hang_step[4] = S_IDLE; hang_samples = i + 1;
        if (!(i % 4)) Sleep(1);                              /* and 0 to about 200 us, so that the target gets on */
        else { LARGE_INTEGER a, b, f; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&a); LONGLONG d = f.QuadPart * ((i * 37) % 200) / 1000000;
               do QueryPerformanceCounter(&b); while (b.QuadPart - a.QuadPart < d); }
    }
    return 0;
}
static void hang_report(int hung)
{
    char buf[512]; DWORD n; int len = 0;
    len = snprintf(buf, sizeof(buf), "  %s after %ld samples: sampler in %s, target in %s (%ld loops), other threads %ld %ld %ld loops\n",
                   hung ? "HANG" : "start", hang_samples, hang_names[hang_step[4]], hang_names[hang_step[0]],
                   hang_loops[0], hang_loops[1], hang_loops[2], hang_loops[3]);
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), buf, len, &n, NULL);
}
static void test_suspend_hang(void)
{
    if (getenv("HANG_MODE")) hang_mode = atoi(getenv("HANG_MODE"));
    if (getenv("HANG_ROUNDS")) hang_rounds = atoi(getenv("HANG_ROUNDS"));
    int stay = getenv("HANG_WAIT") != NULL;
    query_attributes = (LONG (WINAPI *)(objattr_t *, void *))GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryAttributesFile");
    void *veh = AddVectoredExceptionHandler(1, veh_skip);
    HANDLE o[3] = {}, t, s;
    hang_report(0);                                         /* translated now, not when the lock is stuck */
    t = CreateThread(NULL, 0, hang_target, NULL, 0, NULL);
    for (int i = 0; i < 3 && !(hang_mode & 32); i++) o[i] = CreateThread(NULL, 0, hang_fresh_thread, (void *)(INT_PTR)(i + 1), 0, NULL);
    s = CreateThread(NULL, 0, hang_sampler, t, 0, NULL);
    LONG last = -1; int still = 0;
    while (WaitForSingleObject(s, 1000) == WAIT_TIMEOUT)
    {
        still = hang_samples == last ? still + 1 : 0;
        last = hang_samples;
        if (still < 10) continue;
        hang_report(1);
        if (stay) Sleep(INFINITE);
        TerminateProcess(GetCurrentProcess(), 99);
    }
    hang_stop = 1;
    CHECK(!WaitForSingleObject(t, 10000), "the target did not end (in %s)", hang_names[hang_step[0]]);
    for (int i = 0; i < 3; i++) if (o[i]) CHECK(!WaitForSingleObject(o[i], 10000), "thread %d did not end", i + 1);
    RemoveVectoredExceptionHandler(veh);
    printf("  %ld samples, %ld target loops, no hang\n", hang_samples, hang_loops[0]);
}
#endif

/* 10. not a check: a CPU-bound x64 loop, to tell the dynarec from the interpreter (BOX64_DYNAREC=0) */
static void test_spin(void)
{
    volatile unsigned long long x = 1;
    for (int i = 0; i < 50000000; i++) x = x * 6364136223846793005ULL + i;
    printf("  spin result %llx\n", (unsigned long long)x);
}

static const struct { const char *name; void (*fn)(void); } tests[] = {
    { "veh_continue", test_veh_continue }, { "guard_page", test_guard_page }, { "cxx", test_cxx },
    { "nested", test_nested }, { "stack_growth", test_stack_growth },
    { "continue_handler", test_continue_handler }, { "system_fonts", test_system_fonts }, { "tcp_owner", test_tcp_owner },
    { "suspend_context", test_suspend_context }, { "suspend_state", test_suspend_state },
#if defined(__x86_64__) && !defined(__arm64ec__)
    { "suspend_set", test_suspend_set }, { "suspend_hang", test_suspend_hang },
#endif
    { "spin", test_spin },
};

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    if (getenv("EXC_ROUNDS")) suspend_rounds = atoi(getenv("EXC_ROUNDS"));
    if (getenv("EXC_DELAY")) Sleep(atoi(getenv("EXC_DELAY")));   /* ms, time to attach a debugger */
    for (auto &t : tests)
    {
        if (argc > 1 && strcmp(argv[1], t.name)) continue;
        int before = failures;
        DWORD t0 = GetTickCount();
        printf("%s\n", t.name);
        t.fn();
        printf("%s: %s (%lu ms)\n", t.name, failures == before ? "ok" : "FAILED", GetTickCount() - t0);
    }
    printf("%d failure(s)\n", failures);
    return failures;
}
