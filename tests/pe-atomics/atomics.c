/*
 * pe-atomics: Win32 synchronization objects and x86 locked instructions at misaligned addresses.
 *
 * x86-64 allows misaligned locked operations (lock cmpxchg, lock xadd, xchg, ...) and Windows x64
 * accepts critical sections, SRW locks, condition variables, init-once blocks and wait-on-address
 * values at any address. ARM64 exclusive (LDXR/STXR) and LSE atomic instructions raise an
 * alignment fault there instead (LSE2 only tolerates misalignment inside a 16-byte granule). In
 * WiniOS the x86 instructions run through box64ec and the Win32 functions are native ARM64EC code
 * in Wine's ntdll, so both sides must cope. Docs: docs/m5/misaligned-atomics.md
 *
 *   pe-atomics.exe                  run every case, each in its own child process (a fault or a hang
 *                                   in one case does not stop the others); one PASS/FAIL line each
 *   pe-atomics.exe <test> [<off>]   run one test (at one offset, default: all) in this process
 *   pe-atomics.exe list             list the tests
 *
 * Environment: ATOMICS_FILTER=<comma-separated substrings of test names>, ATOMICS_TIMEOUT=<s per case, default 30>,
 * ATOMICS_ITERS=<contention iterations per thread, default 20000>,
 * ATOMICS_LOCKOP=<0-3: every lock32/lock64 contention thread uses only xadd, add, cmpxchg or inc>,
 * ATOMICS_REPEAT=<runs of each case, default 1>, ATOMICS_OFFSETS=<comma-separated offsets to run>.
 * An object at offset <off> lives at <64-byte aligned address> + <off>.
 * Last line: "[atomics] done: <n> pass, <m> fail".
 */
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NTHREADS 4

static int iters = 20000;
static int lock_op = -1;   /* ATOMICS_LOCKOP: all contention threads use this one operation */
static const char *volatile step = "start";   /* what the current case is doing, for the fault report */
static char case_name[64];

/* ---- the object under test ------------------------------------------------------------------ */

static BYTE *arena;            /* 64 KB, page aligned */
static void *obj_at( int off ) { return arena + 0x1000 + off; }

static void fail( const char *fmt, ... );
static int failed;

#define CHECK(cond, ...) do { if (!(cond)) { fail( __VA_ARGS__ ); return; } } while (0)

/* ---- threads -------------------------------------------------------------------------------- */

typedef void (*thread_fn)( int idx );
static thread_fn cur_fn;
static DWORD WINAPI thread_proc( void *arg ) { cur_fn( (int)(INT_PTR)arg ); return 0; }

static void run_threads( thread_fn fn, int n )
{
    HANDLE th[16];
    int i;
    cur_fn = fn;
    for (i = 0; i < n; i++) th[i] = CreateThread( NULL, 0, thread_proc, (void *)(INT_PTR)i, 0, NULL );
    WaitForMultipleObjects( n, th, TRUE, INFINITE );
    for (i = 0; i < n; i++) CloseHandle( th[i] );
}

/* ---- critical sections ---------------------------------------------------------------------- */

static CRITICAL_SECTION *cs;
static volatile LONG cs_counter;
static volatile LONG cs_inside;

static void cs_worker( int idx )
{
    int i;
    for (i = 0; i < iters; i++)
    {
        if ((i & 7) == 7 && idx & 1)
        {
            if (!TryEnterCriticalSection( cs )) { EnterCriticalSection( cs ); }
        }
        else EnterCriticalSection( cs );
        if (cs_inside++) failed = 1;   /* two threads inside: mutual exclusion broken */
        cs_counter = cs_counter + 1;
        cs_inside--;
        LeaveCriticalSection( cs );
    }
}

static void test_cs_common( int off, DWORD spin )
{
    cs = obj_at( off );
    memset( cs, 0xcc, sizeof(*cs) );
    step = "InitializeCriticalSection";
    if (spin) InitializeCriticalSectionAndSpinCount( cs, spin ); else InitializeCriticalSection( cs );
    step = "EnterCriticalSection";
    EnterCriticalSection( cs );
    step = "EnterCriticalSection (recursive)";
    EnterCriticalSection( cs );
    CHECK( cs->RecursionCount == 2, "RecursionCount %ld", cs->RecursionCount );
    step = "TryEnterCriticalSection (owner)";
    CHECK( TryEnterCriticalSection( cs ), "TryEnter by owner failed" );
    step = "LeaveCriticalSection";
    LeaveCriticalSection( cs ); LeaveCriticalSection( cs ); LeaveCriticalSection( cs );
    CHECK( cs->LockCount == -1, "LockCount %ld after leave", cs->LockCount );
    step = "TryEnterCriticalSection (free)";
    CHECK( TryEnterCriticalSection( cs ), "TryEnter of a free section failed" );
    LeaveCriticalSection( cs );
    step = "critical section contention";
    cs_counter = 0; cs_inside = 0; failed = 0;
    run_threads( cs_worker, NTHREADS );
    CHECK( !failed, "two threads were inside the section at once" );
    CHECK( cs_counter == NTHREADS * iters, "counter %ld, expected %d", cs_counter, NTHREADS * iters );
    CHECK( cs->LockCount == -1, "LockCount %ld after contention", cs->LockCount );
    step = "DeleteCriticalSection";
    DeleteCriticalSection( cs );
}
static void test_cs( int off ) { test_cs_common( off, 0 ); }
static void test_cs_spin( int off ) { test_cs_common( off, 4000 ); }

