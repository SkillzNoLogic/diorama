/* One malloc zone per slot (docs/m5/multiprocess.md). Built into the app bundle by
 * scripts/stage-slots.sh (mpzone.so) and used by the Mac harness (tests/mp0).
 *
 * Every unix library of a slot (ntdll.so, win32u.so, drivers) loads this library instead of
 * /usr/lib/libSystem.B.dylib; it re-exports libSystem and overrides the malloc family, so that
 * everything the slot's unix code allocates comes from the slot's own zone. The zone is created
 * when the slot is loaded and destroyed when the last library of the slot is unloaded: whatever
 * an ended Windows process left allocated on the unix side (startup strings, win32u's per-process
 * state, window surfaces, ...) goes away with its slot.
 * Pointers from other zones (libc's own allocations, e.g. inside fopen) are freed and
 * reallocated in their own zone. Nothing the slot allocates may outlive it: the host copies the
 * argv a parent passes to a child. */
#include <errno.h>
#include <malloc/malloc.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>

static malloc_zone_t *zone;

__attribute__((constructor)) static void zone_init(void)
{
    zone = malloc_create_zone( 0, 0 );
    malloc_set_zone_name( zone, "wine-slot" );
}

/* the host may ask before the slot is unloaded */
size_t mp_slot_zone_in_use(void)
{
    malloc_statistics_t st = { 0 };
    if (zone) malloc_zone_statistics( zone, &st );
    return st.size_in_use;
}

__attribute__((destructor)) static void zone_fini(void)
{
    malloc_zone_t *z = zone;
    zone = NULL;
    if (z) malloc_destroy_zone( z );
}

static malloc_zone_t *cur(void)
{
    return zone ? zone : malloc_default_zone();
}

void *malloc( size_t size )
{
    return malloc_zone_malloc( cur(), size );
}

void *calloc( size_t count, size_t size )
{
    return malloc_zone_calloc( cur(), count, size );
}

void free( void *ptr )
{
    malloc_zone_t *z;
    if (!ptr) return;
    if ((z = malloc_zone_from_ptr( ptr ))) malloc_zone_free( z, ptr );
}

void *realloc( void *ptr, size_t size )
{
    malloc_zone_t *z;
    if (!ptr) return malloc( size );
    if (!(z = malloc_zone_from_ptr( ptr ))) z = cur();
    return malloc_zone_realloc( z, ptr, size );
}

int posix_memalign( void **ret, size_t align, size_t size )
{
    void *p = malloc_zone_memalign( cur(), align, size );
    if (!p) return ENOMEM;
    *ret = p;
    return 0;
}

char *strdup( const char *s )
{
    size_t len = strlen( s ) + 1;
    char *p = malloc( len );
    if (p) memcpy( p, s, len );
    return p;
}

char *strndup( const char *s, size_t n )
{
    size_t len = strnlen( s, n );
    char *p = malloc( len + 1 );
    if (p) { memcpy( p, s, len ); p[len] = 0; }
    return p;
}

int vasprintf( char **ret, const char *fmt, va_list args )
{
    va_list copy;
    int len;

    va_copy( copy, args );
    len = vsnprintf( NULL, 0, fmt, copy );
    va_end( copy );
    if (len < 0 || !(*ret = malloc( len + 1 ))) { *ret = NULL; return -1; }
    return vsnprintf( *ret, len + 1, fmt, args );
}

int asprintf( char **ret, const char *fmt, ... )
{
    va_list args;
    int len;

    va_start( args, fmt );
    len = vasprintf( ret, fmt, args );
    va_end( args );
    return len;
}

/* not overridden: realpath(path, NULL) (2 calls in ntdll) still allocates from libc's zone */
