/*
 * probe: which ARM64 atomic primitive is really atomic at which offset inside 16 bytes on this CPU.
 * Native ARM64 code (no Box64 involved). Docs: docs/m5/misaligned-atomics.md section 10.
 *
 *   probe.exe [all | single | mixed | neighbour | tear | fault]     (default all)
 *
 * PROBE_ITERS=<operations per thread and cell, default 50000>, PROBE_THREADS=<default 4>,
 * PROBE_REPEAT=<runs of each cell, the losses are added up, default 1>, PROBE_SIZES=<e.g. 4,8>.
 *
 * Build with -march=armv8-a+lse+rcpc (build.sh).
 *
 * Every table row is one primitive (or pair) and one operand size; column = offset of the operand
 * from a 16-byte boundary. Cells:
 *   .        exact (every increment arrived)
 *   <n>      n increments lost (or n torn reads / n overwritten neighbour bytes)
 *   F        the instruction raised EXCEPTION_DATATYPE_MISALIGNMENT (or another fault)
 *   x        not applicable (the operand crosses 16 bytes, the primitive works on one granule)
 */
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef unsigned __int128 u128;
#define NOINLINE __attribute__((noinline))

/* ---- the primitives: each adds 1 to the operand --------------------------------------------- */

#define EXCL( name, ty, w, sfx, ld, st, pre, post ) \
static NOINLINE void name( void *p ) \
{ \
    uint64_t v = 0; uint32_t s = 0; \
    __asm__ volatile( pre "1: " ld sfx " %" w "0, [%2]\n\tadd %" w "0, %" w "0, #1\n\t" \
                      st sfx " %w1, %" w "0, [%2]\n\tcbnz %w1, 1b\n\t" post \
                      : "+&r"(v), "+&r"(s) : "r"(p) : "memory", "cc" ); \
}
EXCL( ldxr2, uint16_t, "w", "h", "ldxr", "stxr", "", "" )
EXCL( ldxr4, uint32_t, "w", "",  "ldxr", "stxr", "", "" )
EXCL( ldxr8, uint64_t, "x", "",  "ldxr", "stxr", "", "" )
EXCL( ldaxr2, uint16_t, "w", "h", "ldaxr", "stlxr", "", "" )
EXCL( ldaxr4, uint32_t, "w", "",  "ldaxr", "stlxr", "", "" )
EXCL( ldaxr8, uint64_t, "x", "",  "ldaxr", "stlxr", "", "" )

/* The Box64 interpreter's shape: load and store exclusive in separate functions, dmb around them */
#define EXCL_CALL( n, ty, w, sfx ) \
static NOINLINE ty box_rd##n( void *p ) \
{ uint64_t v = 0; __asm__ volatile( "dmb ish\n\tldaxr" sfx " %" w "0, [%1]" : "+&r"(v) : "r"(p) : "memory" ); return (ty)v; } \
static NOINLINE int box_wr##n( void *p, ty val ) \
{ uint32_t s = 0; uint64_t v = val; \
  __asm__ volatile( "stlxr" sfx " %w0, %" w "1, [%2]\n\tdmb ish" : "+&r"(s) : "r"(v), "r"(p) : "memory" ); return s; } \
static void box##n( void *p ) { ty v; do v = box_rd##n( p ) + 1; while (box_wr##n( p, v )); }
EXCL_CALL( 2, uint16_t, "w", "h" )
EXCL_CALL( 4, uint32_t, "w", "" )
EXCL_CALL( 8, uint64_t, "x", "" )

/* Positive control: Box64's fallback for misaligned values (exclusive on the first byte, plain load and
 * store of the whole value). Not atomic by design: this row must show losses, or the threads of this
 * run did not really compete and the "." cells prove nothing. */
