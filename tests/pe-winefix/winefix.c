/* Wine behaviour that 64-bit games depend on, one test per word on the command line:
 *   job       TerminateJobObject with an ended child that only a member's handle keeps alive
 *             (the server used the freed list entry of the child: its assert ends the whole app)
 *   heap      the first region of the process heap is 1 MB, so a short read past a block stays in it
 *   topology  GetLogicalProcessorInformationEx names only processors that exist, each once per level
 *   lookup    missing and wrong-case file names: right answers while files come and go, and the time
 *   cursor    SetCursor with the current, another, no and a destroyed cursor, and the time
 *   suspend   SuspendThread/GetThreadContext over and over: registers and memory of the stopped thread agree
 *   roots     what a garbage collector does with a suspended thread: every register that the thread's x64 code
 *             keeps a pointer in is in the context or on the stack from Rsp up, also inside system calls
 *   commit    MEM_COMMIT and MEM_DECOMMIT of single 4 KB pages: addresses, neighbours, zeroed pages
 *   cs        time of EnterCriticalSection/LeaveCriticalSection and of the same as inline x64 code
 *   fpu       what MXCSR.DAZ and MXCSR.FTZ do in this program's own code
 * Prints "PASS name" or "FAIL name"; the exit code is the number of failed tests. */
#include <windows.h>
#include <winternl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __aarch64__
#define Rip Pc
#define Rsp Sp
#define Rbx X19
#endif

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf( "  wrong: " __VA_ARGS__ ); printf( "\n" ); fails++; } } while (0)

static double now_us(void)
{
    LARGE_INTEGER c, f;
    QueryPerformanceCounter( &c ); QueryPerformanceFrequency( &f );
    return c.QuadPart * 1e6 / f.QuadPart;
}

/* ---- job ---- */
static HANDLE start_self( const char *arg, DWORD flags )
{
    char self[MAX_PATH], cmd[MAX_PATH + 64];
    STARTUPINFOA si = { sizeof(si) };
    PROCESS_INFORMATION pi;

    GetModuleFileNameA( NULL, self, sizeof(self) );
    sprintf( cmd, "\"%s\" %s", self, arg );
    if (!CreateProcessA( NULL, cmd, NULL, NULL, FALSE, flags, NULL, NULL, &si, &pi ))
    {
        printf( "  CreateProcess: %lu\n", GetLastError() );
        return NULL;
    }
    if (flags & CREATE_SUSPENDED) return pi.hThread;  /* the process handle stays open too */
    CloseHandle( pi.hThread );
    return pi.hProcess;
}

static void job_member(void)  /* starts a child, waits until it has ended, keeps the handle */
{
    HANDLE ready = OpenEventA( EVENT_ALL_ACCESS, FALSE, "winefix_ready" ), child = start_self( "nothing", 0 );
    WaitForSingleObject( child, INFINITE );
    SetEvent( ready );
    Sleep( INFINITE );
}

static void test_job(void)
{
    char self[MAX_PATH], cmd[MAX_PATH + 64];
    STARTUPINFOA si = { sizeof(si) };
    PROCESS_INFORMATION pi;
    HANDLE ready = CreateEventA( NULL, FALSE, FALSE, "winefix_ready" );
    int i, nested;

    GetModuleFileNameA( NULL, self, sizeof(self) );
    sprintf( cmd, "\"%s\" member", self );
    for (i = 0; i < 6; i++)
    {
        HANDLE job = CreateJobObjectA( NULL, NULL );
        DWORD code = 0;

        nested = i & 1;  /* also through a child job */
        CHECK( CreateProcessA( NULL, cmd, NULL, NULL, FALSE, CREATE_SUSPENDED, NULL, NULL, &si, &pi ), "CreateProcess" );
        CHECK( AssignProcessToJobObject( job, pi.hProcess ), "AssignProcessToJobObject %lu", GetLastError() );
        if (nested)
        {
            HANDLE job2 = CreateJobObjectA( NULL, NULL );
            AssignProcessToJobObject( job2, pi.hProcess );
            CloseHandle( job2 );
        }
        ResumeThread( pi.hThread );
        CHECK( !WaitForSingleObject( ready, 20000 ), "member not ready" );
        CHECK( TerminateJobObject( job, 77 ), "TerminateJobObject %lu", GetLastError() );
        CHECK( !WaitForSingleObject( pi.hProcess, 5000 ), "member still runs" );
        GetExitCodeProcess( pi.hProcess, &code );
        CHECK( code == 77, "exit code %lu", code );
        CloseHandle( pi.hThread ); CloseHandle( pi.hProcess ); CloseHandle( job );
    }
    printf( "  %d jobs ended\n", i );
}

