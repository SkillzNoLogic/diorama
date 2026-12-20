/* Copy of vendor/wine include/wine/winios_host.h (branch winios/apps).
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

#define WINIOS_HOST_HOOKS_VERSION 4
#define WINIOS_HOST_HOOKS_V1_SIZE offsetof( struct winios_host_hooks, exec_address_limit )
#define WINIOS_HOST_HOOKS_V2_SIZE offsetof( struct winios_host_hooks, signed_image_find )
#define WINIOS_HOST_HOOKS_V3_SIZE offsetof( struct winios_host_hooks, process_terminated )

/* jit_alloc results */
#define WINIOS_JIT_OK          0  /* *rx and *rw are set */
#define WINIOS_JIT_NO_MEMORY   1  /* code cache exhausted (or the request is too big) */
#define WINIOS_JIT_UNAVAILABLE 2  /* no JIT: no debugger, never initialized, or detached */

/* log levels */
#define WINIOS_LOG_ERROR 0
#define WINIOS_LOG_WARN  1
#define WINIOS_LOG_INFO  2
#define WINIOS_LOG_TRACE 3

/* ---- signed code (version 3) ----
 *
 * Pages of a signed Mach-O in the app bundle can be vm_remap()ed to any address
 * and execute with no debugger. The app ships the executable sections of Wine's
 * PE modules that way (scripts/make-signed-dll-code.py, App/Runtime/wi_signed.c).
 * When ntdll maps a native PE image it asks the app, with signed_image_find, if
 * it has the code of exactly that file; if so it places the image, and
 * signed_image_map then puts the signed pages over the fresh view. Those pages
 * are final: ntdll neither reads the file into them nor applies relocations or
 * ARM64X fixups to them, and it never primes them. Docs: docs/m3/signed-dlls.md.
 */

#ifndef WINIOS_SIGNED_IMAGE_DEFINED
#define WINIOS_SIGNED_IMAGE_DEFINED

#define WINIOS_SIGNED_MAX_RANGES 8

/* winios_signed_image.view (in) */
#define WINIOS_SIGNED_VIEW_NATIVE 0x0001  /* mapped as the file is (ARM64 process) */
#define WINIOS_SIGNED_VIEW_EC     0x0002  /* ARM64X fixups get applied (x86-64 / ARM64EC process) */

/* winios_signed_image.flags (out) */
#define WINIOS_SIGNED_ALL_CODE    0x0001  /* the ranges cover every executable host page of the image:
                                           * nothing needs priming, so the image may be placed above
                                           * exec_address_limit */

/* winios_signed_range.flags (out) */
#define WINIOS_SIGNED_RANGE_NO_NATIVE 0x0001  /* holds x86-64 code only (export and syscall thunks):
                                               * it is read by the emulator, never executed by the CPU */

struct winios_signed_range
{
    size_t       rva;    /* offset in the image; a multiple of the host page size */
    size_t       size;   /* a multiple of the host page size */
    unsigned int flags;  /* WINIOS_SIGNED_RANGE_* */
};

struct winios_signed_image
{
    /* in, set by ntdll before signed_image_find */
    const char  *name;   /* file name without the path, lower case, UTF-8 (for logs; a prefix copy
                          * may be named differently from the bundle file) */
    int          fd;     /* the PE file. The hook may fstat() and pread() it, nothing else */
    unsigned int view;   /* WINIOS_SIGNED_VIEW_NATIVE or WINIOS_SIGNED_VIEW_EC */

    /* out, set by signed_image_find; ntdll passes the struct unchanged to signed_image_map */
    void        *cookie; /* the host's own reference */
    void        *base;   /* the only address the code is valid at, or NULL if it is valid anywhere */
    unsigned int flags;  /* WINIOS_SIGNED_* */
    unsigned int count;  /* number of ranges, at most WINIOS_SIGNED_MAX_RANGES */
    struct winios_signed_range ranges[WINIOS_SIGNED_MAX_RANGES];  /* sorted, not overlapping */
};

#endif /* WINIOS_SIGNED_IMAGE_DEFINED */

struct winios_host_hooks
{
    /* sizeof(struct winios_host_hooks) as compiled by the app, and
     * WINIOS_HOST_HOOKS_VERSION. ntdll copies the table; the app may free it.
     * Version 1, 2 and 3 tables (sizes WINIOS_HOST_HOOKS_V1_SIZE / _V2_SIZE /
     * _V3_SIZE) are still accepted. */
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

    /* ---- version 3 (both NULL, or both set) ---- */

    /* Does the app have signed code for the PE file image->fd, for image->view?
     * The file must be identified by its contents (the app compares a hash of the
     * whole file with the one recorded when the code was packed), never by name.
     * Returns nonzero and fills the out fields if so. Nothing is mapped yet. Only
     * host pages that hold nothing but non-writable executable sections may be
     * offered, and their contents must be exactly what ntdll would produce for
     * that view at image->base (at any base if base is NULL). */
    int (*signed_image_find)( struct winios_signed_image *image );

    /* Map the signed pages of image (as returned by signed_image_find) at
     * base + ranges[i].rva, replacing what is mapped there (the view is fresh:
     * anonymous, untouched), r-x. base is image->base if that is set. Returns
     * nonzero on success. On failure the ranges may be partly replaced or
     * unmapped; ntdll remaps them and falls back to priming. ntdll unmaps the
     * pages itself (munmap) when the image is unloaded; no hook is called. */
    int (*signed_image_map)( const struct winios_signed_image *image, void *base );

    /* ---- version 4 (optional, may be NULL) ---- */

    /* The Windows process was ended abnormally (unhandled exception,
     * TerminateProcess) with this NTSTATUS. Called on the thread that is about
     * to end the app, after the reason was written to stderr. The app may keep
     * that thread here for good to stay up and tell the user; if the hook
     * returns, ntdll calls _exit(). (A normal end goes through exit() and the
     * app's own exit handlers instead.) */
    void (*process_terminated)( unsigned int status );
};

/* Exported by ntdll.so. Call once, after dlopen("ntdll.so") and before
 * __wine_main(). Returns 0 on success, -1 if the table is invalid (size too
 * small for its version, unknown version, a required hook missing, only one of
 * the two signed_image hooks set), -2 if Wine has already started (too late;
 * the table is ignored). */
typedef int (*winios_set_host_hooks_fn)( const struct winios_host_hooks *hooks );
int __wine_winios_set_host_hooks( const struct winios_host_hooks *hooks );

#ifdef __cplusplus
}
#endif

#endif /* __WINE_WINE_WINIOS_HOST_H */