#define FIRST_BYTE( n, ty ) \
static NOINLINE void first##n( void *p ) \
{ \
    uint32_t b = 0, s = 0; ty v; \
    do { \
        __asm__ volatile( "dmb ish\n\tldaxrb %w0, [%1]" : "+&r"(b) : "r"(p) : "memory" ); \
        v = *(volatile ty *)p + 1; \
        __asm__ volatile( "stlxrb %w0, %w1, [%2]\n\tdmb ish" : "+&r"(s) : "r"(b), "r"(p) : "memory" ); \
    } while (s); \
    *(volatile ty *)p = v; \
}
FIRST_BYTE( 2, uint16_t )
FIRST_BYTE( 4, uint32_t )
FIRST_BYTE( 8, uint64_t )

#define LDADD( name, insn, w ) \
static NOINLINE void name( void *p ) \
{ uint64_t one = 1, old = 0; \
  __asm__ volatile( insn " %" w "1, %" w "0, [%2]" : "+&r"(old) : "r"(one), "r"(p) : "memory" ); }
LDADD( ldadd2, "ldaddh", "w" )
LDADD( ldadd4, "ldadd", "w" )
LDADD( ldadd8, "ldadd", "x" )
LDADD( ldaddal2, "ldaddalh", "w" )
LDADD( ldaddal4, "ldaddal", "w" )
LDADD( ldaddal8, "ldaddal", "x" )

#define CAS( name, ty, insn, w ) \
static NOINLINE void name( void *p ) \
{ \
    uint64_t old, cmp; \
    do { \
        uint64_t new_; \
        old = cmp = *(volatile ty *)p; new_ = (ty)(old + 1); \
        __asm__ volatile( insn " %" w "0, %" w "1, [%2]" : "+&r"(cmp) : "r"(new_), "r"(p) : "memory" ); \
    } while ((ty)cmp != (ty)old); \
}
CAS( cas2, uint16_t, "cash", "w" )
CAS( cas4, uint32_t, "cas", "w" )
CAS( cas8, uint64_t, "cas", "x" )
CAS( casal2, uint16_t, "casalh", "w" )
CAS( casal4, uint32_t, "casal", "w" )
CAS( casal8, uint64_t, "casal", "x" )

/* the operand's granule as one 16-byte value */
static inline u128 bump( u128 g, unsigned sh, int size )
{
    u128 mask = ((u128)1 << (size * 8)) - 1;
    return (g & ~(mask << sh)) | ((((g >> sh) + 1) & mask) << sh);
}
static inline void granule_casp( void *p, int size )
{
    uint64_t *g = (uint64_t *)((uintptr_t)p & ~15ull);
    unsigned sh = ((uintptr_t)p & 15) * 8;
    u128 old, new_;
    old = ((u128)((volatile uint64_t *)g)[1] << 64) | ((volatile uint64_t *)g)[0];
    for (;;)
    {
        register uint64_t c0 __asm__("x2"), c1 __asm__("x3"), n0 __asm__("x4"), n1 __asm__("x5");
        new_ = bump( old, sh, size );
        c0 = (uint64_t)old; c1 = (uint64_t)(old >> 64); n0 = (uint64_t)new_; n1 = (uint64_t)(new_ >> 64);
        __asm__ volatile( "caspal x2, x3, x4, x5, [%4]" : "+r"(c0), "+r"(c1) : "r"(n0), "r"(n1), "r"(g) : "memory" );
        u128 seen = ((u128)c1 << 64) | c0;
        if (seen == old) return;
        old = seen;
    }
}
static inline void granule_ldxp( void *p, int size )
{
    uint64_t *g = (uint64_t *)((uintptr_t)p & ~15ull);
    unsigned sh = ((uintptr_t)p & 15) * 8;
    uint32_t s = 0;
    do {
        uint64_t lo = 0, hi = 0;
        __asm__ volatile( "ldaxp %0, %1, [%2]" : "=&r"(lo), "=&r"(hi) : "r"(g) : "memory" );
        u128 n = bump( ((u128)hi << 64) | lo, sh, size );
        lo = (uint64_t)n; hi = (uint64_t)(n >> 64);
        __asm__ volatile( "stlxp %w0, %1, %2, [%3]" : "=&r"(s) : "r"(lo), "r"(hi), "r"(g) : "memory" );
    } while (s);
}
static NOINLINE void casp2( void *p ) { granule_casp( p, 2 ); }
static NOINLINE void casp4( void *p ) { granule_casp( p, 4 ); }
static NOINLINE void casp8( void *p ) { granule_casp( p, 8 ); }
static NOINLINE void ldxp2( void *p ) { granule_ldxp( p, 2 ); }
static NOINLINE void ldxp4( void *p ) { granule_ldxp( p, 4 ); }
static NOINLINE void ldxp8( void *p ) { granule_ldxp( p, 8 ); }