/* ---- heap ---- */
static void test_heap(void)
{
    char *heap = (char *)GetProcessHeap(), *end = heap;
    MEMORY_BASIC_INFORMATION mbi;
    SIZE_T reserved = 0;
    int i, at_end = 0, blocks = 0;

    while (VirtualQuery( end, &mbi, sizeof(mbi) ) && mbi.AllocationBase == (void *)heap) end += mbi.RegionSize;
    reserved = end - heap;
    printf( "  first region of the process heap: %Iu KB\n", reserved >> 10 );
    CHECK( reserved >= 0x100000, "Windows has 1024 KB" );
    /* the RDR2 case: a string at the end of the first 64 KB, read one character too far */
    for (i = 0; i < 40000; i++)
    {
        char *p = HeapAlloc( GetProcessHeap(), 0, 24 );
        if (p < heap || p >= end) continue;
        blocks++;
        if (!VirtualQuery( p + 24 + 8, &mbi, sizeof(mbi) ) || mbi.State != MEM_COMMIT) at_end++;
    }
    printf( "  %d blocks in it, %d with nothing mapped 8 bytes behind them\n", blocks, at_end );
}

/* ---- topology ---- */
static void test_topology(void)
{
    static const char *const types[] = { "unified", "instruction", "data", "trace" };
    SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *buf, *p;
    ULONG_PTR valid, seen[4][4] = { { 0 } }, cores = 0;
    SYSTEM_INFO si;
    DWORD len = 0;
    int l, t;

    GetSystemInfo( &si );
    valid = si.dwNumberOfProcessors >= 64 ? ~(ULONG_PTR)0 : ((ULONG_PTR)1 << si.dwNumberOfProcessors) - 1;
    printf( "  %lu processors, mask %Ix\n", si.dwNumberOfProcessors, si.dwActiveProcessorMask );
    GetLogicalProcessorInformationEx( RelationAll, NULL, &len );
    buf = malloc( len );
    CHECK( GetLogicalProcessorInformationEx( RelationAll, buf, &len ), "error %lu", GetLastError() );
    for (p = buf; (char *)p < (char *)buf + len; p = (void *)((char *)p + p->Size))
    {
        if (p->Relationship == RelationProcessorCore)
        {
            ULONG_PTR m = p->Processor.GroupMask[0].Mask;
            CHECK( !(m & ~valid), "core mask %Ix names processors that don't exist", m );
            CHECK( !(m & cores), "core mask %Ix twice", m );
            cores |= m;
        }
        else if (p->Relationship == RelationCache)
        {
            ULONG_PTR m = p->Cache.GroupMask.Mask;
            printf( "  L%u %-11s %6lu KB, processors %Ix\n", p->Cache.Level, types[p->Cache.Type & 3],
                    p->Cache.CacheSize >> 10, m );
            CHECK( !(m & ~valid), "it names processors that don't exist" );
            if (p->Cache.Level < 4)
            {
                CHECK( !(m & seen[p->Cache.Level][p->Cache.Type & 3]), "it shares a processor with another one" );
                seen[p->Cache.Level][p->Cache.Type & 3] |= m;
            }
        }
    }
    CHECK( cores == valid, "cores cover %Ix of %Ix", cores, valid );
    for (l = 0; l < 4; l++) for (t = 0; t < 4; t++)
        if (seen[l][t]) CHECK( seen[l][t] == valid, "L%d %s covers %Ix of %Ix", l, types[t], seen[l][t], valid );
    free( buf );
}

