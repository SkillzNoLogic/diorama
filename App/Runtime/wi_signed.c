// Signed code for Wine's PE modules: ntdll's signed_image_find / signed_image_map host
// hooks. See wi_signed.h and docs/m3/signed-dlls.md.
#include "wi_signed.h"
#include "wi_lock.h"

#include <CommonCrypto/CommonDigest.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <mach/mach.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#ifdef WI_SIGNED_STANDALONE   // host test: no app around
static void wi_wine_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}
#else
#include "wi_wine.h"
#endif

// ---- index file (written by scripts/make-signed-dll-code.py; little endian) ---------------
#define INDEX_MAGIC   "WIDLLCOD"
#define INDEX_VERSION 1
#define INDEX_REL     "wine/lib/wine/aarch64-unix"
#define INDEX_NAME    "winedllcode.idx"

struct index_header {
    char     magic[8];
    uint32_t version;
    uint32_t header_size;
    uint32_t page_size;      // 16384
    uint32_t fill_size;      // size of a fill block in the dylibs' code
    uint32_t dylib_count, dylib_size;
    uint32_t entry_count, entry_size;
    uint32_t range_count, range_size;
    uint32_t strings_size;
    uint32_t reserved[3];
};

struct index_dylib {
    char     file[64];
    uint8_t  build_id[16];   // also in the dylib, as wi_signed_build_id
    uint64_t code_size;
    uint64_t reserved;
};

#define ENTRY_VIEW_NATIVE 0x1
#define ENTRY_VIEW_EC     0x2
#define ENTRY_ALL_CODE    0x4

struct index_entry {         // sorted by file_size, then sha256
    uint8_t  sha256[32];     // of the whole PE file
    uint64_t file_size;
    uint64_t base;           // the only base the pages are valid at; 0: any
    uint32_t image_size;
    uint32_t flags;          // ENTRY_*
    uint32_t dylib;
    uint32_t first_range, range_count;
    uint32_t name;           // offset in the string table
};

struct index_range {
    uint32_t rva;            // host page aligned
    uint32_t data_size;      // bytes at `offset` of the dylib's code
    uint32_t map_size;       // bytes to cover; the rest repeats the fill block at fill_offset
    uint32_t flags;          // WINIOS_SIGNED_RANGE_*
    uint64_t offset;
    uint64_t fill_offset;
};

_Static_assert(sizeof(struct index_header) == 64, "index header");
_Static_assert(sizeof(struct index_dylib) == 96, "index dylib");
_Static_assert(sizeof(struct index_entry) == 72, "index entry");
_Static_assert(sizeof(struct index_range) == 32, "index range");

// ---- state ---------------------------------------------------------------------------------
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static sigset_t g_lock_mask;            // of the thread that holds it

// Threads of every Windows process come here, and Wine ends threads with signals (wi_lock.h).
static void lock_state(void) {
    sigset_t old = wi_block_signals();
    pthread_mutex_lock(&g_lock);
    g_lock_mask = old;
}

static void unlock_state(void) {
    sigset_t old = g_lock_mask;
    pthread_mutex_unlock(&g_lock);
    wi_restore_signals(old);
}
static const struct index_header *g_index;
static const struct index_dylib *g_dylibs;
static const struct index_entry *g_entries;
static const struct index_range *g_ranges;
static const char *g_strings;
static char g_dir[1024];
static const uint8_t **g_code;       // per dylib: start of its code, NULL until loaded
static bool g_copy, g_verbose;
static wi_signed_stats g_stats;
static _Thread_local char g_error[256];

// Files hashed recently (an image can be mapped more than once).
#define HASH_CACHE 16
static struct { dev_t dev; ino_t ino; off_t size; struct timespec mtime; uint8_t sha256[32]; } g_cache[HASH_CACHE];
static unsigned g_cache_next;

static void set_error(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void set_error(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_error, sizeof g_error, fmt, ap);
    va_end(ap);
    wi_wine_log("signed: %s", g_error);
}

const char *wi_signed_error(void) { return g_error; }