/* SWP: checked by conservation. Every thread swaps in values and adds up what it put in and got out */
static LONG64 swp_in, swp_out;
#define SWP( name, ty, insn, w ) \
static NOINLINE ty name( void *p, ty v ) \
{ uint64_t in = v, out = v; \
  __asm__ volatile( insn " %" w "1, %" w "0, [%2]" : "+&r"(out) : "r"(in), "r"(p) : "memory" ); return (ty)out; }
SWP( swpal2, uint16_t, "swpalh", "w" )
SWP( swpal4, uint32_t, "swpal", "w" )
SWP( swpal8, uint64_t, "swpal", "x" )

typedef void (*prim_fn)( void * );
static const struct prim { const char *name; prim_fn fn[3]; int granule; } prims[] =
{
    { "ldxr/stxr",     { ldxr2, ldxr4, ldxr8 }, 0 },
    { "ldaxr/stlxr",   { ldaxr2, ldaxr4, ldaxr8 }, 0 },
    { "box64-interp",  { box2, box4, box8 }, 0 },        /* ldaxr/stlxr in separate functions */
    { "first-byte (must lose)", { first2, first4, first8 }, 0 },
    { "ldadd",         { ldadd2, ldadd4, ldadd8 }, 0 },
    { "ldaddal",       { ldaddal2, ldaddal4, ldaddal8 }, 0 },
    { "cas",           { cas2, cas4, cas8 }, 0 },
    { "casal",         { casal2, casal4, casal8 }, 0 },
    { "ldaxp-granule", { ldxp2, ldxp4, ldxp8 }, 1 },
    { "caspal-granule",{ casp2, casp4, casp8 }, 1 },
};
enum { P_LDXR, P_LDAXR, P_BOX, P_FIRST, P_LDADD, P_LDADDAL, P_CAS, P_CASAL, P_LDXP, P_CASP, P_COUNT };
static const int sizes[3] = { 2, 4, 8 };

/* ---- harness -------------------------------------------------------------------------------- */

static int iters = 50000, nthreads = 4, repeat = 1;
static BYTE *arena;
static volatile LONG faults;
static volatile LONG started;
static void (*worker)( int idx );
static BYTE *cur;                    /* the operand */
static prim_fn fn_a, fn_b;
static int cur_size;
static volatile LONG64 bad;

static LONG CALLBACK fault_handler( EXCEPTION_POINTERS *ep )
{
    DWORD code = ep->ExceptionRecord->ExceptionCode;
    if (code != EXCEPTION_DATATYPE_MISALIGNMENT && code != EXCEPTION_ACCESS_VIOLATION
        && code != EXCEPTION_ILLEGAL_INSTRUCTION) return EXCEPTION_CONTINUE_SEARCH;
    InterlockedIncrement( &faults );
    ep->ContextRecord->Pc += 4;   /* skip the instruction */
    return EXCEPTION_CONTINUE_EXECUTION;
}

static DWORD WINAPI thread_proc( void *arg )
{
    InterlockedIncrement( &started );
    while (started < nthreads) YieldProcessor();
    worker( (int)(INT_PTR)arg );
    return 0;
}
static void run( void (*w)( int ) )
{
    HANDLE th[16];
    int i;
    worker = w; started = 0;
    for (i = 0; i < nthreads; i++) th[i] = CreateThread( NULL, 0, thread_proc, (void *)(INT_PTR)i, 0, NULL );
    WaitForMultipleObjects( nthreads, th, TRUE, INFINITE );
    for (i = 0; i < nthreads; i++) CloseHandle( th[i] );
}