/* ---- lookup ---- */
static BOOL exists( const char *dir, const char *name )
{
    char path[MAX_PATH];
    sprintf( path, "%s\\%s", dir, name );
    return GetFileAttributesA( path ) != INVALID_FILE_ATTRIBUTES;
}
static void create( const char *dir, const char *name )
{
    char path[MAX_PATH];
    HANDLE h;
    sprintf( path, "%s\\%s", dir, name );
    h = CreateFileA( path, GENERIC_WRITE, 0, NULL, CREATE_NEW, 0, NULL );
    CHECK( h != INVALID_HANDLE_VALUE, "create %s: %lu", name, GetLastError() );
    CloseHandle( h );
}
static const char *lookup_dir;
static volatile LONG lookup_stop, lookup_wrong, lookup_count;
static DWORD WINAPI lookup_thread( void *arg )
{
    char name[64];
    int i;
    for (i = (INT_PTR)arg; !lookup_stop; i++)
    {
        sprintf( name, "FILE_%04d.DAT", i % 1500 );
        if (!exists( lookup_dir, name )) InterlockedIncrement( &lookup_wrong );
        sprintf( name, "NOFILE_%04d.DAT", i % 1500 );
        if (exists( lookup_dir, name )) InterlockedIncrement( &lookup_wrong );
        InterlockedIncrement( &lookup_count );
    }
    return 0;
}
static void test_lookup(void)
{
    static const int N = 3000;
    const char *root = getenv( "WINEFIX_DIR" );
    char dir[MAX_PATH], sub[MAX_PATH], other[MAX_PATH], a[MAX_PATH], b[MAX_PATH], name[64];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    double t;
    int i, wrong = 0;

    if (!root) root = "C:";
    sprintf( dir, "%s\\winefix_%lu", root, GetCurrentProcessId() );
    CHECK( CreateDirectoryA( dir, NULL ), "%s: %lu", dir, GetLastError() );
    sprintf( sub, "%s\\Data", dir ); CreateDirectoryA( sub, NULL );
    sprintf( other, "%s\\DATA", dir );
    for (i = 0; i < 1500; i++) { sprintf( name, "File_%04d.Dat", i ); create( sub, name ); }

    /* files that come and go, looked up at once, in the wrong case: a kept listing must never be stale */
    for (i = 0; i < 300; i++)
    {
        sprintf( name, "NEW_%d.TXT", i );
        if (exists( other, name )) wrong++;
        sprintf( a, "New_%d.txt", i ); create( sub, a );
        if (!exists( other, name )) wrong++;
        sprintf( a, "%s\\New_%d.txt", sub, i ); sprintf( b, "%s\\Moved_%d.txt", sub, i );
        if (!MoveFileA( a, b )) wrong++;
        if (exists( other, name )) wrong++;
        sprintf( name, "MOVED_%d.TXT", i );
        if (!exists( other, name )) wrong++;
        DeleteFileA( b );
        if (exists( other, name )) wrong++;
    }
    CHECK( !wrong, "%d of 1800 answers for changing files", wrong );

    /* four threads look for files while others come and go beside them; pauses let listings be kept */
    {
        HANDLE t[4];
        lookup_dir = other;
        for (i = 0; i < 4; i++) t[i] = CreateThread( NULL, 0, lookup_thread, (void *)(INT_PTR)(i * 300), 0, NULL );
        for (i = 0; i < 60; i++)
        {
            sprintf( name, "Beside_%d", i ); create( sub, name );
            if (!exists( other, "BESIDE_0" )) wrong++;
            Sleep( i % 20 == 19 ? 2300 : 5 );
        }
        lookup_stop = 1; WaitForMultipleObjects( 4, t, TRUE, INFINITE );
        for (i = 0; i < 60; i++) { sprintf( a, "%s\\Beside_%d", sub, i ); DeleteFileA( a ); }
        printf( "  %ld lookups by four threads\n", lookup_count );
        CHECK( !lookup_wrong && !wrong, "%ld and %d of them", lookup_wrong, wrong );
    }

    Sleep( 2500 );  /* a directory that just changed is not remembered */
    if (!exists( other, "FILE_0001.DAT" )) wrong++;
    sprintf( name, "FILE_0002.DAT" ); create( dir, "Late.txt" );
    CHECK( exists( dir, "LATE.TXT" ), "file created in a parent directory" );
    create( sub, "After.txt" );
    CHECK( exists( other, "AFTER.TXT" ), "file created after the directory was remembered" );
    sprintf( a, "%s\\after.TXT", other );
    CHECK( DeleteFileA( a ), "delete by another case: %lu", GetLastError() );
    CHECK( !exists( sub, "After.txt" ), "deleted file still there" );
    sprintf( a, "%s\\file_0003.dat", other );
    h = FindFirstFileA( a, &fd );
    CHECK( h != INVALID_HANDLE_VALUE && !strcmp( fd.cFileName, "File_0003.Dat" ), "FindFirstFile" );
    FindClose( h );
    /* the directory itself is replaced by another one of the same name */
    sprintf( a, "%s\\Old", dir ); CHECK( MoveFileA( sub, a ), "rename the directory" );
    CreateDirectoryA( sub, NULL );
    CHECK( !exists( other, "FILE_0004.DAT" ), "file of the renamed directory" );
    RemoveDirectoryA( sub ); MoveFileA( a, sub );
    CHECK( exists( other, "FILE_0004.DAT" ), "directory renamed back" );
    /* errors: missing file, missing directory */
    GetFileAttributesA( "C:\\nodir_winefix\\file" );
    CHECK( GetLastError() == ERROR_PATH_NOT_FOUND, "missing directory: %lu", GetLastError() );
    sprintf( a, "%s\\nofile", sub ); GetFileAttributesA( a );
    CHECK( GetLastError() == ERROR_FILE_NOT_FOUND, "missing file: %lu", GetLastError() );
    sprintf( a, "%s\\nodir\\nofile", sub ); GetFileAttributesA( a );
    CHECK( GetLastError() == ERROR_PATH_NOT_FOUND, "missing directory below: %lu", GetLastError() );

    Sleep( 2500 );
    t = now_us(); for (i = 0; i < N; i++) { sprintf( name, "Missing_%d", i ); exists( sub, name ); }
    printf( "  missing file, 1500 files beside it: %.1f us\n", (now_us() - t) / N );
    t = now_us(); for (i = 0; i < N; i++) { sprintf( name, "FILE_%04d.DAT", i % 1500 ); wrong += !exists( sub, name ); }
    printf( "  file in another case:               %.1f us\n", (now_us() - t) / N );
    t = now_us(); for (i = 0; i < N; i++) { sprintf( name, "File_%04d.Dat", i % 1500 ); wrong += !exists( sub, name ); }
    printf( "  file in its own case:               %.1f us\n", (now_us() - t) / N );
    CHECK( !wrong, "%d files not found", wrong );

    for (i = 0; i < 1500; i++) { sprintf( a, "%s\\File_%04d.Dat", sub, i ); DeleteFileA( a ); }
    sprintf( a, "%s\\Late.txt", dir ); DeleteFileA( a );
    RemoveDirectoryA( sub ); CHECK( RemoveDirectoryA( dir ), "clean up: %lu", GetLastError() );
}