/* ---- SRW locks ------------------------------------------------------------------------------ */

static SRWLOCK *srw;
static volatile LONG srw_counter, srw_writers, srw_readers;

static void srw_worker( int idx )
{
    int i;
    for (i = 0; i < iters; i++)
    {
        if ((i + idx) % 3)
        {
            AcquireSRWLockShared( srw );
            InterlockedIncrement( &srw_readers );
            if (srw_writers) failed = 1;
            InterlockedDecrement( &srw_readers );
            ReleaseSRWLockShared( srw );
        }
        else
        {
            if ((i & 15) || !TryAcquireSRWLockExclusive( srw )) AcquireSRWLockExclusive( srw );
            if (srw_writers++ || srw_readers) failed = 1;
            srw_counter = srw_counter + 1;
            srw_writers--;
            ReleaseSRWLockExclusive( srw );
        }
    }
}

static void test_srw( int off )
{
    int i, expect = 0;
    srw = obj_at( off );
    memset( srw, 0xcc, sizeof(*srw) );
    step = "InitializeSRWLock";
    InitializeSRWLock( srw );
    step = "AcquireSRWLockExclusive";
    AcquireSRWLockExclusive( srw );
    step = "TryAcquireSRWLockShared (held exclusive)";
    CHECK( !TryAcquireSRWLockShared( srw ), "shared acquire succeeded while held exclusive" );
    step = "ReleaseSRWLockExclusive";
    ReleaseSRWLockExclusive( srw );
    step = "AcquireSRWLockShared";
    AcquireSRWLockShared( srw );
    step = "TryAcquireSRWLockShared (held shared)";
    CHECK( TryAcquireSRWLockShared( srw ), "second shared acquire failed" );
    step = "TryAcquireSRWLockExclusive (held shared)";
    CHECK( !TryAcquireSRWLockExclusive( srw ), "exclusive acquire succeeded while held shared" );
    step = "ReleaseSRWLockShared";
    ReleaseSRWLockShared( srw ); ReleaseSRWLockShared( srw );
    CHECK( !srw->Ptr, "lock word %p after release", srw->Ptr );
    step = "SRW lock contention";
    srw_counter = srw_writers = srw_readers = 0; failed = 0;
    run_threads( srw_worker, NTHREADS );
    for (i = 0; i < iters; i++) { int t; for (t = 0; t < NTHREADS; t++) if (!((i + t) % 3)) expect++; }
    CHECK( !failed, "SRW lock exclusion broken" );
    CHECK( srw_counter == expect, "counter %ld, expected %d", srw_counter, expect );
    CHECK( !srw->Ptr, "lock word %p after contention", srw->Ptr );
}

/* ---- init once ------------------------------------------------------------------------------ */

static INIT_ONCE *once;
static volatile LONG once_calls;

static BOOL CALLBACK once_cb( INIT_ONCE *o, void *param, void **ctx )
{
    InterlockedIncrement( &once_calls );
    Sleep( 20 );
    *ctx = (void *)0x1230;
    return TRUE;
}

static void once_worker( int idx )
{
    void *ctx = NULL;
    if (!InitOnceExecuteOnce( once, once_cb, NULL, &ctx ) || ctx != (void *)0x1230) failed = 1;
}

static void test_initonce( int off )
{
    BOOL pending;
    void *ctx = NULL;
    once = obj_at( off );
    step = "InitOnceInitialize";
    InitOnceInitialize( once );
    step = "InitOnceExecuteOnce (4 threads)";
    once_calls = 0; failed = 0;
    run_threads( once_worker, NTHREADS );
    CHECK( !failed, "InitOnceExecuteOnce failed or returned a wrong context" );
    CHECK( once_calls == 1, "callback ran %ld times", once_calls );
    step = "InitOnceBeginInitialize/Complete";
    InitOnceInitialize( once );
    CHECK( InitOnceBeginInitialize( once, 0, &pending, &ctx ) && pending, "BeginInitialize" );
    CHECK( InitOnceComplete( once, 0, (void *)0x4560 ), "Complete" );
    CHECK( InitOnceBeginInitialize( once, INIT_ONCE_CHECK_ONLY, &pending, &ctx ) && !pending
           && ctx == (void *)0x4560, "BeginInitialize after completion" );
}