static uint64_t rd( const void *p, int size ) { uint64_t v = 0; memcpy( &v, p, size ); return v; }

static void row_start( const char *what, int size )
{
    printf( "%-30.30s %d |", what, size );
}
static void cell( const char *fmt, ... )
{
    char b[32];
    va_list a;
    va_start( a, fmt ); vsnprintf( b, sizeof(b), fmt, a ); va_end( a );
    printf( "%7s", b );
}
static void header( const char *title )
{
    int i;
    printf( "\n[probe] %s\n%-30s %s |", title, "", "B" );
    for (i = 0; i < 16; i++) printf( "%7d", i );
    printf( "\n" );
}
static void count_cell( int64_t n ) { if (n) cell( "%lld", (long long)n ); else cell( "." ); }

/* does one uncontended operation fault or give a wrong result? */
static int check_one( prim_fn fn, int size )
{
    uint64_t v;
    faults = 0;
    memset( arena, 0, 256 );
    fn( cur );
    if (faults) return 1;
    v = rd( cur, size );
    if (v != 1) { cell( "BAD" ); return 2; }
    return 0;
}

static void count_worker( int idx )
{
    prim_fn fn = (idx & 1) ? fn_b : fn_a;
    void *p = cur;
    int i;
    for (i = 0; i < iters; i++) fn( p );
}

static int size_on( int size )
{
    static const char *list; static int init;
    char b[8];
    if (!init) { list = getenv( "PROBE_SIZES" ); init = 1; }
    sprintf( b, "%d", size );
    return !list || strstr( list, b );
}

static void count_row( const char *name, const struct prim *a, const struct prim *b, int si )
{
    int off, r, size = sizes[si];
    uint64_t mask = size == 8 ? ~0ull : (1ull << (size * 8)) - 1;
    if (!size_on( size )) return;
    row_start( name, size );
    for (off = 0; off < 16; off++)
    {
        int64_t lost = 0;
        int e;
        cur = arena + 64 + off;
        if (off + size > 16 && (a->granule || b->granule)) { cell( "x" ); continue; }
        fn_a = a->fn[si]; fn_b = b->fn[si];
        if ((e = check_one( fn_a, size )) || (e = check_one( fn_b, size ))) { if (e == 1) cell( "F" ); continue; }
        for (r = 0; r < repeat; r++)
        {
            memset( arena, 0, 256 );
            run( count_worker );
            lost += ((uint64_t)nthreads * iters - rd( cur, size )) & mask;
        }
        count_cell( lost );
    }
    printf( "\n" );
}

static void swp_worker( int idx )
{
    LONG64 in = 0, out = 0;
    int i;
    for (i = 0; i < iters; i++)
    {
        /* all bytes of the value differ between any two swaps close in time: a torn swap shows */
        uint64_t v = ((uint64_t)(idx + 1) * 0x0101010101010101ull * 31) ^ ((uint64_t)i * 0x9e3779b97f4a7c15ull);
        if (cur_size == 2) { in += (uint16_t)v; out += swpal2( cur, (uint16_t)v ); }
        else if (cur_size == 4) { in += (uint32_t)v; out += swpal4( cur, (uint32_t)v ); }
        else { v &= 0x00007fffffffffffull; in += v; out += swpal8( cur, v ); }
    }
    InterlockedExchangeAdd64( &swp_in, in ); InterlockedExchangeAdd64( &swp_out, out );
}
static void swp_row( int si )
{
    int off, r;
    cur_size = sizes[si];
    if (!size_on( cur_size )) return;
    row_start( "swpal (bad = values lost)", cur_size );
    for (off = 0; off < 16; off++)
    {
        int broken = 0;
        cur = arena + 64 + off;
        faults = 0;
        if (cur_size == 2) swpal2( cur, 1 ); else if (cur_size == 4) swpal4( cur, 1 ); else swpal8( cur, 1 );
        if (faults) { cell( "F" ); continue; }
        for (r = 0; r < repeat; r++)
        {
            memset( arena, 0, 256 );
            swp_in = swp_out = 0;
            run( swp_worker );
            if (swp_in != swp_out + (LONG64)rd( cur, cur_size )) broken++;
        }
        if (broken) cell( "bad" ); else cell( "." );
    }
    printf( "\n" );
}