static double now(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (double)tv.tv_sec + tv.tv_usec / 1e6;
}

static bool env_on(const char *name) {
    const char *v = getenv(name);
    return v && *v && strcmp(v, "0");
}

// ---- code dylibs -----------------------------------------------------------------------------
static const uint8_t *load_dylib(unsigned n) {
    if (g_code[n]) return g_code[n];
    const struct index_dylib *d = &g_dylibs[n];
    char path[1200];
    snprintf(path, sizeof path, "%s/%.64s", g_dir, d->file);
    void *h = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!h) { set_error("dlopen %s: %s", path, dlerror()); return NULL; }
    const uint8_t *code = dlsym(h, "wi_signed_code");
    const uint8_t *id = dlsym(h, "wi_signed_build_id");
    const uint64_t *size = dlsym(h, "wi_signed_code_size");
    if (!code || !id || !size) { set_error("%s is not a code dylib", path); return NULL; }
    if (memcmp(id, d->build_id, sizeof d->build_id) || *size != d->code_size) {
        set_error("%s doesn't belong to this index (rebuild both with make-signed-dll-code.py)", path);
        return NULL;
    }
    if ((uintptr_t)code & (g_index->page_size - 1)) { set_error("%s: code is not page aligned", path); return NULL; }
    g_code[n] = code;
    g_stats.dylibs_loaded++;
    return code;
}

// Images whose code is only valid at one base (index_entry.base) need that address range
// to be free when ntdll maps them. Hold it from init on, so that no malloc zone, thread
// stack or other mapping settles there first, and let go when ntdll asks for the image.
static uint8_t *g_slot_state;   // per entry: 1 = reserved by us
static void reserve_slots(void) {
    unsigned held = 0, busy = 0;
    g_slot_state = calloc(g_index->entry_count ? g_index->entry_count : 1, 1);
    for (uint32_t i = 0; g_slot_state && i < g_index->entry_count; i++) {
        const struct index_entry *e = &g_entries[i];
        if (!e->base) continue;
        size_t size = (e->image_size + g_index->page_size - 1) & ~(size_t)(g_index->page_size - 1);
        void *want = (void *)(uintptr_t)e->base;
        void *p = mmap(want, size, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0);
        if (p == want) { g_slot_state[i] = 1; held++; continue; }
        if (p != MAP_FAILED) munmap(p, size);
        // another view of the same file may hold the same slot already
        bool ours = false;
        for (uint32_t j = 0; j < i; j++) ours |= g_slot_state[j] && g_entries[j].base == e->base;
        if (!ours) {
            busy++;
            wi_wine_log("signed: the base %p of %s is taken; its code will be primed instead", want, g_strings + e->name);
        }
    }
    if (held || busy) wi_wine_log("signed: %u fixed-base image(s): address ranges held, %u already taken", held + busy, busy);
}

static void release_slot(const struct index_entry *e) {
    for (uint32_t i = 0; g_slot_state && i < g_index->entry_count; i++) {
        if (!g_slot_state[i] || g_entries[i].base != e->base) continue;
        size_t size = (g_entries[i].image_size + g_index->page_size - 1) & ~(size_t)(g_index->page_size - 1);
        munmap((void *)(uintptr_t)g_entries[i].base, size);
        g_slot_state[i] = 0;
    }
}