/* ---- cursor ---- */
static void test_cursor(void)
{
    BYTE and[128], xor[128] = { 0 };
    HCURSOR arrow, wait, own;
    MSG msg;
    double t;
    int i;

    memset( and, 0xff, sizeof(and) );
    PeekMessageA( &msg, 0, 0, 0, PM_NOREMOVE );
    CHECK( !SetCursor( NULL ) && !GetCursor(), "no cursor as the first one" );
    arrow = LoadCursorA( NULL, (LPCSTR)IDC_ARROW ); wait = LoadCursorA( NULL, (LPCSTR)IDC_WAIT );
    own = CreateCursor( NULL, 0, 0, 32, 32, and, xor );
    CHECK( arrow && wait && own, "cursors %p %p %p", arrow, wait, own );
    SetCursor( arrow );
    CHECK( SetCursor( arrow ) == arrow && GetCursor() == arrow, "same cursor" );
    CHECK( SetCursor( wait ) == arrow && GetCursor() == wait, "another cursor" );
    CHECK( SetCursor( NULL ) == wait && !GetCursor(), "no cursor" );
    CHECK( !SetCursor( NULL ) && !GetCursor(), "no cursor again" );
    CHECK( !SetCursor( own ) && GetCursor() == own, "own cursor" );
    ShowCursor( FALSE );
    CHECK( SetCursor( own ) == own && GetCursor() == own, "same cursor while hidden" );
    ShowCursor( TRUE );
    SetCursor( arrow ); DestroyCursor( own );
    SetLastError( 0xdead );
    CHECK( !SetCursor( own ) && GetLastError() == ERROR_INVALID_CURSOR_HANDLE, "destroyed cursor: %lu", GetLastError() );
    CHECK( GetCursor() == arrow, "cursor after the error" );
    t = now_us(); for (i = 0; i < 20000; i++) SetCursor( arrow );
    printf( "  SetCursor with the current cursor: %.2f us\n", (now_us() - t) / i );
    t = now_us(); for (i = 0; i < 20000; i++) SetCursor( i & 1 ? arrow : wait );
    printf( "  SetCursor with another cursor:     %.2f us\n", (now_us() - t) / i );
}

/* ---- suspend ---- */
static volatile LONG64 shared[8];
static volatile LONG stop;
#if defined(__x86_64__) && !defined(__arm64ec__)
/* rbx and [rsi] count together: a stopped thread's rbx is [rsi] or [rsi] + 1. rdi = rbx * 3 */
void count_loop( volatile LONG64 *mem, LONG64 n );
__asm__( ".globl count_loop\ncount_loop:\n\tpush %rbx\n\tpush %rsi\n\tpush %rdi\n\tmov %rcx,%rsi\n\tmov (%rsi),%rbx\n"
         "1:\tlea 1(%rbx),%rbx\n\tmov %rbx,(%rsi)\n\tdec %rdx\n\tjnz 1b\n\tpop %rdi\n\tpop %rsi\n\tpop %rbx\n\tret\n"
         ".globl count_loop_end\ncount_loop_end:\n" );