/* odd threads store to the bytes of the same granule that are not part of the operand and check that
 * their value stays there; even threads use the primitive */
static void neighbour_worker( int idx )
{
    BYTE *g = arena + 64, *lo, *hi;
    int i, n = 0, t = idx / 2, b;
    volatile BYTE *mine;
    if (!(idx & 1)) { for (i = 0; i < iters; i++) fn_a( cur ); return; }
    lo = cur; hi = cur + cur_size;
    /* the t-th free byte before/after the operand */
    for (b = 0, mine = NULL; b < 16; b++)
        if ((g + b < lo || g + b >= hi) && n++ == t) mine = g + b;
    if (!mine) return;
    for (i = 0; i < iters; i++)
    {
        *mine = (BYTE)i;
        YieldProcessor();
        if (*mine != (BYTE)i) InterlockedIncrement64( &bad );
    }
}
static void neighbour_row( const struct prim *a, int si )
{
    int off, r;
    cur_size = sizes[si];
    if (!size_on( cur_size )) return;
    row_start( a->name, cur_size );
    for (off = 0; off < 16; off++)
    {
        int64_t n = 0;
        int e;
        cur = arena + 64 + off;
        if (off + cur_size > 16) { cell( "x" ); continue; }
        fn_a = a->fn[si];
        if ((e = check_one( fn_a, cur_size ))) { if (e == 1) cell( "F" ); continue; }
        for (r = 0; r < repeat; r++)
        {
            memset( arena, 0, 256 );
            bad = 0;
            run( neighbour_worker );
            n += bad;
            n += ((uint64_t)((nthreads + 1) / 2) * iters - rd( cur, cur_size ))
                 & (cur_size == 8 ? ~0ull : (1ull << (cur_size * 8)) - 1);
        }
        count_cell( n );
    }
    printf( "\n" );
}

/* plain loads and stores: even threads store all-zeros / all-ones, odd threads look for a mix */
static int tear_ldapr;
static void tear_worker( int idx )
{
    int i;
    LONG64 n = 0;
    for (i = 0; i < iters; i++)
    {
        uint64_t v = (i & 1) ? ~0ull : 0;
        if (cur_size == 2)
        {
            if (!(idx & 1)) __asm__ volatile( "strh %w0, [%1]" :: "r"(v), "r"(cur) : "memory" );
            else { if (tear_ldapr) __asm__ volatile( "ldaprh %w0, [%1]" : "=r"(v) : "r"(cur) : "memory" );
                   else __asm__ volatile( "ldrh %w0, [%1]" : "=r"(v) : "r"(cur) : "memory" );
                   if (v && v != 0xffff) n++; }
        }
        else if (cur_size == 4)
        {
            if (!(idx & 1)) __asm__ volatile( "str %w0, [%1]" :: "r"(v), "r"(cur) : "memory" );
            else { if (tear_ldapr) __asm__ volatile( "ldapr %w0, [%1]" : "=r"(v) : "r"(cur) : "memory" );
                   else __asm__ volatile( "ldr %w0, [%1]" : "=r"(v) : "r"(cur) : "memory" );
                   if (v && v != 0xffffffff) n++; }
        }
        else
        {
            if (!(idx & 1)) __asm__ volatile( "str %0, [%1]" :: "r"(v), "r"(cur) : "memory" );
            else { if (tear_ldapr) __asm__ volatile( "ldapr %0, [%1]" : "=r"(v) : "r"(cur) : "memory" );
                   else __asm__ volatile( "ldr %0, [%1]" : "=r"(v) : "r"(cur) : "memory" );
                   if (v && v != ~0ull) n++; }
        }
    }
    InterlockedExchangeAdd64( &bad, n );
}
static void tear_row( int si, int ldapr )
{
    int off;
    uint64_t v = 0;
    cur_size = sizes[si];
    tear_ldapr = ldapr;
    if (!size_on( cur_size )) return;
    row_start( ldapr ? "str / ldapr (n = torn reads)" : "str / ldr (n = torn reads)", cur_size );
    for (off = 0; off < 16; off++)
    {
        cur = arena + 64 + off;
        memset( arena, 0, 256 );
        faults = 0;
        if (ldapr)
        {
            if (cur_size == 2) __asm__ volatile( "ldaprh %w0, [%1]" : "+r"(v) : "r"(cur) : "memory" );
            else if (cur_size == 4) __asm__ volatile( "ldapr %w0, [%1]" : "+r"(v) : "r"(cur) : "memory" );
            else __asm__ volatile( "ldapr %0, [%1]" : "+r"(v) : "r"(cur) : "memory" );
            if (faults) { cell( "F" ); continue; }
        }
        bad = 0;
        run( tear_worker );
        count_cell( bad );
    }
    printf( "\n" );
}