int wi_signed_init(const char *dir) {
    lock_state();
    int ret = -1;
    if (g_index) { ret = (int)g_index->entry_count; goto done; }
    const char *off = getenv("WINIOS_SIGNED");
    if (off && !strcmp(off, "0")) {
        wi_wine_log("signed: disabled (WINIOS_SIGNED=0)");
        ret = 0;
        goto done;
    }
    g_copy = env_on("WINIOS_SIGNED_COPY");
    g_verbose = env_on("WINIOS_SIGNED_LOG");

    if (dir) {
        strlcpy(g_dir, dir, sizeof g_dir);
    } else {
        char exe[1024];
        uint32_t sz = sizeof exe;
        if (_NSGetExecutablePath(exe, &sz) != 0) exe[0] = 0;
        char *slash = strrchr(exe, '/');
        if (slash) *slash = 0;
        snprintf(g_dir, sizeof g_dir, "%s/%s", exe, INDEX_REL);
    }
    char path[1200];
    snprintf(path, sizeof path, "%s/%s", g_dir, INDEX_NAME);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        wi_wine_log("signed: no %s (%s); native PE images are primed by the debugger", path, strerror(errno));
        ret = 0;
        goto done;
    }
    struct stat st;
    void *map = MAP_FAILED;
    if (!fstat(fd, &st) && st.st_size >= (off_t)sizeof(struct index_header))
        map = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (map == MAP_FAILED) { set_error("can't read %s", path); goto done; }

    const struct index_header *h = map;
    uint64_t need = h->header_size + (uint64_t)h->dylib_count * h->dylib_size +
                    (uint64_t)h->entry_count * h->entry_size + (uint64_t)h->range_count * h->range_size +
                    h->strings_size;
    if (memcmp(h->magic, INDEX_MAGIC, 8) || h->version != INDEX_VERSION ||
        h->header_size != sizeof(struct index_header) || h->dylib_size != sizeof(struct index_dylib) ||
        h->entry_size != sizeof(struct index_entry) || h->range_size != sizeof(struct index_range) ||
        need != (uint64_t)st.st_size || !h->strings_size || !h->fill_size ||
        h->page_size != (uint32_t)getpagesize() || (h->fill_size & (h->page_size - 1))) {
        set_error("%s is not a version %d index for %d byte pages", path, INDEX_VERSION, getpagesize());
        munmap(map, (size_t)st.st_size);
        goto done;
    }
    const struct index_dylib *dylibs = (const void *)((const char *)map + h->header_size);
    const struct index_entry *entries = (const void *)(dylibs + h->dylib_count);
    const struct index_range *ranges = (const void *)(entries + h->entry_count);
    const char *strings = (const char *)(ranges + h->range_count);
    bool ok = strings[h->strings_size - 1] == 0;
    for (uint32_t i = 0; ok && i < h->entry_count; i++) {
        const struct index_entry *e = &entries[i];
        ok = e->dylib < h->dylib_count && e->range_count && e->range_count <= WINIOS_SIGNED_MAX_RANGES &&
             e->first_range <= h->range_count && e->range_count <= h->range_count - e->first_range &&
             e->name < h->strings_size && !(e->base & 0xffff) &&
             (!i || entries[i - 1].file_size <= e->file_size);
        uint64_t end = 0, code_size = ok ? dylibs[e->dylib].code_size : 0;
        for (uint32_t j = 0; ok && j < e->range_count; j++) {
            const struct index_range *r = &ranges[e->first_range + j];
            ok = r->map_size && r->data_size <= r->map_size && r->rva >= end &&
                 !((r->rva | r->data_size | r->map_size | r->offset | r->fill_offset) & (h->page_size - 1)) &&
                 r->offset <= code_size && r->data_size <= code_size - r->offset &&
                 r->fill_offset <= code_size && h->fill_size <= code_size - r->fill_offset &&
                 (uint64_t)r->rva + r->map_size <= e->image_size + (uint64_t)h->page_size;
            end = (uint64_t)r->rva + r->map_size;
        }
    }
    if (!ok) {
        set_error("%s is corrupt", path);
        munmap(map, (size_t)st.st_size);
        goto done;
    }
    g_code = calloc(h->dylib_count ? h->dylib_count : 1, sizeof *g_code);
    g_dylibs = dylibs;
    g_entries = entries;
    g_ranges = ranges;
    g_strings = strings;
    g_index = h;
    g_stats.images = h->entry_count;
    g_stats.dylibs = h->dylib_count;

    reserve_slots();

    uint64_t total = 0;
    for (uint32_t i = 0; i < h->dylib_count; i++) total += dylibs[i].code_size;
    ret = (int)h->entry_count;
    if (!env_on("WINIOS_SIGNED_LAZY")) {
        double t0 = now();
        for (uint32_t i = 0; i < h->dylib_count; i++)
            if (!load_dylib(i)) { ret = -1; break; }
        if (ret < 0) {   // a code dylib is missing or stale: use none of it
            g_index = NULL;
            g_stats.images = 0;
            goto done;
        }
        wi_wine_log("signed: %u images, %llu KB of code in %u dylib(s) loaded in %.1f ms from %s", h->entry_count,
                    (unsigned long long)(total >> 10), h->dylib_count, (now() - t0) * 1e3, g_dir);
    } else {
        wi_wine_log("signed: %u images, %llu KB of code in %u dylib(s) (lazy) in %s", h->entry_count,
                    (unsigned long long)(total >> 10), h->dylib_count, g_dir);
    }
