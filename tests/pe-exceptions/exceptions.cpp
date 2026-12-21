/* Exception-path and system-font checks for x64 programs on ARM64EC Wine + box64ec.
 * Written for docs/m5/exception-loop.md: Steam's web helper died with EXCEPTION_STACK_OVERFLOW that
 * looked like an exception-dispatch loop; it was a font-initialisation recursion in Chromium (no
 * fonts in the host Wine). Each exception test runs many times and checks that the stack pointer is
 * the same afterwards (a leak per exception would show up as a drifting stack, like a loop).
 * suspend_context: GetThreadContext of a suspended thread must give an Rsp inside its stack
 * (box64ec reported its emulator stack before patches/box64/0033; Chromium's sampling profiler
 * then faulted copying the stack).
 * Usage: exceptions-x86_64.exe [test]   (no argument: all tests; exit code = number of failures) */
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
    for (int i = 0; i < 10000; i++)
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
    { "suspend_context", test_suspend_context }, { "spin", test_spin },
};

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IONBF, 0);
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