/* ---- condition variables -------------------------------------------------------------------- */

static CONDITION_VARIABLE *cv;
static CRITICAL_SECTION cv_cs;
static SRWLOCK cv_srw;
static volatile LONG cv_queue, cv_consumed, cv_done;

static void cv_cs_worker( int idx )
{
    int i, n = iters / 20;
    if (idx == 0)   /* producer */
    {
        for (i = 0; i < n * (NTHREADS - 1); i++)
        {
            EnterCriticalSection( &cv_cs );
            cv_queue++;
            LeaveCriticalSection( &cv_cs );
            if (i & 1) WakeConditionVariable( cv ); else WakeAllConditionVariable( cv );
        }
        EnterCriticalSection( &cv_cs ); cv_done = 1; LeaveCriticalSection( &cv_cs );
        WakeAllConditionVariable( cv );
        return;
    }
    EnterCriticalSection( &cv_cs );
    for (;;)
    {
        while (!cv_queue && !cv_done) SleepConditionVariableCS( cv, &cv_cs, 1000 );
        if (!cv_queue) break;
        cv_queue--; cv_consumed++;
    }
    LeaveCriticalSection( &cv_cs );
}

static void cv_srw_worker( int idx )
{
    int i, n = iters / 20;
    if (idx == 0)
    {
        for (i = 0; i < n * (NTHREADS - 1); i++)
        {
            AcquireSRWLockExclusive( &cv_srw );
            cv_queue++;
            ReleaseSRWLockExclusive( &cv_srw );
            WakeConditionVariable( cv );
        }
        AcquireSRWLockExclusive( &cv_srw ); cv_done = 1; ReleaseSRWLockExclusive( &cv_srw );
        WakeAllConditionVariable( cv );
        return;
    }
    AcquireSRWLockExclusive( &cv_srw );
    for (;;)
    {
        while (!cv_queue && !cv_done) SleepConditionVariableSRW( cv, &cv_srw, 1000, 0 );
        if (!cv_queue) break;
        cv_queue--; cv_consumed++;
    }
    ReleaseSRWLockExclusive( &cv_srw );
}

static void test_condvar( int off )
{
    int n = iters / 20 * (NTHREADS - 1);
    cv = obj_at( off );
    step = "InitializeConditionVariable";
    InitializeConditionVariable( cv );
    InitializeCriticalSection( &cv_cs );
    InitializeSRWLock( &cv_srw );
    step = "SleepConditionVariableCS (timeout)";
    EnterCriticalSection( &cv_cs );
    CHECK( !SleepConditionVariableCS( cv, &cv_cs, 1 ) && GetLastError() == ERROR_TIMEOUT, "no timeout" );
    LeaveCriticalSection( &cv_cs );
    step = "WakeConditionVariable/SleepConditionVariableCS (producer + 3 consumers)";
    cv_queue = cv_consumed = cv_done = 0;
    run_threads( cv_cs_worker, NTHREADS );
    CHECK( cv_consumed == n, "consumed %ld, expected %d", cv_consumed, n );
    step = "WakeConditionVariable/SleepConditionVariableSRW (producer + 3 consumers)";
    cv_queue = cv_consumed = cv_done = 0;
    run_threads( cv_srw_worker, NTHREADS );
    CHECK( cv_consumed == n, "consumed %ld, expected %d", cv_consumed, n );
    DeleteCriticalSection( &cv_cs );
}

/* ---- WaitOnAddress -------------------------------------------------------------------------- */

static volatile LONG *woa32;
static volatile LONG64 *woa64;
static volatile LONG woa_woken;

static void woa_worker( int idx )
{
    if (idx == 0) return;
    LONG undesired = 0;
    LONG64 undesired64 = 0;
    while (!*woa32) WaitOnAddress( (void *)woa32, &undesired, 4, 5000 );
    while (!*woa64) WaitOnAddress( (void *)woa64, &undesired64, 8, 5000 );
    InterlockedIncrement( &woa_woken );
}

static DWORD WINAPI woa_setter( void *arg )
{
    Sleep( 50 );
    *woa32 = 1;   /* plain stores: InterlockedExchange on these is the job of test "lock32" */
    WakeByAddressAll( (void *)woa32 );
    Sleep( 20 );
    *woa64 = 1;
    WakeByAddressSingle( (void *)woa64 );
    Sleep( 20 );
    WakeByAddressAll( (void *)woa64 );
    return 0;
}