/* which instructions fault where (one uncontended instruction each) */
#define FAULT_ROW( name, size, code ) do { \
    if (size_on( size )) { \
        row_start( name, size ); \
        for (off = 0; off < 16; off++) { \
            BYTE *p = arena + 64 + off; uint64_t v = 0; uint32_t s = 0; \
            faults = 0; \
            __asm__ volatile( code : "+&r"(v), "+&r"(s) : "r"(p) : "memory" ); \
            (void)v; (void)s; \
            if (faults) cell( "F" ); else cell( "." ); \
        } \
        printf( "\n" ); } } while (0)

static void fault_rows( void )
{
    int off;
    header( "FAULTS: one uncontended instruction (F = fault)" );
    FAULT_ROW( "ldar", 4, "ldar %w0, [%2]" );
    FAULT_ROW( "ldar", 8, "ldar %0, [%2]" );
    FAULT_ROW( "ldapr", 4, "ldapr %w0, [%2]" );
    FAULT_ROW( "ldapr", 8, "ldapr %0, [%2]" );
    FAULT_ROW( "stlr", 4, "stlr %w0, [%2]" );
    FAULT_ROW( "stlr", 8, "stlr %0, [%2]" );
    FAULT_ROW( "ldaxr+clrex", 2, "ldaxrh %w0, [%2]\n\tclrex" );
    FAULT_ROW( "ldaxr+clrex", 4, "ldaxr %w0, [%2]\n\tclrex" );
    FAULT_ROW( "ldaxr+clrex", 8, "ldaxr %0, [%2]\n\tclrex" );
    FAULT_ROW( "ldaddal", 2, "ldaddalh %w1, %w0, [%2]" );
    FAULT_ROW( "ldaddal", 4, "ldaddal %w1, %w0, [%2]" );
    FAULT_ROW( "ldaddal", 8, "ldaddal %x1, %0, [%2]" );
    FAULT_ROW( "casal", 4, "casal %w0, %w1, [%2]" );
    FAULT_ROW( "casal", 8, "casal %0, %x1, [%2]" );
    FAULT_ROW( "swpal", 4, "swpal %w1, %w0, [%2]" );
    FAULT_ROW( "swpal", 8, "swpal %x1, %0, [%2]" );
}

/* what Wine tells programs (and box64ec.dll) about this CPU, from KUSER_SHARED_DATA */
static void print_features(void)
{
    static const struct { DWORD id; const char *name; } f[] =
    {
        { 19, "NEON" }, { 30, "CRYPTO" }, { 31, "CRC32" }, { 34, "LSE" }, { 43, "DP" }, { 44, "JSCVT" },
        { 45, "LRCPC" }, { 62, "LSE2" }
    };
    DWORD64 (WINAPI *xstate)(void) = (void *)GetProcAddress( GetModuleHandleA( "kernel32.dll" ), "GetEnabledXStateFeatures" );
    unsigned i;

    printf( "[features]" );
    for (i = 0; i < ARRAYSIZE(f); i++) printf( " %s %d", f[i].name, IsProcessorFeaturePresent( f[i].id ) );
    printf( "\n[features] GetEnabledXStateFeatures %llx (7: with AVX)\n", xstate ? (unsigned long long)xstate() : 0 );
}