extern char count_loop_end[];
#define HAVE_LOOP 1
#endif
static int suspend_mode;
static DWORD WINAPI suspend_target( void *arg )
{
    HANDLE ev = CreateEventA( NULL, FALSE, FALSE, NULL );
    while (!stop)
    {
#ifdef HAVE_LOOP
        count_loop( shared, 2000 );
#else
        shared[0]++;
#endif
        if (suspend_mode & 1) WaitForSingleObject( ev, 0 );  /* system calls between */
        if (suspend_mode & 2) SwitchToThread();
        if (suspend_mode & 4) { void *p = VirtualAlloc( NULL, 0x10000, MEM_COMMIT, PAGE_READWRITE ); VirtualFree( p, 0, MEM_RELEASE ); }
        if (suspend_mode & 8) WaitForSingleObject( ev, 1 );
    }
    return 0;
}
static void test_suspend(void)
{
    static const int modes[] = { 0, 1, 2, 5, 8 };
    int m, i, rounds = getenv( "WINEFIX_ROUNDS" ) ? atoi( getenv( "WINEFIX_ROUNDS" )) : 4000;

    for (m = 0; m < 5; m++)
    {
        int in_loop = 0, stale = 0, moved = 0, changed = 0, twice = 0, same = 0;
        LONG64 last_rbx = -1, last_mem = -1;
        HANDLE t;

        suspend_mode = modes[m]; stop = 0; shared[0] = 0;
        t = CreateThread( NULL, 0, suspend_target, NULL, 0, NULL );
        Sleep( 20 );
        for (i = 0; i < rounds; i++)
        {
            CONTEXT c = { 0 }, c2 = { 0 };
            LONG64 mem, mem2;
            int spin;

            c.ContextFlags = c2.ContextFlags = CONTEXT_FULL;
            if (i % 8 == 7) GetThreadContext( t, &c );  /* of a running thread, must not be kept for later */
            if (SuspendThread( t ) == (DWORD)-1) { CHECK( 0, "SuspendThread" ); break; }
            CHECK( GetThreadContext( t, &c ), "GetThreadContext %lu", GetLastError() );
            mem = shared[0];
            for (spin = 0; spin < 200; spin++) YieldProcessor();
            if (i % 16 == 3) Sleep( 1 );
            GetThreadContext( t, &c2 );
            mem2 = shared[0];
            if (mem2 != mem) moved++;              /* it still ran after GetThreadContext */
            if (c2.Rip != c.Rip || c2.Rsp != c.Rsp || c2.Rbx != c.Rbx) changed++;
#ifdef HAVE_LOOP
            if (c.Rip >= (DWORD64)count_loop + 12 && c.Rip < (DWORD64)count_loop_end - 4)
            {
                in_loop++;
                if ((LONG64)c.Rbx != mem && (LONG64)c.Rbx != mem + 1) stale++;
            }
            if ((LONG64)c.Rbx == last_rbx && mem != last_mem && c.Rip >= (DWORD64)count_loop + 12 &&
                c.Rip < (DWORD64)count_loop_end - 4) same++;
#endif
            last_rbx = c.Rbx; last_mem = mem; (void)last_rbx; (void)last_mem;
            if (SuspendThread( t ) != 1) twice++;
            ResumeThread( t ); ResumeThread( t );
            if (i % 4 == 0) SwitchToThread();
        }
        stop = 1; WaitForSingleObject( t, INFINITE ); CloseHandle( t );
        printf( "  mode %d: %d suspends, %d in the loop; registers not of this moment %d, same as last time %d, "
                "ran on %d, second read differs %d\n", modes[m], i, in_loop, stale, same, moved, changed );
        CHECK( !stale && !same && !moved && !changed && !twice, "mode %d", modes[m] );
    }
}

/* ---- roots ---- */
#ifdef HAVE_LOOP
/* rcx: cookie, rdx: function or 0, r8: its first argument, r9: LONG64 that is the cookie while it is in all registers */
void hold_roots( LONG64 cookie, void *func, void *arg, volatile LONG64 *armed );
__asm__( ".globl hold_roots\nhold_roots:\n\tpush %rbx\n\tpush %rbp\n\tpush %rsi\n\tpush %rdi\n\tpush %r12\n\tpush %r13\n\tpush %r14\n\tpush %r15\n"
         "\tsub $0x48,%rsp\n\tmov %r9,0x30(%rsp)\n\tmov %rdx,0x38(%rsp)\n\tmovq $300,0x40(%rsp)\n"
         "\tlea 1(%rcx),%rbx\n\tlea 2(%rcx),%rbp\n\tlea 3(%rcx),%rsi\n\tlea 4(%rcx),%rdi\n\tlea 5(%rcx),%r12\n\tlea 6(%rcx),%r13\n"
         "\tlea 7(%rcx),%r14\n\tlea 8(%rcx),%r15\n\tmov %rcx,(%r9)\n\tmov %rdx,%rax\n\tmov %r8,%rcx\n\txor %edx,%edx\n\ttest %rax,%rax\n\tjz 1f\n"
         "\tcall *%rax\n\tjmp 2f\n1:\tdecq 0x40(%rsp)\n\tjnz 1b\n"
         "2:\tmov 0x30(%rsp),%r9\n\tmovq $0,(%r9)\n\tadd $0x48,%rsp\n\tpop %r15\n\tpop %r14\n\tpop %r13\n\tpop %r12\n\tpop %rdi\n\tpop %rsi\n\tpop %rbp\n\tpop %rbx\n\tret\n" );