static void test_waitonaddress( int off )
{
    LONG undesired = 5;
    LARGE_INTEGER freq, t0, t1;
    HANDLE th;
    woa32 = obj_at( off );
    woa64 = obj_at( off + 64 );
    *woa32 = 5;
    step = "WaitOnAddress (timeout)";
    QueryPerformanceFrequency( &freq );
    QueryPerformanceCounter( &t0 );
    CHECK( !WaitOnAddress( (void *)woa32, &undesired, 4, 30 ) && GetLastError() == ERROR_TIMEOUT, "no timeout" );
    QueryPerformanceCounter( &t1 );
    CHECK( (t1.QuadPart - t0.QuadPart) * 1000 / freq.QuadPart >= 25, "returned after %lld ms",
           (t1.QuadPart - t0.QuadPart) * 1000 / freq.QuadPart );
    step = "WaitOnAddress (value differs)";
    undesired = 4;
    CHECK( WaitOnAddress( (void *)woa32, &undesired, 4, 1000 ), "did not return at once" );
    step = "WaitOnAddress/WakeByAddress (3 waiters)";
    *woa32 = 0; *woa64 = 0; woa_woken = 0;
    th = CreateThread( NULL, 0, woa_setter, NULL, 0, NULL );
    run_threads( woa_worker, NTHREADS );
    WaitForSingleObject( th, INFINITE ); CloseHandle( th );
    CHECK( woa_woken == NTHREADS - 1, "%ld woken", woa_woken );
}

/* ---- x86 locked instructions (box64ec) ------------------------------------------------------ */

#if defined(__x86_64__) && !defined(__arm64ec__)
#define LOCK_OP(insn, p) __asm__ volatile( "lock " insn " %0" : "+m"(*(p)) )
#else   /* ARM64EC build: the compiler's atomics (ARM64 exclusives) */
#define LOCK_OP(insn, p) lock_op_c( insn, (void *)(p), sizeof(*(p)) )
static void lock_op_c( const char *insn, void *p, int size )
{
    LONG v = 1;
    if (strstr( insn, "neg" )) { LONG o; do o = *(volatile LONG *)p; while (_InterlockedCompareExchange( p, -o, o ) != o); return; }
    if (strstr( insn, "sub" )) v = -2;
    if (size == 8) _InterlockedExchangeAdd64( p, v ); else _InterlockedExchangeAdd( p, v );
}
#endif

static volatile LONG *v32;
static volatile LONG64 *v64;
static volatile SHORT *v16;

static void lock32_worker( int idx )
{
    int i;
    if (lock_op >= 0) idx = lock_op;
    for (i = 0; i < iters; i++)
    {
        switch (idx & 3)
        {
        case 0: _InterlockedIncrement( (LONG *)v32 ); break;                   /* lock xadd / lock inc */
        case 1: LOCK_OP( "addl $1,", v32 ); break;
        case 2: { LONG o; do o = *v32; while (_InterlockedCompareExchange( (LONG *)v32, o + 1, o ) != o); break; }
        case 3: LOCK_OP( "incl", v32 ); break;
        }
    }
}

static void lock64_worker( int idx )
{
    int i;
    if (lock_op >= 0) idx = lock_op;
    for (i = 0; i < iters; i++)
    {
        switch (idx & 3)
        {
        case 0: _InterlockedIncrement64( (LONG64 *)v64 ); break;
        case 1: LOCK_OP( "addq $1,", v64 ); break;
        case 2: { LONG64 o; do o = *v64; while (_InterlockedCompareExchange64( (LONG64 *)v64, o + 1, o ) != o); break; }
        case 3: LOCK_OP( "incq", v64 ); break;
        }
    }
}

static void lock16_worker( int idx )
{
    int i;
    for (i = 0; i < iters; i++)
    {
        if (idx & 1) _InterlockedIncrement16( (SHORT *)v16 );
        else { SHORT o; do o = *v16; while (_InterlockedCompareExchange16( (SHORT *)v16, o + 1, o ) != o); }
    }
}

