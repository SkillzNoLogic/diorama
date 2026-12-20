/* Copy of vendor/wine include/wine/winios_host.h (branch winios/m2-integrate, 75aaa77).
 * Keep in sync: scripts/stage-wine-runtime.sh copies the current one to build/wine-runtime/include. */
/*
 * WiniOS: services the iOS app provides to ntdll's Unix side (ntdll.so).
 *
 * Copyright 2026 WiniOS project
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 */

/*
 * On iOS the app cannot make its own pages executable. A page can run code only
 * if it was never touched, was made r-x, and was then written once by an attached
 * debugger ("primed"); code is then written through a separate RW alias. ntdll
 * cannot do this itself (it needs the debugger protocol), so the app hands ntdll
 * a table of functions before it calls __wine_main(). The app implements them on
 * top of wi_jit (App/Runtime/wi_jit.h).
 *
 * This header is plain C with no Wine dependencies so the app can include it.
 * Full contract: docs/m2/ntdll-host-hooks.md.
 *
 * Calling rules for every hook:
 *  - ntdll may call any hook from any thread that runs Wine code, while it holds
 *    its virtual memory lock and with async signals blocked. A hook must be
 *    thread safe, must not call back into ntdll / Wine, and must not raise
 *    signals other than the debugger protocol's brk. It may block (priming).
 *  - Addresses and lengths ntdll passes are multiples of the host page size
 *    (16 KB), except jit_flush, which takes any range.
 */

#ifndef __WINE_WINE_WINIOS_HOST_H
#define __WINE_WINE_WINIOS_HOST_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WINIOS_HOST_HOOKS_VERSION 2
#define WINIOS_HOST_HOOKS_V1_SIZE offsetof( struct winios_host_hooks, exec_address_limit )

/* jit_alloc results */
#define WINIOS_JIT_OK          0  /* *rx and *rw are set */
#define WINIOS_JIT_NO_MEMORY   1  /* code cache exhausted (or the request is too big) */
#define WINIOS_JIT_UNAVAILABLE 2  /* no JIT: no debugger, never initialized, or detached */

/* log levels */
#define WINIOS_LOG_ERROR 0
#define WINIOS_LOG_WARN  1
#define WINIOS_LOG_INFO  2
#define WINIOS_LOG_TRACE 3

struct winios_host_hooks
{
    /* sizeof(struct winios_host_hooks) as compiled by the app, and
     * WINIOS_HOST_HOOKS_VERSION. ntdll copies the table; the app may free it.
     * Version 1 tables (size WINIOS_HOST_HOOKS_V1_SIZE) are still accepted. */
    unsigned int size;
    unsigned int version;

    /* ---- required ---- */

    /* Make [addr, addr+len) executable at exactly that address and return an RW
     * alias of its first byte (wi_jit_make_executable_at). The range is mapped
     * (PROT_NONE, r-- or rw-) and host-page aligned. Existing contents MUST be
     * preserved (pages already touched are moved aside and copied back through
     * the alias; untouched pages are simply primed). On return the range is r-x.
     * Returns NULL on failure (no debugger, detached, address beyond
     * exec_address_limit, ...). ntdll writes through the alias and calls
     * jit_flush(addr, len). It keeps the alias for as long as the pages stay
     * primed (stores to writable 4 KB pages sharing a host page with code are
     * emulated through it), and calls jit_release_alias(addr) right before it
     * unmaps the r-x pages. It may then call this again for an overlapping
     * range. */
    void *(*jit_make_executable_at)( void *addr, size_t len );

    /* Drop the RW alias made by jit_make_executable_at(addr, ...) (same addr);
     * ntdll unmaps the r-x pages itself afterwards (wi_jit_release_alias).
     * Returns nonzero on success. */
    int (*jit_release_alias)( void *addr );

    /* Make code written through an RW alias visible to instruction fetch at the
     * r-x address range [rx, rx+len) (wi_jit_flush / sys_icache_invalidate). */
    void (*jit_flush)( void *rx, size_t len );

    /* ---- optional (NULL = default given) ---- */

    /* Nonzero if jit_make_executable_at can succeed right now (debugger attached
     * and not detached). NULL: assume yes. ntdll uses it to fail requests early
     * with STATUS_DYNAMIC_CODE_BLOCKED instead of half-applying them. */
    int (*jit_available)( void );

    /* Allocate from the pre-primed code cache (wi_jit_alloc): size is a multiple
     * of the host page size, align is the host page size. On WINIOS_JIT_OK set
     * *rx (executable, never writable) and *rw (writable alias of the same pages).
     * rw - rx must be the same for every allocation in the process, and
     * rx + size must be <= 64 GB. Contents need not be zero (ntdll clears them).
     * NULL: __wine_winios_jit_alloc() returns STATUS_DYNAMIC_CODE_BLOCKED. */
    int (*jit_alloc)( size_t size, size_t align, void **rx, void **rw );

    /* Free a block from jit_alloc; gets exactly the rx, rw and size of that
     * allocation (wi_jit_free). Required if jit_alloc is set. */
    void (*jit_free)( void *rx, void *rw, size_t size );

    /* Host MMU page size (16384 on iOS). NULL: sysconf(_SC_PAGESIZE). ntdll checks
     * that both agree and logs an error if not. */
    size_t (*host_page_size)( void );

    /* Log one line (no trailing newline) from ntdll's WiniOS code: priming
     * failures, KUSER_SHARED_DATA placement, JIT pool events. NULL: stderr.
     * Wine's own debug channels (WINEDEBUG) still go to stderr. */
    void (*log)( int level, const char *message );

    /* Last error text of the calling thread's failed jit_* call, for logs
     * (wi_jit_error). NULL: no detail. */
    const char *(*jit_error)( void );

    /* ---- version 2 ---- */

    /* Exclusive upper bound of the addresses jit_make_executable_at can prime.
     * ntdll places native images and native executable memory below it, and
     * keeps other memory (x86-64 images, heaps, stacks) above it when the
     * address space allows, so the primeable range isn't used up by data.
     * 0: 0x10_0000_0000 (64 GB; StikDebug's universal.js encodes addresses with
     * 36 bits). (size_t)-1: no limit (e.g. WiniOS's own lldb server). */
    size_t exec_address_limit;
};

/* Exported by ntdll.so. Call once, after dlopen("ntdll.so") and before
 * __wine_main(). Returns 0 on success, -1 if the table is invalid (size too
 * small, version mismatch, a required hook missing), -2 if Wine has already
 * started (too late; the table is ignored). */
typedef int (*winios_set_host_hooks_fn)( const struct winios_host_hooks *hooks );
int __wine_winios_set_host_hooks( const struct winios_host_hooks *hooks );

#ifdef __cplusplus
}
#endif

#endif /* __WINE_WINE_WINIOS_HOST_H */