static void WINAPI f_alloc( void *arg ) { void *p = VirtualAlloc( NULL, 0x10000, MEM_COMMIT, PAGE_READWRITE ); VirtualFree( p, 0, MEM_RELEASE ); }
static void WINAPI f_heap( void *arg ) { HeapFree( GetProcessHeap(), 0, HeapAlloc( GetProcessHeap(), HEAP_ZERO_MEMORY, 5000 ) ); }
static LONG CALLBACK f_filter( EXCEPTION_POINTERS *ep )
{
    return ep->ExceptionRecord->ExceptionCode == 0xe0001234 ? EXCEPTION_CONTINUE_EXECUTION : EXCEPTION_CONTINUE_SEARCH;
}
static void WINAPI f_raise( void *arg ) { RaiseException( 0xe0001234, 0, 0, NULL ); }
static int CALLBACK f_cmp( const void *a, const void *b ) { return *(int *)a - *(int *)b; }
static void WINAPI f_callback( void *arg ) { int v[16], i; for (i = 0; i < 16; i++) v[i] = 16 - i; qsort( v, 16, sizeof(int), f_cmp ); }
static BOOL CALLBACK f_once_cb( INIT_ONCE *o, void *p, void **c ) { SwitchToThread(); return TRUE; }
static void WINAPI f_once( void *arg ) { INIT_ONCE o = INIT_ONCE_STATIC_INIT; InitOnceExecuteOnce( &o, f_once_cb, NULL, NULL ); }
static void *root_func, *root_arg;
static volatile LONG64 root_armed;
static DWORD WINAPI root_target( void *arg )
{
    LONG64 n;
    for (n = 1; !stop; n++) hold_roots( 0x5a00000000000000 + n * 16, root_func, root_arg, &root_armed );
    return 0;
}
static void test_roots(void)
{
    HANDLE ev = CreateEventA( NULL, FALSE, FALSE, NULL );
    const struct { const char *name; void *func, *arg; } modes[] =
    {
        { "x64 loop", NULL, NULL }, { "SwitchToThread", SwitchToThread, NULL }, { "WaitForSingleObject 0", WaitForSingleObject, ev },
        { "Sleep 1", Sleep, (void *)1 }, { "VirtualAlloc", f_alloc, NULL }, { "HeapAlloc", f_heap, NULL },
        { "RaiseException", f_raise, NULL }, { "qsort callback", f_callback, NULL }, { "InitOnce callback", f_once, NULL },
        { "GetTickCount64", GetTickCount64, NULL },
    };
    void *veh = AddVectoredExceptionHandler( 1, f_filter );
    int m, i, r, rounds = getenv( "WINEFIX_ROUNDS" ) ? atoi( getenv( "WINEFIX_ROUNDS" )) : 4000;

    for (m = 0; m < (int)(sizeof(modes) / sizeof(modes[0])); m++)
    {
        int held = 0, lost = 0, in_regs = 0, bad_sp = 0;
        struct { LONG st; NT_TIB *teb; void *c[2]; ULONG_PTR a; LONG p[2]; } tbi;
        char *top;
        HANDLE t;

        if (getenv( "WINEFIX_MODE" ) && !strstr( modes[m].name, getenv( "WINEFIX_MODE" ) )) continue;
        root_func = modes[m].func; root_arg = modes[m].arg; stop = 0; root_armed = 0;
        t = CreateThread( NULL, 0, root_target, NULL, 0, NULL );
        Sleep( 20 );  /* (Wine doesn't know the TEB before the thread runs) */
        NtQueryInformationThread( t, 0, &tbi, sizeof(tbi), NULL );
        top = tbi.teb->StackBase;
        for (i = 0; i < rounds; i++)
        {
            CONTEXT c = { 0 };
            LONG64 cookie;

            c.ContextFlags = CONTEXT_FULL;
            SuspendThread( t );
            if (!GetThreadContext( t, &c ))
            {
                DWORD code = 0;
                CHECK( 0, "GetThreadContext %lu", GetLastError() );
                GetExitCodeThread( t, &code );
                printf( "  thread exit code %lx, last Rip %I64x\n", code, c.Rip );
                break;
            }
            if (getenv( "WINEFIX_TRACE" ) && i < 40)
            {
                HMODULE mod = NULL;
                GetModuleHandleExA( 6, (char *)c.Rip, &mod );
                printf( "  %d: armed %d Rip %I64x (module %p + %I64x) Rsp top-%I64x\n", i, !!root_armed, c.Rip, mod,
                        c.Rip - (DWORD64)mod, (DWORD64)top - c.Rsp );
            }
            if ((cookie = root_armed))
            {
                held++;
                if ((char *)c.Rsp >= top || (char *)c.Rsp < top - 0x100000) bad_sp++;
                else for (r = 1; r <= 8; r++)
                {
                    DWORD64 *p, *regs = &c.Rax;
                    for (p = regs; p < regs + 16; p++) if (*p == cookie + r) break;
                    if (p < regs + 16) { in_regs++; continue; }
                    for (p = (DWORD64 *)(c.Rsp & ~7); (char *)p < top; p++) if (*p == cookie + r) break;
                    if ((char *)p < top) continue;
                    if (lost++ < 4) printf( "  %s: register %d is gone, Rip %I64x Rsp %I64x top %p\n", modes[m].name, r, c.Rip, c.Rsp, top );
                }
            }
            ResumeThread( t );
            if (i % 4 == 0) SwitchToThread();
            if (i % 64 == 0) Sleep( 1 );
        }
        stop = 1; WaitForSingleObject( t, INFINITE ); CloseHandle( t );
        printf( "  %-22s %d of %d suspends with pointers held, %d pointers lost, %d in registers, Rsp wrong %d\n",
                modes[m].name, held, i, lost, in_regs, bad_sp );
        CHECK( !lost && !bad_sp && held, "%s", modes[m].name );
    }
    RemoveVectoredExceptionHandler( veh );
}
#else
static void test_roots(void) {}
#endif