static void test_lock32( int off )
{
    LONG r;
    v32 = obj_at( off );
    *v32 = 10;
    step = "lock xadd (InterlockedExchangeAdd)";
    r = _InterlockedExchangeAdd( (LONG *)v32, 5 ); CHECK( r == 10 && *v32 == 15, "xadd %ld %ld", r, *v32 );
    step = "lock xadd (InterlockedIncrement)";
    r = _InterlockedIncrement( (LONG *)v32 ); CHECK( r == 16 && *v32 == 16, "inc %ld %ld", r, *v32 );
    step = "lock xadd (InterlockedDecrement)";
    r = _InterlockedDecrement( (LONG *)v32 ); CHECK( r == 15 && *v32 == 15, "dec %ld %ld", r, *v32 );
    step = "lock cmpxchg (match)";
    r = _InterlockedCompareExchange( (LONG *)v32, 0x12345678, 15 ); CHECK( r == 15 && *v32 == 0x12345678, "cas %lx %lx", r, *v32 );
    step = "lock cmpxchg (no match)";
    r = _InterlockedCompareExchange( (LONG *)v32, 7, 15 ); CHECK( r == 0x12345678 && *v32 == 0x12345678, "cas2 %lx %lx", r, *v32 );
    step = "lock cmpxchg (high bytes only)";
    *v32 = 0x100;
    r = _InterlockedCompareExchange( (LONG *)v32, 0x200, 0x100 ); CHECK( r == 0x100 && *v32 == 0x200, "cas3 %lx %lx", r, *v32 );
    step = "xchg (InterlockedExchange)";
    r = _InterlockedExchange( (LONG *)v32, -2 ); CHECK( r == 0x200 && *v32 == -2, "xchg %lx %lx", r, *v32 );
    step = "lock or";
    *v32 = 0x10; _InterlockedOr( (LONG *)v32, 0x01000001 ); CHECK( *v32 == 0x01000011, "or %lx", *v32 );
    step = "lock and";
    _InterlockedAnd( (LONG *)v32, 0x01000010 ); CHECK( *v32 == 0x01000010, "and %lx", *v32 );
    step = "lock xor";
    _InterlockedXor( (LONG *)v32, 0x11 ); CHECK( *v32 == 0x01000001, "xor %lx", *v32 );
    step = "lock bts";
    CHECK( !_interlockedbittestandset( (LONG *)v32, 30 ) && *v32 == 0x41000001, "bts %lx", *v32 );
    step = "lock btr";
    CHECK( _interlockedbittestandreset( (LONG *)v32, 30 ) && *v32 == 0x01000001, "btr %lx", *v32 );
    step = "lock sub";
    LOCK_OP( "subl $2,", v32 ); CHECK( *v32 == 0x00ffffff, "sub %lx", *v32 );
    step = "lock neg";
    LOCK_OP( "negl", v32 ); CHECK( *v32 == -0x00ffffff, "neg %lx", *v32 );
    step = "lock xadd/add/cmpxchg/inc contention";
    *v32 = 0;
    run_threads( lock32_worker, NTHREADS );
    CHECK( *v32 == NTHREADS * iters, "count %ld, expected %d", *v32, NTHREADS * iters );
}

static void test_lock64( int off )
{
    LONG64 r;
    v64 = obj_at( off );
    *v64 = 10;
    step = "lock xadd (InterlockedExchangeAdd64)";
    r = _InterlockedExchangeAdd64( (LONG64 *)v64, 0x100000000ll ); CHECK( r == 10 && *v64 == 0x10000000all, "xadd %llx", *v64 );
    step = "lock xadd (InterlockedIncrement64)";
    r = _InterlockedIncrement64( (LONG64 *)v64 ); CHECK( r == 0x10000000bll, "inc %llx", r );
    step = "lock cmpxchg (match)";
    r = _InterlockedCompareExchange64( (LONG64 *)v64, 0x1122334455667788ll, 0x10000000bll );
    CHECK( r == 0x10000000bll && *v64 == 0x1122334455667788ll, "cas %llx %llx", r, *v64 );
    step = "lock cmpxchg (no match)";
    r = _InterlockedCompareExchange64( (LONG64 *)v64, 1, 2 ); CHECK( r == 0x1122334455667788ll && *v64 == r, "cas2 %llx", *v64 );
    step = "lock cmpxchg (high bytes only)";
    *v64 = 0x100000000ll;
    r = _InterlockedCompareExchange64( (LONG64 *)v64, 0x200000000ll, 0x100000000ll );
    CHECK( r == 0x100000000ll && *v64 == 0x200000000ll, "cas3 %llx %llx", r, *v64 );
    step = "xchg (InterlockedExchange64)";
    r = _InterlockedExchange64( (LONG64 *)v64, -2 ); CHECK( r == 0x200000000ll && *v64 == -2, "xchg %llx", *v64 );
    step = "xchg pointer (InterlockedExchangePointer)";
    r = (LONG64)_InterlockedExchangePointer( (void **)v64, (void *)0x5555 ); CHECK( r == -2 && *v64 == 0x5555, "xchgp" );
    step = "lock cmpxchg pointer (InterlockedCompareExchangePointer)";
    r = (LONG64)_InterlockedCompareExchangePointer( (void **)v64, NULL, (void *)0x5555 ); CHECK( r == 0x5555 && !*v64, "casp" );
    step = "lock or";
    _InterlockedOr64( (LONG64 *)v64, 0x0100000000000001ll ); CHECK( *v64 == 0x0100000000000001ll, "or %llx", *v64 );
    step = "lock and";
    _InterlockedAnd64( (LONG64 *)v64, 0x0100000000000000ll ); CHECK( *v64 == 0x0100000000000000ll, "and %llx", *v64 );
    step = "lock bts";
    CHECK( !_interlockedbittestandset64( (LONG64 *)v64, 62 ) && *v64 == 0x4100000000000000ll, "bts %llx", *v64 );
    step = "lock xadd/add/cmpxchg/inc contention";
    *v64 = 0;
    run_threads( lock64_worker, NTHREADS );
    CHECK( *v64 == (LONG64)NTHREADS * iters, "count %lld, expected %d", *v64, NTHREADS * iters );
}

