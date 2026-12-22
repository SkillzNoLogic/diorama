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
 *   pe-atomics.exe here             run every case in this process (a fault ends the run); for the app
 *   pe-atomics.exe list             list the tests
 *
 * Environment: ATOMICS_FILTER=<comma-separated substrings of test names>, ATOMICS_TIMEOUT=<s per case, default 30>,
 * ATOMICS_ITERS=<contention iterations per thread, default 20000>,
 * ATOMICS_LOCKOP=<0-3: every lock32/lock64 contention thread uses only xadd, add, cmpxchg or inc>,
 * ATOMICS_SET=<old: the 91 cases of the first version (cs..slist), new: the others>,
 * ATOMICS_VERBOSE=1 <print a hash per instruction form in the test 'forms'>,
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

/* ---- every locked form against its aligned twin, and contention over all of them ------------ */

#if defined(__x86_64__) && !defined(__arm64ec__)
#define HAVE_FORMS

#define FL_CF 0x001
#define FL_ZF 0x040
#define FL_ALL  0x8d5   /* CF PF AF ZF SF OF */
#define FL_LOGIC 0x8c5  /* AF is undefined after and/or/xor */

struct regs { ULONG64 r, a, d, b, c; };
typedef void (*form_fn)( void *p, struct regs *s, ULONG64 *flags );
struct form { const char *name; int size; unsigned flags; form_fn fn; };