/* ---- commit ---- */
static void test_commit(void)
{
    char *base = VirtualAlloc( NULL, 0x40000, MEM_RESERVE, PAGE_NOACCESS ), *p;
    MEMORY_BASIC_INFORMATION mbi;
    int i, dirty, bad = 0;
    DWORD old;

    for (i = 0; i < 0x40; i += 3)
    {
        p = VirtualAlloc( base + i * 0x1000, 0x1000, MEM_COMMIT, PAGE_READWRITE );
        if (p != base + i * 0x1000) bad++;
        VirtualQuery( p, &mbi, sizeof(mbi) );
        if (mbi.BaseAddress != p || mbi.RegionSize != 0x1000 || mbi.State != MEM_COMMIT) bad++;
    }
    CHECK( !bad, "%d commits rounded to more than their page", bad );
    p = VirtualAlloc( base + 0x5123, 0x10, MEM_COMMIT, PAGE_READWRITE );
    CHECK( p == base + 0x5000, "commit of 5123: %p, base %p", p, base );

    VirtualAlloc( base, 0x40000, MEM_COMMIT, PAGE_READWRITE );
    memset( base, 0x55, 0x40000 );
    VirtualProtect( base + 0xc000, 0x1000, PAGE_READONLY, &old );
    VirtualFree( base + 0x5000, 0x1000, MEM_DECOMMIT );      /* inside a 16 KB page */
    VirtualFree( base + 0xb000, 0x1000, MEM_DECOMMIT );      /* at the end of one */
    VirtualFree( base + 0xd000, 0x9000, MEM_DECOMMIT );      /* parts of two and a whole one; a read-only neighbour */
    for (i = 0; i < 4; i++) VirtualFree( base + 0x20000 + i * 0x1000, 0x1000, MEM_DECOMMIT );  /* one by one */
    for (i = 0, bad = 0; i < 0x40000; i++)
    {
        int pg = i >> 12;
        if (pg == 5 || pg == 0xb || (pg >= 0xd && pg < 0x16) || (pg >= 0x20 && pg < 0x24)) continue;
        if (base[i] != 0x55) bad++;
    }
    CHECK( !bad, "%d bytes of neighbours lost", bad );
    VirtualQuery( base + 0xc000, &mbi, sizeof(mbi) );
    CHECK( mbi.Protect == PAGE_READONLY && mbi.RegionSize == 0x1000, "read-only neighbour: %lx %Ix", mbi.Protect, mbi.RegionSize );
    VirtualAlloc( base, 0x40000, MEM_COMMIT, PAGE_READWRITE );
    for (i = 0, dirty = 0; i < 0x40; i++)
        if ((i == 5 || i == 0xb || (i >= 0xd && i < 0x16) || (i >= 0x20 && i < 0x24)) && base[i * 0x1000 + 0x123]) dirty++;
    CHECK( !dirty, "%d of 15 pages have their old contents after decommit and commit", dirty );
    VirtualFree( base, 0, MEM_RELEASE );

    /* a whole allocation that is no multiple of 16 KB */
    for (i = 1; i < 8; i++)
    {
        base = VirtualAlloc( NULL, i * 0x1000, MEM_COMMIT, PAGE_READWRITE );
        memset( base, 0x55, i * 0x1000 );
        CHECK( VirtualFree( base, 0, MEM_DECOMMIT ), "decommit of %d pages: %lu", i, GetLastError() );
        VirtualQuery( base, &mbi, sizeof(mbi) );
        CHECK( mbi.State == MEM_RESERVE && mbi.RegionSize == i * 0x1000, "state %lx size %Ix", mbi.State, mbi.RegionSize );
        CHECK( VirtualAlloc( base, i * 0x1000, MEM_COMMIT, PAGE_READWRITE ) == base, "commit again" );
        CHECK( !base[0] && !base[i * 0x1000 - 1], "%d pages have their old contents", i );
        VirtualFree( base, 0, MEM_RELEASE );
    }
}

/* ---- cs ---- */
#ifdef HAVE_LOOP
void WINAPI x64_enter( CRITICAL_SECTION *cs ); void WINAPI x64_leave( CRITICAL_SECTION *cs );
__asm__( ".globl x64_enter\nx64_enter:\n\tmov $-1,%eax\n\txor %edx,%edx\n\tlock cmpxchg %edx,8(%rcx)\n\tjne 1f\n"
         "\tmov %gs:0x48,%rax\n\tmov %rax,0x10(%rcx)\n\tmovl $1,0xc(%rcx)\n\txor %eax,%eax\n\tret\n1:\tint3\n"
         ".globl x64_leave\nx64_leave:\n\tcmpl $1,0xc(%rcx)\n\tjne 1f\n\tcmpl $0,8(%rcx)\n\tjne 1f\n\tmovl $0,0xc(%rcx)\n"
         "\tmovq $0,0x10(%rcx)\n\txor %eax,%eax\n\tmov $-1,%edx\n\tlock cmpxchg %edx,8(%rcx)\n\tjne 1f\n\txor %eax,%eax\n\tret\n1:\tint3\n" );