done:
    unlock_state();
    return ret;
}

// ---- lookup -----------------------------------------------------------------------------------
static bool hash_file(int fd, const struct stat *st, uint8_t sha256[32]) {
    for (unsigned i = 0; i < HASH_CACHE; i++) {
        if (g_cache[i].ino == st->st_ino && g_cache[i].dev == st->st_dev && g_cache[i].size == st->st_size &&
            g_cache[i].mtime.tv_sec == st->st_mtimespec.tv_sec && g_cache[i].mtime.tv_nsec == st->st_mtimespec.tv_nsec) {
            memcpy(sha256, g_cache[i].sha256, 32);
            return true;
        }
    }
    double t0 = now();
    const size_t chunk = 1u << 20;
    uint8_t *buf = malloc(chunk);
    if (!buf) return false;
    CC_SHA256_CTX ctx;
    CC_SHA256_Init(&ctx);
    off_t pos = 0;
    while (pos < st->st_size) {
        ssize_t n = pread(fd, buf, chunk, pos);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { free(buf); return false; }
        CC_SHA256_Update(&ctx, buf, (CC_LONG)n);
        pos += n;
    }
    CC_SHA256_Final(sha256, &ctx);
    free(buf);
    g_stats.hashed++;
    g_stats.hashed_bytes += (size_t)st->st_size;
    g_stats.hash_seconds += now() - t0;

    unsigned slot = g_cache_next++ % HASH_CACHE;
    g_cache[slot].dev = st->st_dev;
    g_cache[slot].ino = st->st_ino;
    g_cache[slot].size = st->st_size;
    g_cache[slot].mtime = st->st_mtimespec;
    memcpy(g_cache[slot].sha256, sha256, 32);
    return true;
}

int wi_signed_find(struct winios_signed_image *image) {
    if (!g_index || !image) return 0;
    const char *name = image->name ? image->name : "?";
    struct stat st;
    if (fstat(image->fd, &st) || !S_ISREG(st.st_mode)) return 0;

    lock_state();
    int ret = 0;
    g_stats.lookups++;
    // first entry with this file size; most files that aren't ours end here, unhashed
    uint32_t lo = 0, hi = g_index->entry_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (g_entries[mid].file_size < (uint64_t)st.st_size) lo = mid + 1;
        else hi = mid;
    }
    if (lo == g_index->entry_count || g_entries[lo].file_size != (uint64_t)st.st_size) {
        if (g_verbose) wi_wine_log("signed: %s (%lld bytes): not in the index", name, (long long)st.st_size);
        goto done;
    }
    uint8_t sha256[32];
    if (!hash_file(image->fd, &st, sha256)) {
        set_error("%s: can't read the file to hash it: %s", name, strerror(errno));
        goto done;
    }
    const struct index_entry *e = NULL;
    bool same_file = false;
    unsigned want = image->view == WINIOS_SIGNED_VIEW_EC ? ENTRY_VIEW_EC : ENTRY_VIEW_NATIVE;
    for (uint32_t i = lo; i < g_index->entry_count && g_entries[i].file_size == (uint64_t)st.st_size; i++) {
        if (memcmp(g_entries[i].sha256, sha256, 32)) continue;
        same_file = true;
        if (g_entries[i].flags & want) { e = &g_entries[i]; break; }
    }
    if (!e) {
        if (g_verbose) wi_wine_log(same_file ? "signed: %s: no signed code for view %u" : "signed: %s: not in the index (view %u)", name, image->view);
        goto done;
    }
    if (e->base) release_slot(e);
    image->cookie = (void *)e;
    image->base = (void *)(uintptr_t)e->base;
    image->flags = (e->flags & ENTRY_ALL_CODE) ? WINIOS_SIGNED_ALL_CODE : 0;
    image->count = e->range_count;
    for (uint32_t i = 0; i < e->range_count; i++) {
        const struct index_range *r = &g_ranges[e->first_range + i];
        image->ranges[i].rva = r->rva;
        image->ranges[i].size = r->map_size;
        image->ranges[i].flags = r->flags;
    }
    g_stats.found++;
    if (g_verbose) wi_wine_log("signed: %s = %s, %u range(s), base %p", name, g_strings + e->name, e->range_count, image->base);
    ret = 1;