/* the Win64 ABI has no red zone, so push/pop are fine here */
#define FORM( id, insn ) \
static void __attribute__((noinline)) id( void *p, struct regs *s, ULONG64 *flags ) \
{ \
    __asm__ volatile( "pushq %[f]\n\tpopfq\n\t" insn "\n\tpushfq\n\tpopq %[f]\n\tcld" \
                      : [f] "+r"(*flags), [r] "+r"(s->r), "+a"(s->a), "+d"(s->d), "+b"(s->b), "+c"(s->c) \
                      : [p] "r"(p) : "memory", "cc" ); \
}
#define FORM_SIZES( id, op ) \
    FORM( id##_16, op "w %w[r], (%[p])" ) FORM( id##_32, op "l %k[r], (%[p])" ) FORM( id##_64, op "q %q[r], (%[p])" )
#define FORM_IB( id, op, imm ) \
    FORM( id##_16, op "w $" imm ", (%[p])" ) FORM( id##_32, op "l $" imm ", (%[p])" ) FORM( id##_64, op "q $" imm ", (%[p])" )
#define FORM_ID( id, op, imm16, imm ) \
    FORM( id##_16, op "w $" imm16 ", (%[p])" ) FORM( id##_32, op "l $" imm ", (%[p])" ) FORM( id##_64, op "q $" imm ", (%[p])" )
#define FORM_UN( id, op ) \
    FORM( id##_16, op "w (%[p])" ) FORM( id##_32, op "l (%[p])" ) FORM( id##_64, op "q (%[p])" )
#define ARITH( op ) \
    FORM_SIZES( f_##op, "lock " #op ) FORM_IB( f_##op##_ib, "lock " #op, "-3" ) \
    FORM_ID( f_##op##_id, "lock " #op, "0x1234", "0x12345678" ) FORM_IB( f_##op##_i0, "lock " #op, "1" )
ARITH( add ) ARITH( or ) ARITH( adc ) ARITH( sbb ) ARITH( and ) ARITH( sub ) ARITH( xor )
FORM_UN( f_inc, "lock inc" ) FORM_UN( f_dec, "lock dec" ) FORM_UN( f_not, "lock not" ) FORM_UN( f_neg, "lock neg" )
FORM_SIZES( f_xadd, "lock xadd" ) FORM_SIZES( f_cmpxchg, "lock cmpxchg" )
FORM_SIZES( f_xchg, "xchg" ) FORM_SIZES( f_lxchg, "lock xchg" )
FORM_SIZES( f_bts, "lock bts" ) FORM_SIZES( f_btr, "lock btr" ) FORM_SIZES( f_btc, "lock btc" )
FORM_IB( f_bts_ib, "lock bts", "13" ) FORM_IB( f_btr_ib, "lock btr", "13" ) FORM_IB( f_btc_ib, "lock btc", "13" )
FORM( f_cmpxchg8b, "lock cmpxchg8b (%[p])" )

#define F3( id, name, fl ) { name, 2, fl, id##_16 }, { name, 4, fl, id##_32 }, { name, 8, fl, id##_64 }
#define FARITH( op, fl ) \
    F3( f_##op, "lock " #op " Ed,Gd", fl ), F3( f_##op##_ib, "lock " #op " Ed,Ib", fl ), \
    F3( f_##op##_id, "lock " #op " Ed,Id", fl ), F3( f_##op##_i0, "lock " #op " Ed,1", fl )
static const struct form forms[] =
{
    FARITH( add, FL_ALL ), FARITH( or, FL_LOGIC ), FARITH( adc, FL_ALL ), FARITH( sbb, FL_ALL ),
    FARITH( and, FL_LOGIC ), FARITH( sub, FL_ALL ), FARITH( xor, FL_LOGIC ),
    F3( f_inc, "lock inc", FL_ALL ), F3( f_dec, "lock dec", FL_ALL ), F3( f_not, "lock not", FL_ALL ),
    F3( f_neg, "lock neg", FL_ALL ), F3( f_xadd, "lock xadd", FL_ALL ), F3( f_cmpxchg, "lock cmpxchg", FL_ALL ),
    F3( f_xchg, "xchg", FL_ALL ), F3( f_lxchg, "lock xchg", FL_ALL ),
    /* undefined after bt*: OF SF AF PF; ZF is unchanged */
    F3( f_bts, "lock bts Ed,Gd", FL_CF ), F3( f_btr, "lock btr Ed,Gd", FL_CF ), F3( f_btc, "lock btc Ed,Gd", FL_CF ),
    F3( f_bts_ib, "lock bts Ed,Ib", FL_CF ), F3( f_btr_ib, "lock btr Ed,Ib", FL_CF ), F3( f_btc_ib, "lock btc Ed,Ib", FL_CF ),
    { "lock cmpxchg8b", 8, FL_ZF, f_cmpxchg8b },
};

/* one thread: each form at the misaligned address must do exactly what it does at an aligned one:
 * memory (with 32 bytes around it), registers and flags */
/* hash of the aligned results; the same on every CPU (see ATOMICS_VERBOSE) */
static ULONG64 forms_hash;
static void hash( ULONG64 v ) { forms_hash = (forms_hash ^ v) * 0x100000001b3ull; forms_hash ^= forms_hash >> 29; }

static void test_forms( int off )
{
    static const ULONG64 vals[] = { 0, 1, ~0ull, 0x8000000080008000ull, 0x7fffffff7fff7fffull, 0x0123456789abcdefull,
                                    0x00000001ffffffffull, 0xfedcba9876543210ull };
    BYTE *t = obj_at( off + 64 ), *ref = arena + 0x9000 + 64;
    unsigned f, v, r, c;
    int i;

    for (f = 0; f < ARRAYSIZE(forms); f++, getenv( "ATOMICS_VERBOSE" ) &&
             printf( "[atomics] forms off=%d %s/%d hash %016llx\n", off, forms[f - 1].name, forms[f - 1].size * 8, forms_hash ), forms_hash = 0)
    for (v = 0; v < ARRAYSIZE(vals); v++)
    for (r = 0; r < ARRAYSIZE(vals); r++)
    for (c = 0; c < 4; c++)
    {
        struct regs s = { vals[r], 0x1111222233334444ull, 0x5555666677778888ull, 0x99990000aaaabbbbull, 0xccccddddeeeeffffull }, sr;
        ULONG64 fl = 0x202 | (c & 1 ? FL_CF : 0) | (c & 2 ? FL_ZF : 0), flr = fl;

        step = forms[f].name;
        for (i = 0; i < 72; i++) t[i - 32] = ref[i - 32] = (BYTE)(i * 37 + 11);
        memcpy( t, &vals[v], 8 ); memcpy( ref, &vals[v], 8 );
        if (strstr( forms[f].name, " bt" )) s.r = (LONG64)((r * 23) & 127) - 64;   /* also outside the operand */
        if (c & 1) { s.a = vals[v]; s.d = vals[v] >> 32; }                        /* cmpxchg: equal */
        sr = s;
        forms[f].fn( ref, &sr, &flr );
        forms[f].fn( t, &s, &fl );
        for (i = -32; i < 40; i += 8) hash( *(ULONG64 *)(ref + i) );
        hash( sr.r ); hash( sr.a ); hash( sr.d ); hash( flr & forms[f].flags );
        CHECK( !memcmp( t - 32, ref - 32, 72 ), "%d-bit, value %llx operand %llx: memory %llx, aligned %llx", forms[f].size * 8,
               vals[v], sr.r, *(ULONG64 *)t, *(ULONG64 *)ref );
        CHECK( !memcmp( &s, &sr, sizeof(s) ), "%d-bit, value %llx operand %llx: registers differ (rax %llx/%llx reg %llx/%llx)",
               forms[f].size * 8, vals[v], vals[r], s.a, sr.a, s.r, sr.r );
        CHECK( !((fl ^ flr) & forms[f].flags), "%d-bit, value %llx operand %llx: flags %llx, aligned %llx", forms[f].size * 8,
               vals[v], vals[r], fl & forms[f].flags, flr & forms[f].flags );
    }
}

static BYTE *mp;            /* the operand of the contention tests */
static int msize;
static volatile LONG64 sum_in, sum_out;
static volatile LONG lost;

static ULONG64 load( const void *p, int size )
{
    return size == 2 ? *(volatile USHORT *)p : size == 4 ? *(volatile ULONG *)p : *(volatile ULONG64 *)p;
}
static void store( void *p, ULONG64 v, int size )
{
    if (size == 2) *(volatile USHORT *)p = v; else if (size == 4) *(volatile ULONG *)p = v; else *(volatile ULONG64 *)p = v;
}

/* add 1 in every way there is */
#define ADD1( suf, reg, ty ) do { switch (k) { \
    case 0: { ty o = 1; __asm__ volatile( "lock xadd" suf " %" reg "0, %1" : "+r"(o), "+m"(*(volatile ty *)mp) :: "cc" ); break; } \
    case 1: { ty o = 1; __asm__ volatile( "lock add" suf " %" reg "1, %0" : "+m"(*(volatile ty *)mp) : "r"(o) : "cc" ); break; } \
    case 2: __asm__ volatile( "lock add" suf " $1, %0" : "+m"(*(volatile ty *)mp) :: "cc" ); break; \
    case 3: __asm__ volatile( "lock sub" suf " $-1, %0" : "+m"(*(volatile ty *)mp) :: "cc" ); break; \
    case 4: { ty o = (ty)-1; __asm__ volatile( "lock sub" suf " %" reg "1, %0" : "+m"(*(volatile ty *)mp) : "r"(o) : "cc" ); break; } \
    case 5: __asm__ volatile( "lock inc" suf " %0" : "+m"(*(volatile ty *)mp) :: "cc" ); break; \
    case 6: __asm__ volatile( "stc\n\tlock adc" suf " $0, %0" : "+m"(*(volatile ty *)mp) :: "cc" ); break; \
    case 7: { ty o = 0; __asm__ volatile( "stc\n\tlock adc" suf " %" reg "1, %0" : "+m"(*(volatile ty *)mp) : "r"(o) : "cc" ); break; } \
    case 8: __asm__ volatile( "stc\n\tlock sbb" suf " $-2, %0" : "+m"(*(volatile ty *)mp) :: "cc" ); break; \
    case 9: { ty o = (ty)-1; __asm__ volatile( "clc\n\tlock sbb" suf " %" reg "1, %0" : "+m"(*(volatile ty *)mp) : "r"(o) : "cc" ); break; } \
    case 10: /* -(~x) = x + 1 in two steps would not be atomic: dec and +2 instead */ \
        __asm__ volatile( "lock dec" suf " %0\n\tlock add" suf " $2, %0" : "+m"(*(volatile ty *)mp) :: "cc" ); break; \
    default: { ty o = (ty)load( mp, sizeof(ty) ), n; BYTE ok; \
        do { n = o + 1; __asm__ volatile( "lock cmpxchg" suf " %" reg "3, %1\n\tsete %2" \
                 : "+a"(o), "+m"(*(volatile ty *)mp), "=q"(ok) : "r"(n) : "cc" ); } while (!ok); break; } } } while (0)

static void add_worker( int idx )
{
    int i;
    for (i = 0; i < iters; i++)
    {
        int k = (i + idx * 3) % 12;
        if (msize == 2) ADD1( "w", "w", USHORT ); else if (msize == 4) ADD1( "l", "k", ULONG ); else ADD1( "q", "q", ULONG64 );
    }
}

static void test_add( int off, int size )
{
    ULONG64 mask = size == 8 ? ~0ull : (1ull << size * 8) - 1, start = 0x00ffff00ffff8000ull & mask, want;
    mp = obj_at( off ); msize = size;
    step = "xadd/add/sub/inc/dec/adc/sbb/cmpxchg contention";
    store( mp, start, size );     /* carries cross the byte where the operand is split */
    want = (start + (ULONG64)NTHREADS * iters) & mask;
    run_threads( add_worker, NTHREADS );
    CHECK( load( mp, size ) == want, "value %llx, expected %llx (%lld lost)", load( mp, size ), want,
           (LONG64)((want - load( mp, size )) & mask) );
}
static void test_add16( int off ) { test_add( off, 2 ); }
static void test_add32( int off ) { test_add( off, 4 ); }
static void test_add64( int off ) { test_add( off, 8 ); }

/* every thread owns some bits, sets and clears them in every way and checks that they stay so */
static void bit_worker( int idx )
{
    int i;
    for (i = 0; i < iters; i++)
    {
        int bit = (idx + NTHREADS * (i % (msize * 2))) & (msize * 8 - 1);
        ULONG64 m = 1ull << bit, b = bit;
        void *p = mp;
        BYTE cf = 0, cf2 = 1;
#define BITS( suf, reg ) do { switch (i % 3) { \
        case 0: __asm__ volatile( "lock or" suf " %" reg "1, (%0)" :: "r"(p), "r"(m) : "memory", "cc" ); break; \
        case 1: __asm__ volatile( "lock bts" suf " %" reg "2, (%1)\n\tsetc %0" : "=q"(cf) : "r"(p), "r"(b) : "memory", "cc" ); break; \
        case 2: __asm__ volatile( "lock btc" suf " %" reg "2, (%1)\n\tsetc %0" : "=q"(cf) : "r"(p), "r"(b) : "memory", "cc" ); break; } \
        if (cf || !(load( p, msize ) & m)) InterlockedIncrement( &lost ); \
        switch (i / 3 % 3) { \
        case 0: __asm__ volatile( "lock and" suf " %" reg "1, (%0)" :: "r"(p), "r"(~m) : "memory", "cc" ); break; \
        case 1: __asm__ volatile( "lock btr" suf " %" reg "2, (%1)\n\tsetc %0" : "=q"(cf2) : "r"(p), "r"(b) : "memory", "cc" ); break; \
        case 2: __asm__ volatile( "lock xor" suf " %" reg "1, (%0)" :: "r"(p), "r"(m) : "memory", "cc" ); break; } \
        if (!cf2 || (load( p, msize ) & m)) InterlockedIncrement( &lost ); } while (0)
        if (msize == 2) BITS( "w", "w" ); else if (msize == 4) BITS( "l", "k" ); else BITS( "q", "q" );
    }
}
static void test_bit( int off, int size )
{
    mp = obj_at( off ); msize = size; lost = 0;
    store( mp, 0, size );
    step = "or/bts/btc and and/btr/xor contention";
    run_threads( bit_worker, NTHREADS );
    CHECK( !lost && !load( mp, size ), "%ld wrong bits seen, value %llx after all bits were cleared", lost, load( mp, size ) );
}
static void test_bit16( int off ) { test_bit( off, 2 ); }
static void test_bit32( int off ) { test_bit( off, 4 ); }
static void test_bit64( int off ) { test_bit( off, 8 ); }

/* xchg: everything that was put in comes out once */
static void xchg_worker( int idx )
{
    LONG64 in = 0, out = 0;
    int i;
    for (i = 0; i < iters; i++)
    {
        ULONG64 v = (((ULONG64)(idx + 1) * 0x1f1f1f1f1f1f1f1full) ^ ((ULONG64)i * 0x9e3779b97f4a7c15ull)) & 0x00007fffffffffffull;
        USHORT v2 = v; ULONG v4 = v;
        if (msize == 2) { in += v2; __asm__ volatile( "xchgw %w0, (%1)" : "+r"(v2) : "r"(mp) : "memory" ); out += v2; }
        else if (msize == 4) { in += v4; __asm__ volatile( "xchgl %k0, (%1)" : "+r"(v4) : "r"(mp) : "memory" ); out += v4; }
        else { in += v; __asm__ volatile( "xchgq %q0, (%1)" : "+r"(v) : "r"(mp) : "memory" ); out += v; }
    }
    InterlockedExchangeAdd64( &sum_in, in ); InterlockedExchangeAdd64( &sum_out, out );
}
static void test_xchg( int off, int size )
{
    mp = obj_at( off ); msize = size; sum_in = sum_out = 0;
    store( mp, 0, size );
    step = "xchg contention";
    run_threads( xchg_worker, NTHREADS );
    CHECK( sum_in == sum_out + (LONG64)load( mp, size ), "values lost or torn (%llx in, %llx out)", sum_in,
           sum_out + load( mp, size ) );
}
static void test_xchg16( int off ) { test_xchg( off, 2 ); }
static void test_xchg32( int off ) { test_xchg( off, 4 ); }
static void test_xchg64( int off ) { test_xchg( off, 8 ); }

/* a spin lock as programs write it: xchg or lock cmpxchg to take it, a plain store to release it */
static volatile LONG64 spin_counter;
static void spin_worker( int idx )
{
    int i, n = iters / 4;
    for (i = 0; i < n; i++)
    {
        for (;;)
        {
            if ((i + idx) & 1) { ULONG v = 1; __asm__ volatile( "xchgl %0, (%1)" : "+r"(v) : "r"(mp) : "memory" ); if (!v) break; }
            else { ULONG o = 0, v = 1; __asm__ volatile( "lock cmpxchgl %1, (%2)" : "+a"(o) : "r"(v), "r"(mp) : "memory", "cc" ); if (!o) break; }
            YieldProcessor();
        }
        spin_counter = spin_counter + 1;
        /* Box64 doesn't keep x86's store order by default (BOX64_DYNAREC_STRONGMEM); not tested here */
        __asm__ volatile( "mfence" ::: "memory" );
        store( mp, 0, 4 );
    }
}
static void test_spinlock( int off )
{
    mp = obj_at( off ); spin_counter = 0;
    store( mp, 0, 4 );
    step = "spin lock (xchg / lock cmpxchg, plain store to unlock)";
    run_threads( spin_worker, NTHREADS );
    CHECK( spin_counter == NTHREADS * (iters / 4), "counter %lld, expected %d", spin_counter, NTHREADS * (iters / 4) );
}

static void c8b_worker( int idx )
{
    int i;
    for (i = 0; i < iters; i++)
    {
        ULONG64 old = load( mp, 8 );
        BYTE ok;
        if (idx & 1) { InterlockedIncrement64( (LONG64 *)mp ); continue; }
        do {
            ULONG a = (ULONG)old, d = (ULONG)(old >> 32);
            ULONG64 n = old + 1;
            __asm__ volatile( "lock cmpxchg8b (%5)\n\tsete %2" : "+a"(a), "+d"(d), "=q"(ok)
                              : "b"((ULONG)n), "c"((ULONG)(n >> 32)), "r"(mp) : "memory", "cc" );
            old = ((ULONG64)d << 32) | a;
        } while (!ok);
    }
}
static void test_cmpxchg8b( int off )
{
    mp = obj_at( off );
    store( mp, 0xffff8000ull, 8 );
    step = "cmpxchg8b / xadd contention";
    run_threads( c8b_worker, NTHREADS );
    CHECK( load( mp, 8 ) == 0xffff8000ull + NTHREADS * iters, "value %llx, expected %llx", load( mp, 8 ),
           0xffff8000ull + NTHREADS * iters );
}

/* Wine's ntdll and x86 code change the same misaligned variable: WakeConditionVariable is an atomic
 * increment of the low 32 bits in Wine (an implementation detail; not a test for real Windows) */
static void mixed_worker( int idx )
{
    int i;
    for (i = 0; i < iters; i++)
        if (idx & 1) WakeConditionVariable( (CONDITION_VARIABLE *)mp );
        else __asm__ volatile( "lock incl (%0)" :: "r"(mp) : "memory", "cc" );
}
static void test_mixed( int off )
{
    mp = obj_at( off );
    store( mp, 0x00ff8000, 4 );
    step = "WakeConditionVariable (ntdll) / lock inc (x86) contention";
    run_threads( mixed_worker, NTHREADS );
    CHECK( load( mp, 4 ) == 0x00ff8000 + NTHREADS * iters, "value %llx, expected %x", load( mp, 4 ), 0x00ff8000 + NTHREADS * iters );
}

/* the second part of the operand lies in a page that faults: nothing may be changed (or left locked)
 * before the exception, and the instruction must work when it is restarted. Offset: 16 KB boundary - n */
static volatile LONG prot_faults, prot_partial;
static BYTE *prot_page;
static LONG CALLBACK prot_handler( EXCEPTION_POINTERS *ep )
{
    DWORD old;
    if (ep->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || !prot_page) return EXCEPTION_CONTINUE_SEARCH;
    if (load( mp, 4 ) != 0x01ffffff) prot_partial++;
    VirtualProtect( prot_page, 0x4000, PAGE_READWRITE, &old );
    prot_faults++;
    return EXCEPTION_CONTINUE_EXECUTION;
}
static void test_protect( int off )
{
    static const char *const names[] = { "lock xadd (second page read-only)", "lock or (second page read-only)",
                                         "lock cmpxchg (second page read-only)", "lock adc (second page read-only)" };
    void *veh = AddVectoredExceptionHandler( 1, prot_handler );
    DWORD old;
    int i;
    mp = obj_at( off );
    prot_page = (BYTE *)(((ULONG_PTR)mp + 3) & ~(ULONG_PTR)0x3fff);
    for (i = 0; i < 4 * 8; i++)
    {
        ULONG want = 0x02000000, a = 0x01ffffff, one = 1;
        step = names[i & 3];
        store( mp, 0x01ffffff, 4 );
        prot_faults = prot_partial = 0;
        VirtualProtect( prot_page, 0x4000, PAGE_READONLY, &old );
        switch (i & 3)
        {
        case 0: __asm__ volatile( "lock xaddl %0, (%1)" : "+r"(one) : "r"(mp) : "memory", "cc" ); break;
        case 1: __asm__ volatile( "lock orl $0x02000000, (%0)" :: "r"(mp) : "memory", "cc" ); want = 0x03ffffff; break;
        case 2: __asm__ volatile( "lock cmpxchgl %1, (%2)" : "+a"(a) : "r"(0x02000000), "r"(mp) : "memory", "cc" ); break;
        case 3: __asm__ volatile( "stc\n\tlock adcl $0, (%0)" :: "r"(mp) : "memory", "cc" ); break;
        }
        if (prot_faults != 1 || prot_partial || load( mp, 4 ) != want)
        {
            fail( "%ld faults, %ld partial writes, value %llx, expected %lx", prot_faults, prot_partial, load( mp, 4 ), want );
            break;
        }
    }
    prot_page = NULL;
    RemoveVectoredExceptionHandler( veh );
}
#endif  /* HAVE_FORMS */

/* ---- the test table ------------------------------------------------------------------------- */

static const struct test
{
    const char *name;
    void (*fn)( int off );
    int field, size;      /* the atomically accessed field: offset in the object, size */
    const char *what;
    int offsets[24];      /* -1 terminated */
} tests[] =
{
#define ALL_OFFS { 0, 1, 2, 4, 6, 8, 12, 14, 54, 60, -1 }
/* 4094, 12286: across a 4 KB and a 16 KB page */
#define MORE_OFFS { 0, 1, 2, 3, 5, 7, 8, 9, 11, 12, 13, 14, 15, 60, 61, 63, 4094, 12286, -1 }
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
#ifdef HAVE_FORMS
    { "forms",       test_forms,        0, 8, "every x86 locked form 16/32/64-bit against its aligned twin", MORE_OFFS },
    { "add16",       test_add16,        0, 2, "contention: all ways to add 1, 16-bit", MORE_OFFS },
    { "add32",       test_add32,        0, 4, "contention: all ways to add 1, 32-bit", MORE_OFFS },
    { "add64",       test_add64,        0, 8, "contention: all ways to add 1, 64-bit", MORE_OFFS },
    { "bit16",       test_bit16,        0, 2, "contention: or/and/xor/bts/btr/btc, 16-bit", MORE_OFFS },
    { "bit32",       test_bit32,        0, 4, "contention: or/and/xor/bts/btr/btc, 32-bit", MORE_OFFS },
    { "bit64",       test_bit64,        0, 8, "contention: or/and/xor/bts/btr/btc, 64-bit", MORE_OFFS },
    { "xchg16",      test_xchg16,       0, 2, "contention: xchg without a lock prefix, 16-bit", MORE_OFFS },
    { "xchg32",      test_xchg32,       0, 4, "contention: xchg, 32-bit", MORE_OFFS },
    { "xchg64",      test_xchg64,       0, 8, "contention: xchg, 64-bit", MORE_OFFS },
    { "spinlock",    test_spinlock,     0, 4, "spin lock with xchg/lock cmpxchg and a plain store", MORE_OFFS },
    { "cmpxchg8b",   test_cmpxchg8b,    0, 8, "contention: cmpxchg8b and xadd", MORE_OFFS },
    { "mixed",       test_mixed,        0, 4, "ntdll (WakeConditionVariable) and x86 lock inc on one variable", MORE_OFFS },
    { "protect",     test_protect,      0, 4, "fault in the second part of the operand", { 12285, 12286, 12287, -1 } },
#endif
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
    memset( arena, 0, 0xa000 );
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
    const char *set = getenv( "ATOMICS_SET" );
    int pass = 0, fails = 0, repeat = 1, rep, is_new = 0;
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
    if (argc > 1 && !strcmp( argv[1], "here" ))   /* every case in this process: for the app, which has no child processes */
    {
        printf( "[atomics] Wine reports: LSE %d LRCPC %d LSE2 %d\n", IsProcessorFeaturePresent( 34 ),
                IsProcessorFeaturePresent( 45 ), IsProcessorFeaturePresent( 62 ) );
        for (i = 0; i < ARRAYSIZE(tests); i++)
        {
            if (filter && !filter_match( filter, tests[i].name )) continue;
            for (j = 0; tests[i].offsets[j] >= 0; j++)
                if (run_one( &tests[i], tests[i].offsets[j] )) fails++; else pass++;
        }
        printf( "[atomics] done: %d pass, %d fail\n", pass, fails );
        return fails;
    }
    if (argc > 1)   /* one test (in this process) */
    {
        const struct test *t = find_test( argv[1] );
        if (!t) { printf( "unknown test %s\n", argv[1] ); return 2; }
        if (argc > 2) return run_one( t, atoi( argv[2] ) );
        for (j = 0; t->offsets[j] >= 0; j++) if (run_one( t, t->offsets[j] )) fails++;
        return fails ? 1 : 0;
    }

    printf( "[atomics] Wine reports: CRYPTO %d CRC32 %d LSE %d LRCPC %d LSE2 %d", IsProcessorFeaturePresent( 30 ),
            IsProcessorFeaturePresent( 31 ), IsProcessorFeaturePresent( 34 ), IsProcessorFeaturePresent( 45 ),
            IsProcessorFeaturePresent( 62 ) );
#if defined(__x86_64__) && !defined(__arm64ec__)
    /* x64 programs also read the page directly: TickCountMultiplier, ProcessorFeatures[LSE] */
    printf( "; at 0x7ffe0000: tick multiplier %lx, LSE %d", *(volatile ULONG *)0x7ffe0004, *(volatile BYTE *)(0x7ffe0274 + 34) );
#endif
    printf( "\n[atomics] %d threads, %d iterations per thread, timeout %lu s per case\n", NTHREADS, iters, timeout );
    for (i = 0; i < ARRAYSIZE(tests); i++)
    {
        if (!strcmp( tests[i].name, "forms" )) is_new = 1;
        if (set && !strcmp( set, is_new ? "old" : "new" )) continue;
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