#endif
static CRITICAL_SECTION cs;
static volatile LONG64 cs_count; static LONG64 cs_plain;
static DWORD WINAPI cs_thread( void *arg )
{
    int i;
    for (i = 0; i < 200000; i++)
    {
        EnterCriticalSection( &cs );
        if (!(i & 7)) { EnterCriticalSection( &cs ); cs_plain++; LeaveCriticalSection( &cs ); }
        cs_plain++;
        LeaveCriticalSection( &cs );
        if (!(i & 15) && TryEnterCriticalSection( &cs )) { cs_plain++; InterlockedIncrement64( &cs_count ); LeaveCriticalSection( &cs ); }
    }
    return 0;
}
static void test_cs(void)
{
    static const int N = 3000000;
    HANDLE t[4];
    double t0;
    int i;

    InitializeCriticalSection( &cs );
    for (i = 0; i < 4; i++) t[i] = CreateThread( NULL, 0, cs_thread, NULL, 0, NULL );
    WaitForMultipleObjects( 4, t, TRUE, INFINITE );
    CHECK( cs_plain == 4 * 225000 + cs_count, "count %I64d, expected %I64d", cs_plain, 4 * 225000 + cs_count );
    CHECK( cs.LockCount == -1 && !cs.RecursionCount && !cs.OwningThread, "state after the threads" );
    t0 = now_us(); for (i = 0; i < N; i++) { EnterCriticalSection( &cs ); LeaveCriticalSection( &cs ); }
    printf( "  EnterCriticalSection + LeaveCriticalSection: %.1f ns\n", (now_us() - t0) * 1000 / N );
#ifdef HAVE_LOOP
    t0 = now_us(); for (i = 0; i < N; i++) { x64_enter( &cs ); x64_leave( &cs ); }
    printf( "  the same as x64 code:                        %.1f ns\n", (now_us() - t0) * 1000 / N );
#endif
}

/* ---- fpu ---- */
static void test_fpu(void)
{
#if defined(__x86_64__) && !defined(__arm64ec__)
    static const unsigned modes[] = { 0x1f80, 0x1fc0, 0x9f80, 0x9fc0 };
    static const char *const names[] = { "off", "DAZ", "FTZ", "DAZ+FTZ" };
    volatile float den = 1e-40f, one = 1.0f, small = 1e-30f, tiny = 1e-10f;
    int i;

    for (i = 0; i < 4; i++)
    {
        unsigned m = modes[i], back;
        float in, out;
        __asm__ volatile( "ldmxcsr %0" :: "m"(m) );
        SwitchToThread();                     /* through native code, that sets the ARM register */
        in = den * one; out = small * tiny;
        __asm__ volatile( "stmxcsr %0" : "=m"(back) );
        m = 0x1f80; __asm__ volatile( "ldmxcsr %0" :: "m"(m) );
        printf( "  %-8s denormal input %s, denormal result %s, MXCSR %04x (x86: %s, %s)\n", names[i],
                in ? "kept" : "zero", out ? "kept" : "zero", back & 0xffc0,
                modes[i] & 0x40 ? "zero" : "kept", modes[i] & 0x8000 ? "zero" : "kept" );
    }
#endif
}

int main( int argc, char **argv )
{
    static const struct { const char *name; void (*func)(void); } tests[] =
    {
        { "job", test_job }, { "heap", test_heap }, { "topology", test_topology }, { "lookup", test_lookup },
        { "cursor", test_cursor }, { "suspend", test_suspend }, { "roots", test_roots }, { "commit", test_commit }, { "cs", test_cs },
        { "fpu", test_fpu },
    };
    char *names[2] = { "winefix", NULL };
    int i, j, failed = 0;

    setvbuf( stdout, NULL, _IONBF, 0 );
    /* without arguments: the names in WINEFIX_TESTS (the app's -wine-env=) */
    if (argc == 1 && (names[1] = getenv( "WINEFIX_TESTS" ))) { argc = 2; argv = names; }
    if (argc > 1 && !strcmp( argv[1], "nothing" )) return 0;
    if (argc > 1 && !strcmp( argv[1], "member" )) job_member();
    for (i = 0; i < (int)(sizeof(tests) / sizeof(tests[0])); i++)
    {
        for (j = 1; j < argc && !strstr( argv[j], tests[i].name ); j++) {}  /* (a launcher can pass all as one) */
        if (argc > 1 && j == argc) continue;
        fails = 0;
        printf( "%s\n", tests[i].name );
        tests[i].func();
        printf( "%s %s\n", fails ? "FAIL" : "PASS", tests[i].name );
        failed += !!fails;
    }
    return failed;
}