static void test_lock16( int off )
{
    SHORT r;
    v16 = obj_at( off );
    *v16 = 0x00ff;
    step = "lock xadd 16 (InterlockedIncrement16)";
    r = _InterlockedIncrement16( (SHORT *)v16 ); CHECK( r == 0x100 && *v16 == 0x100, "inc %x", *v16 );
    step = "lock cmpxchg 16";
    r = _InterlockedCompareExchange16( (SHORT *)v16, 0x7f00, 0x100 ); CHECK( r == 0x100 && *v16 == 0x7f00, "cas %x", *v16 );
    step = "xchg 16";
    r = __atomic_exchange_n( v16, 0, __ATOMIC_SEQ_CST );  /* xchg */
    CHECK( r == 0x7f00 && !*v16, "xchg %x", *v16 );
    step = "lock xadd/cmpxchg 16 contention";
    iters = min( iters, 8000 );   /* 4 * 8000 < 32768 */
    run_threads( lock16_worker, NTHREADS );
    CHECK( *v16 == NTHREADS * iters, "count %d, expected %d", *v16, NTHREADS * iters );
}

static void test_cmpxchg16b( int off )
{
    volatile __int128 *p = obj_at( off );
    LONG64 *q = (LONG64 *)p;
    q[0] = 1; q[1] = 2;
    step = "lock cmpxchg16b";
    CHECK( __sync_bool_compare_and_swap( p, ((__int128)2 << 64) | 1, ((__int128)4 << 64) | 3 )
           && q[0] == 3 && q[1] == 4, "cmpxchg16b" );
}

/* ---- SLIST (16-byte alignment is required on x64: cmpxchg16b) ------------------------------- */

typedef struct { SLIST_ENTRY entry; LONG value; } item_t;
static SLIST_HEADER *slist;
static item_t *items;

static void slist_worker( int idx )
{
    int i;
    for (i = 0; i < iters / 4; i++)
    {
        SLIST_ENTRY *e = InterlockedPopEntrySList( slist );
        if (e) InterlockedPushEntrySList( slist, e );
    }
}

static void test_slist( int off )
{
    int i, n = 0;
    SLIST_ENTRY *e;
    slist = obj_at( off );
    items = _aligned_malloc( 64 * sizeof(*items), MEMORY_ALLOCATION_ALIGNMENT );
    step = "InitializeSListHead";
    InitializeSListHead( slist );
    step = "InterlockedPushEntrySList";
    for (i = 0; i < 64; i++) { items[i].value = i; InterlockedPushEntrySList( slist, &items[i].entry ); }
    CHECK( QueryDepthSList( slist ) == 64, "depth %u", QueryDepthSList( slist ) );
    step = "InterlockedPopEntrySList";
    e = InterlockedPopEntrySList( slist );
    CHECK( e == &items[63].entry, "pop %p", e );
    InterlockedPushEntrySList( slist, e );
    step = "SList push/pop contention";
    run_threads( slist_worker, NTHREADS );
    step = "InterlockedFlushSList";
    for (e = InterlockedFlushSList( slist ); e; e = e->Next) n++;
    CHECK( n == 64, "%d entries after contention", n );
    _aligned_free( items );
}

/* ---- the test table ------------------------------------------------------------------------- */