int main( int argc, char **argv )
{
    static const int pairs[][2] =
    {
        { P_LDAXR, P_LDADDAL }, { P_LDAXR, P_CASAL }, { P_BOX, P_LDADDAL }, { P_BOX, P_CASAL },
        { P_LDADDAL, P_CASAL }, { P_LDAXR, P_CASP }, { P_LDAXR, P_LDXP },
        { P_LDADDAL, P_CASP }, { P_LDADDAL, P_LDXP }, { P_CASAL, P_CASP }, { P_CASAL, P_LDXP }, { P_CASP, P_LDXP },
    };
    const char *mode = argc > 1 ? argv[1] : "all", *env;
    int all = !strcmp( mode, "all" ), i, si;
    SYSTEM_INFO si_info;
    DWORD t0 = GetTickCount();

    if ((env = getenv( "PROBE_ITERS" ))) iters = atoi( env );
    if ((env = getenv( "PROBE_THREADS" ))) nthreads = min( 16, max( 2, atoi( env ) ) );
    if ((env = getenv( "PROBE_REPEAT" ))) repeat = max( 1, atoi( env ) );
    setvbuf( stdout, NULL, _IONBF, 0 );
    arena = VirtualAlloc( NULL, 0x10000, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE );
    AddVectoredExceptionHandler( 1, fault_handler );
    GetSystemInfo( &si_info );
    print_features();
    if (argc > 1 && !strcmp( argv[1], "features" )) return 0;
    printf( "[probe] %lu cpus, %d threads, %d operations per thread, %d run(s) per cell; LSE %d LSE2 %d LRCPC %d\n",
            si_info.dwNumberOfProcessors, nthreads, iters, repeat,
            IsProcessorFeaturePresent( 34 ), IsProcessorFeaturePresent( 62 ), IsProcessorFeaturePresent( 45 ) );

    if (all || !strcmp( mode, "fault" )) fault_rows();
    if (all || !strcmp( mode, "single" ))
    {
        header( "SINGLE: all threads use one primitive (n = lost increments)" );
        for (i = 0; i < P_COUNT; i++) for (si = 0; si < 3; si++) count_row( prims[i].name, &prims[i], &prims[i], si );
        for (si = 0; si < 3; si++) swp_row( si );
    }
    if (all || !strcmp( mode, "mixed" ))
    {
        header( "MIXED: half of the threads use one primitive, half the other (n = lost increments)" );
        for (i = 0; i < (int)ARRAYSIZE(pairs); i++) for (si = 0; si < 3; si++)
        {
            char name[64];
            sprintf( name, "%s + %s", prims[pairs[i][0]].name, prims[pairs[i][1]].name );
            count_row( name, &prims[pairs[i][0]], &prims[pairs[i][1]], si );
        }
    }
    if (all || !strcmp( mode, "neighbour" ))
    {
        header( "NEIGHBOUR: plain byte stores next to the operand, same granule (n = lost increments + lost bytes)" );
        for (i = 0; i < P_COUNT; i++) if (i != P_LDXR && i != P_LDADD && i != P_CAS && i != P_FIRST)
            for (si = 0; si < 3; si++) neighbour_row( &prims[i], si );
    }
    if (all || !strcmp( mode, "tear" ))
    {
        header( "TEAR: plain stores against loads" );
        for (si = 0; si < 3; si++) tear_row( si, 0 );
        for (si = 0; si < 3; si++) tear_row( si, 1 );
    }
    printf( "\n[probe] done in %lu ms\n", GetTickCount() - t0 );
    return 0;
}