done:
    unlock_state();
    return ret;
}

// ---- mapping ----------------------------------------------------------------------------------
// Map `size` bytes of signed pages at `src` over the pages at `dst`.
static bool remap(void *dst, const uint8_t *src, size_t size, const char *name) {
    vm_address_t at = (vm_address_t)dst;
    vm_prot_t cur = 0, max = 0;
    kern_return_t kr = vm_remap(mach_task_self(), &at, size, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE,
                                mach_task_self(), (vm_address_t)src, g_copy, &cur, &max, VM_INHERIT_NONE);
    if (kr != KERN_SUCCESS) {
        set_error("%s: vm_remap(%p, 0x%zx) from %p failed: %s", name, dst, size, (const void *)src, mach_error_string(kr));
        return false;
    }
    if (at != (vm_address_t)dst || (cur & (VM_PROT_READ | VM_PROT_EXECUTE)) != (VM_PROT_READ | VM_PROT_EXECUTE)) {
        set_error("%s: vm_remap(%p, 0x%zx) gave %p with protection %d/%d, not r-x", name, dst, size, (void *)at, cur, max);
        return false;
    }
    return true;
}

int wi_signed_map(const struct winios_signed_image *image, void *base) {
    if (!g_index || !image || !image->cookie) return 0;
    const struct index_entry *e = image->cookie;
    if (e < g_entries || e >= g_entries + g_index->entry_count) { set_error("map: bad cookie"); return 0; }
    const char *name = g_strings + e->name;
    if (e->base && (uintptr_t)base != e->base) {
        set_error("%s: signed code is for base 0x%llx, not %p", name, (unsigned long long)e->base, base);
        return 0;
    }
    if ((uintptr_t)base & (g_index->page_size - 1)) { set_error("%s: base %p is not page aligned", name, base); return 0; }

    lock_state();
    double t0 = now();
    int ret = 0;
    size_t total = 0;
    const uint8_t *code = load_dylib(e->dylib);
    if (!code) goto done;
    for (uint32_t i = 0; i < e->range_count; i++) {
        const struct index_range *r = &g_ranges[e->first_range + i];
        uint8_t *dst = (uint8_t *)base + r->rva;
        if (r->data_size && !remap(dst, code + r->offset, r->data_size, name)) goto done;
        // the tail is padding (one repeated byte): map the dylib's fill block over and over
        for (size_t pos = r->data_size; pos < r->map_size; ) {
            size_t n = r->map_size - pos < g_index->fill_size ? r->map_size - pos : g_index->fill_size;
            if (!remap(dst + pos, code + r->fill_offset, n, name)) goto done;
            pos += n;
        }
        total += r->map_size;
    }
    g_stats.mapped++;
    g_stats.mapped_bytes += total;
    ret = 1;
done:
    if (!ret) g_stats.failed++;
    g_stats.map_seconds += now() - t0;
    unlock_state();
    return ret;
}

wi_signed_stats wi_signed_get_stats(void) {
    lock_state();
    wi_signed_stats s = g_stats;
    unlock_state();
    return s;
}