static const struct test
{
    const char *name;
    void (*fn)( int off );
    int field, size;      /* the atomically accessed field: offset in the object, size */
    const char *what;
    int offsets[16];      /* -1 terminated */
} tests[] =
{
#define ALL_OFFS { 0, 1, 2, 4, 6, 8, 12, 14, 54, 60, -1 }
#define ONLY(n) { n, -1 }
    { "cs",          test_cs,           8, 4, "CRITICAL_SECTION Enter/Leave/TryEnter, LockCount at +8", ALL_OFFS },
    { "cs-spin",     test_cs_spin,      8, 4, "CRITICAL_SECTION with spin count 4000", ALL_OFFS },
    { "srw",         test_srw,          0, 8, "SRWLOCK exclusive/shared/try", ALL_OFFS },
    { "initonce",    test_initonce,     0, 8, "INIT_ONCE ExecuteOnce/Begin/Complete", ALL_OFFS },
    { "condvar",     test_condvar,      0, 8, "CONDITION_VARIABLE with CS and SRW", ALL_OFFS },
    { "waitonaddr",  test_waitonaddress, 0, 4, "WaitOnAddress/WakeByAddress 4 and 8 bytes", ALL_OFFS },
    { "lock32",      test_lock32,       0, 4, "x86 lock xadd/cmpxchg/xchg/or/and/bts/... 32-bit", ALL_OFFS },
    { "lock64",      test_lock64,       0, 8, "x86 lock ... 64-bit", ALL_OFFS },
    { "lock16",      test_lock16,       0, 2, "x86 lock xadd/cmpxchg/xchg 16-bit", { 0, 1, 2, 7, 15, 63, -1 } },
    { "cmpxchg16b",  test_cmpxchg16b,   0, 16, "x86 lock cmpxchg16b (x64 requires 16-byte alignment)", { 0, 16, -1 } },
    { "slist",       test_slist,        0, 16, "SLIST_HEADER push/pop/flush (x64 requires 16-byte alignment)", { 0, 16, 48, -1 } },
};

static const struct test *find_test( const char *name )
{
    unsigned i;
    for (i = 0; i < ARRAYSIZE(tests); i++) if (!strcmp( tests[i].name, name )) return &tests[i];
    return NULL;
}

static const char *placement( const struct test *t, int off )
{
    static char buf[64];
    int a = off + t->field, b = a + t->size - 1;
    if (t->size == 16 || !(a % t->size)) return "aligned";
    sprintf( buf, "misaligned%s", (a >> 6) != (b >> 6) ? ", crosses 64" : (a >> 4) != (b >> 4) ? ", crosses 16" : "" );
    return buf;
}

static void fail( const char *fmt, ... )
{
    char buf[256];
    va_list args;
    va_start( args, fmt );
    vsnprintf( buf, sizeof(buf), fmt, args );
    va_end( args );
    printf( "FAIL %s: %s: %s\n", case_name, step, buf );
    fflush( stdout );
    failed = 2;
}

static LONG CALLBACK fault_handler( EXCEPTION_POINTERS *ep )
{
    EXCEPTION_RECORD *rec = ep->ExceptionRecord;
    HMODULE mod = NULL;
    char name[MAX_PATH] = "?", *p;
    const char *code;

    static LONG reported;

    switch (rec->ExceptionCode)
    {
    case EXCEPTION_DATATYPE_MISALIGNMENT: code = "EXCEPTION_DATATYPE_MISALIGNMENT"; break;
    case EXCEPTION_ACCESS_VIOLATION: code = "EXCEPTION_ACCESS_VIOLATION"; break;
    case EXCEPTION_ILLEGAL_INSTRUCTION: code = "EXCEPTION_ILLEGAL_INSTRUCTION"; break;
    case EXCEPTION_STACK_OVERFLOW: code = "EXCEPTION_STACK_OVERFLOW"; break;
    default:
        if (rec->ExceptionCode < 0xc0000000 && rec->ExceptionCode != 0x80000002) return EXCEPTION_CONTINUE_SEARCH;
        code = "exception";
    }
    if (InterlockedExchange( &reported, 1 )) { Sleep( INFINITE ); }   /* one report per process */
    if (GetModuleHandleExA( GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            rec->ExceptionAddress, &mod ))
    {
        GetModuleFileNameA( mod, name, sizeof(name) );
        if ((p = strrchr( name, '\\' ))) memmove( name, p + 1, strlen( p ) );
    }
    printf( "FAIL %s: %s: %s (%08lx) at %p (%s+0x%llx)\n", case_name, step, code, rec->ExceptionCode,
            rec->ExceptionAddress, name, mod ? (ULONGLONG)((BYTE *)rec->ExceptionAddress - (BYTE *)mod) : 0ull );
    fflush( stdout );
    TerminateProcess( GetCurrentProcess(), 3 );
    return EXCEPTION_CONTINUE_SEARCH;
}

