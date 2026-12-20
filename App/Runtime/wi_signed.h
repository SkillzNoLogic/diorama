#ifndef WINIOS_WI_SIGNED_H
#define WINIOS_WI_SIGNED_H
// Signed code for Wine's PE modules (docs/m3/signed-dlls.md).
//
// On iOS only two kinds of pages execute: pages an attached debugger has primed, and
// pages of a signed Mach-O of the app. scripts/make-signed-dll-code.py packs the
// executable sections of Wine's ARM64 / ARM64X / ARM64EC PE modules (and box64ec.dll)
// into code dylibs:
//
//   WiniOS.app/wine/lib/wine/aarch64-unix/winedllcode-<n>.so   signed pages (__TEXT,__widllcode)
//   WiniOS.app/wine/lib/wine/aarch64-unix/winedllcode.idx      PE file hash -> page ranges
//
// This file implements ntdll's version 3 host hooks on top of them: when ntdll maps a
// native PE image it asks wi_signed_find() whether the app has the code of exactly that
// file (SHA-256 of the whole file; the name plays no role), and wi_signed_map() then
// vm_remap()s the signed pages into the image. Such images need no debugger at all.
//
// Wiring (App/Runtime/wi_wine.c, before __wine_winios_set_host_hooks):
//     wi_signed_init(NULL);
//     hooks.signed_image_find = wi_signed_find;  hooks.signed_image_map = wi_signed_map;
// Both hooks are thread safe, never call into Wine, and may be called with ntdll's
// virtual memory lock held (they read the PE file and call dlopen / vm_remap).
//
// Environment (e.g. -wine-env=WINIOS_SIGNED=0):
//   WINIOS_SIGNED=0        don't use signed code (every image is primed, as before)
//   WINIOS_SIGNED_LAZY=1   dlopen a code dylib when its first image is mapped, not in init
//   WINIOS_SIGNED_COPY=1   vm_remap with copy semantics instead of sharing (diagnostics)
//   WINIOS_SIGNED_LOG=1    log every lookup, also the misses

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// The signed-image part of wine/winios_host.h (hook table version 3), repeated here so
// that this file doesn't depend on which version of that header the app has. Keep in sync.
#ifndef WINIOS_SIGNED_IMAGE_DEFINED
#define WINIOS_SIGNED_IMAGE_DEFINED

#define WINIOS_SIGNED_MAX_RANGES 8

#define WINIOS_SIGNED_VIEW_NATIVE 0x0001
#define WINIOS_SIGNED_VIEW_EC     0x0002

#define WINIOS_SIGNED_ALL_CODE    0x0001

#define WINIOS_SIGNED_RANGE_NO_NATIVE 0x0001

struct winios_signed_range
{
    size_t       rva;
    size_t       size;
    unsigned int flags;
};

struct winios_signed_image
{
    const char  *name;
    int          fd;
    unsigned int view;
    void        *cookie;
    void        *base;
    unsigned int flags;
    unsigned int count;
    struct winios_signed_range ranges[WINIOS_SIGNED_MAX_RANGES];
};

#endif /* WINIOS_SIGNED_IMAGE_DEFINED */

/// Opens the index in `dir` (NULL: wine/lib/wine/aarch64-unix in the app bundle) and,
/// unless WINIOS_SIGNED_LAZY=1, loads the code dylibs. Returns the number of images that
/// have signed code; 0 if there is no index or WINIOS_SIGNED=0 (not an error: the hooks
/// then never find anything); -1 if the index or a dylib is unusable (wi_signed_error()).
int wi_signed_init(const char *dir);

/// Host hooks (struct winios_host_hooks .signed_image_find / .signed_image_map).
int wi_signed_find(struct winios_signed_image *image);
int wi_signed_map(const struct winios_signed_image *image, void *base);

typedef struct {
    unsigned images;          // images in the index
    unsigned dylibs;          // code dylibs in the index
    unsigned dylibs_loaded;
    unsigned lookups;         // wi_signed_find calls
    unsigned hashed;          // lookups that had to hash the file (size matched an image)
    unsigned found;
    unsigned mapped;          // wi_signed_map successes
    unsigned failed;          // wi_signed_map failures
    size_t   mapped_bytes;    // executable bytes mapped from signed pages
    size_t   hashed_bytes;
    double   hash_seconds;
    double   map_seconds;
} wi_signed_stats;

wi_signed_stats wi_signed_get_stats(void);

/// Text of the calling thread's last failure ("" if none).
const char *wi_signed_error(void);

#ifdef __cplusplus
}
#endif
#endif