static int run_one( const struct test *t, int off )
{
    sprintf( case_name, "%s off=%d", t->name, off );
    step = "start";
    failed = 0;
    memset( arena, 0, 0x4000 );
    t->fn( off );
    if (failed == 2) return 1;
    printf( "PASS %s (%s)\n", case_name, placement( t, off ) );
    fflush( stdout );
    return 0;
}

/* ATOMICS_FILTER: comma-separated substrings of test names */
static int filter_match( const char *filter, const char *name )
{
    char buf[256], *tok;
    lstrcpynA( buf, filter, sizeof(buf) );
    for (tok = strtok( buf, "," ); tok; tok = strtok( NULL, "," )) if (strstr( name, tok )) return 1;
    return 0;
}

static int list_has( const char *list, const char *item )
{
    char buf[256], *tok;
    lstrcpynA( buf, list, sizeof(buf) );
    for (tok = strtok( buf, "," ); tok; tok = strtok( NULL, "," )) if (!strcmp( tok, item )) return 1;
    return 0;
}

int main( int argc, char **argv )
{
    const char *filter = getenv( "ATOMICS_FILTER" ), *offsets = getenv( "ATOMICS_OFFSETS" ), *env;
    DWORD timeout = 30;
    int pass = 0, fails = 0, repeat = 1, rep;
    unsigned i, j;

    if ((env = getenv( "ATOMICS_ITERS" ))) iters = atoi( env );
    if ((env = getenv( "ATOMICS_TIMEOUT" ))) timeout = atoi( env );
    if ((env = getenv( "ATOMICS_REPEAT" ))) repeat = atoi( env );
    if ((env = getenv( "ATOMICS_LOCKOP" ))) lock_op = atoi( env );
    setvbuf( stdout, NULL, _IONBF, 0 );
    arena = VirtualAlloc( NULL, 0x10000, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE );
    AddVectoredExceptionHandler( 1, fault_handler );

    if (argc > 1 && !strcmp( argv[1], "list" ))
    {
        for (i = 0; i < ARRAYSIZE(tests); i++) printf( "%-12s %s\n", tests[i].name, tests[i].what );
        return 0;
    }
    if (argc > 1)   /* one test (in this process) */
    {
        const struct test *t = find_test( argv[1] );
        if (!t) { printf( "unknown test %s\n", argv[1] ); return 2; }
        if (argc > 2) return run_one( t, atoi( argv[2] ) );
        for (j = 0; t->offsets[j] >= 0; j++) if (run_one( t, t->offsets[j] )) fails++;
        return fails ? 1 : 0;
    }

    printf( "[atomics] %d threads, %d iterations per thread, timeout %lu s per case\n", NTHREADS, iters, timeout );
    for (i = 0; i < ARRAYSIZE(tests); i++)
    {
        if (filter && !filter_match( filter, tests[i].name )) continue;
        for (j = 0; tests[i].offsets[j] >= 0; j++)
        for (rep = 0; rep < repeat; rep++)
        {
            char offstr[16];
            char cmd[MAX_PATH + 64], self[MAX_PATH];
            STARTUPINFOA si = { sizeof(si) };
            PROCESS_INFORMATION pi;
            DWORD code = 0, res;

            sprintf( offstr, "%d", tests[i].offsets[j] );
            if (offsets && !list_has( offsets, offstr )) continue;
            sprintf( case_name, "%s off=%d", tests[i].name, tests[i].offsets[j] );
            GetModuleFileNameA( NULL, self, sizeof(self) );
            sprintf( cmd, "\"%s\" %s %d", self, tests[i].name, tests[i].offsets[j] );
            if (!CreateProcessA( self, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi ))
            {
                printf( "FAIL %s: CreateProcess error %lu\n", case_name, GetLastError() ); fails++; continue;
            }
            res = WaitForSingleObject( pi.hProcess, timeout * 1000 );
            if (res == WAIT_TIMEOUT)
            {
                TerminateProcess( pi.hProcess, 4 );
                printf( "FAIL %s (%s): timeout after %lu s (hang)\n", case_name,
                        placement( &tests[i], tests[i].offsets[j] ), timeout );
                fails++;
            }
            else
            {
                GetExitCodeProcess( pi.hProcess, &code );
                if (code) fails++; else pass++;
                if (code && code != 1 && code != 3)
                    printf( "FAIL %s (%s): child exit code %08lx\n", case_name,
                            placement( &tests[i], tests[i].offsets[j] ), code );
            }
            CloseHandle( pi.hProcess ); CloseHandle( pi.hThread );
        }
    }
    printf( "[atomics] done: %d pass, %d fail\n", pass, fails );
    return fails ? 1 : 0;
}
