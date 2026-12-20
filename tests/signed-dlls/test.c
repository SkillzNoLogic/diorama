// Host test (macOS arm64, 16 KB pages) of the signed-DLL path, app side:
//   scripts/make-signed-dll-code.py -> code dylibs + index -> App/Runtime/wi_signed.c
// For every PE file: look it up by content (wi_signed_find), reserve a view at the
// assigned base (or at two arbitrary bases), vm_remap the signed pages into it
// (wi_signed_map), fill in the rest like ntdll would, and compare the whole image with
// what Wine's loader produces for that base and view (ref_loader.c: Wine's own relocation
// and ARM64X fixup code). Then run real functions of ntdll.dll from the remapped pages.
// Run: tests/signed-dlls/run.sh
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "ref.h"
#include "wi_signed.h"

#define PG 0x4000UL

static int failures, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static char *expected;   // winedllcode.txt

// "image <name> " / "skip  <name> " lines of the generator's listing
static int listed(const char *kind, const char *name) {
    char key[160];
    snprintf(key, sizeof key, "\n%s %s ", kind, name);
    const char *p = strstr(expected, key);
    if (!p) { snprintf(key, sizeof key, "\n%s  %s ", kind, name); p = strstr(expected, key); }
    return p != NULL;
}

static void *reserve(size_t size, uintptr_t want) {
    if (want) {   // exact address
        void *p = mmap((void *)want, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (p == (void *)want) return p;
        if (p != MAP_FAILED) munmap(p, size);
        return NULL;
    }
    // anywhere, 64 KB aligned like a PE base
    char *p = mmap(NULL, size + 0x10000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (p == MAP_FAILED) return NULL;
    char *aligned = (char *)(((uintptr_t)p + 0xffff) & ~(uintptr_t)0xffff);
    if (aligned > p) munmap(p, aligned - p);
    munmap(aligned + size, p + size + 0x10000 - (aligned + size));
    return aligned;
}

static int in_ranges(const struct winios_signed_image *img, size_t rva) {
    for (unsigned i = 0; i < img->count; i++)
        if (rva >= img->ranges[i].rva && rva < img->ranges[i].rva + img->ranges[i].size) return 1;
    return 0;
}

static int region_prot(void *addr, vm_prot_t *cur, vm_prot_t *max) {
    mach_vm_address_t a = (mach_vm_address_t)addr;
    mach_vm_size_t size = 0;
    vm_region_basic_info_data_64_t info;
    mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
    mach_port_t obj = MACH_PORT_NULL;
    if (mach_vm_region(mach_task_self(), &a, &size, VM_REGION_BASIC_INFO_64, (vm_region_info_t)&info, &count, &obj)) return -1;
    if (a > (mach_vm_address_t)addr) return -1;
    *cur = info.protection;
    *max = info.max_protection;
    return 0;
}

static struct { unsigned files, images, not_pe, no_code, unsignable, views, mappings; size_t signed_bytes, image_bytes, wanted_bytes; } tot;

// Map one image at `want` (0: anywhere) the way ntdll does with signed code, and compare.
static void *map_and_compare(const char *path, const char *name, int ec_view, struct winios_signed_image *img,
                             uintptr_t want, struct ref_image *ref_out) {
    char err[200];
    struct ref_image probe;
    if (ref_load(path, 0, ec_view, &probe, err, sizeof err)) { CHECK(0, "%s: %s", name, err); return NULL; }
    size_t view_size = (probe.size + PG - 1) & ~(PG - 1);
    ref_free(&probe);

    char *base = reserve(view_size, want);
    CHECK(base != NULL, "%s: can't reserve %#zx bytes at %#lx", name, view_size, (unsigned long)want);
    if (!base) return NULL;

    struct ref_image ref;
    if (ref_load(path, (uintptr_t)base, ec_view, &ref, err, sizeof err)) { CHECK(0, "%s: %s", name, err); munmap(base, view_size); return NULL; }

    int ok = wi_signed_map(img, base);
    CHECK(ok, "%s: wi_signed_map at %p failed: %s", name, (void *)base, wi_signed_error());
    if (!ok) { ref_free(&ref); munmap(base, view_size); return NULL; }
    tot.mappings++;

    // the signed pages: exactly the loader's bytes, r-x
    for (unsigned i = 0; i < img->count; i++) {
        const struct winios_signed_range *r = &img->ranges[i];
        int same = !memcmp(base + r->rva, ref.buf + r->rva, r->size);
        if (!same) {
            size_t off = 0;
            while (base[r->rva + off] == (char)ref.buf[r->rva + off]) off++;
            CHECK(0, "%s (%s view, base %p): signed page differs from the loader's image at rva %#zx: %02x != %02x",
                  name, ec_view ? "ec" : "native", (void *)base, r->rva + off, (unsigned char)base[r->rva + off], ref.buf[r->rva + off]);
        } else checks++;
        vm_prot_t cur = 0, max = 0;
        CHECK(!region_prot(base + r->rva, &cur, &max) && (cur & (VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXECUTE)) == (VM_PROT_READ | VM_PROT_EXECUTE),
              "%s: range %#zx is not r-x (cur %d max %d)", name, r->rva, cur, max);
        tot.signed_bytes += r->size;
    }
    // everything else is still the untouched reservation; fill it in from the reference
    // (ntdll maps or reads the file there) and compare the complete image
    size_t rest_zero = 1;
    for (size_t rva = 0; rva < view_size; rva += PG) {
        if (in_ranges(img, rva)) continue;
        for (size_t i = 0; i < PG; i += 512) rest_zero &= !base[rva + i];
        if (rva < ref.size) memcpy(base + rva, ref.buf + rva, ref.size - rva < PG ? ref.size - rva : PG);
    }
    CHECK(rest_zero, "%s: wi_signed_map touched pages outside its ranges", name);
    CHECK(!memcmp(base, ref.buf, ref.size), "%s: image differs from the reference", name);
    tot.image_bytes += ref.size;

    // the ranges cover the executable sections; ALL_CODE: every host page ntdll wants executable
    size_t wanted = 0, covered = 0;
    for (size_t rva = 0; rva < view_size; rva += PG) {
        int exec = 0;
        for (unsigned i = 0; i < ref.nsec; i++) {
            const struct ref_section *s = &ref.sec[i];
            if (!(s->characteristics & REF_SCN_EXECUTE) || !s->map_size) continue;
            if ((s->characteristics & REF_SCN_SHARED) && (s->characteristics & REF_SCN_WRITE)) continue;
            if (rva + PG > (s->va & ~(PG - 1)) && rva < s->va + s->map_size) exec = 1;
        }
        wanted += exec;
        covered += exec && in_ranges(img, rva);
        CHECK(exec || !in_ranges(img, rva), "%s: range covers non-executable page %#zx", name, rva);
    }
    CHECK(!(img->flags & WINIOS_SIGNED_ALL_CODE) == (covered != wanted), "%s: ALL_CODE flag %d but %zu of %zu pages",
          name, img->flags & WINIOS_SIGNED_ALL_CODE, covered, wanted);
    tot.wanted_bytes += wanted * PG;

    if (ref_out) *ref_out = ref; else ref_free(&ref);
    return base;
}

static void test_file(const char *path, const char *name) {
    char err[200];
    struct ref_image info;
    tot.files++;
    if (ref_load(path, 0, 0, &info, err, sizeof err)) {
        tot.not_pe++;
        CHECK(!listed("image", name), "%s: packed but the reference loader says: %s", name, err);
        return;
    }
    int has_code = 0;
    for (unsigned i = 0; i < info.nsec; i++) has_code |= !!(info.sec[i].characteristics & REF_SCN_EXECUTE);
    int native_code = info.machine == 0xaa64 || info.hybrid;
    int ec_possible = info.machine == 0xaa64 && info.hybrid;
    size_t view_size = (info.size + PG - 1) & ~(PG - 1);
    // host pages that hold nothing but read-only code: the only ones that can be signed
    // (none in images with 4 KB sections, where code shares 16 KB pages with data)
    size_t pure = 0;
    for (size_t rva = 0; rva < view_size; rva += PG) {
        int code = 0, other = rva < info.header_end;
        for (unsigned i = 0; i < info.nsec; i++) {
            const struct ref_section *s = &info.sec[i];
            if (!s->map_size || rva + PG <= s->va || rva >= s->va + s->map_size) continue;
            if ((s->characteristics & (REF_SCN_EXECUTE | REF_SCN_WRITE)) == REF_SCN_EXECUTE) code = 1;
            else other = 1;
        }
        pure += code && !other;
    }
    ref_free(&info);

    int expect = listed("image", name);
    CHECK(expect || listed("skip", name), "%s: not in the generator's listing at all", name);
    if (!has_code || !native_code) {
        tot.no_code++;
        CHECK(!expect, "%s: has no native code but was packed", name);
    } else if (!pure) {
        tot.unsignable++;
        CHECK(!expect, "%s: has no page of pure code but was packed", name);
    } else {
        CHECK(expect, "%s: has native code but was not packed", name);
    }

    int fd = open(path, O_RDONLY);
    for (int ec = 0; ec <= ec_possible; ec++) {
        struct winios_signed_image img = { .name = name, .fd = fd, .view = ec ? WINIOS_SIGNED_VIEW_EC : WINIOS_SIGNED_VIEW_NATIVE };
        int found = wi_signed_find(&img);
        CHECK(found == expect, "%s: find (%s view) -> %d, expected %d", name, ec ? "ec" : "native", found, expect);
        if (!found) continue;
        if (!ec) tot.images++;
        tot.views++;
        CHECK(img.count >= 1 && img.count <= WINIOS_SIGNED_MAX_RANGES, "%s: %u ranges", name, img.count);

        if (img.base) {
            // only valid at its assigned base: must be mappable there, and refused elsewhere
            void *b = map_and_compare(path, name, ec, &img, (uintptr_t)img.base, NULL);
            if (b) munmap(b, view_size);
            char *other = reserve(view_size, 0);
            CHECK(!wi_signed_map(&img, other), "%s: mapped away from its fixed base", name);
            munmap(other, view_size);
        } else {
            // valid anywhere: wherever the kernel puts it, and at a second, chosen address
            void *b = map_and_compare(path, name, ec, &img, 0, NULL);
            if (b) munmap(b, view_size);
            static uintptr_t high = 0x10000000000;   // 1 TB: free in every macOS process
            b = map_and_compare(path, name, ec, &img, high, NULL);
            if (b) munmap(b, view_size);
            high += view_size + 0x100000;
        }
    }
    close(fd);
}

static sigjmp_buf fault_jmp;
static void on_fault(int sig) { (void)sig; siglongjmp(fault_jmp, 1); }

// Run real code of ntdll.dll (native ARM64 half) from the remapped signed pages.
static void test_execute(const char *dir) {
    char path[1200];
    snprintf(path, sizeof path, "%s/ntdll.dll", dir);
    int fd = open(path, O_RDONLY);
    if (fd < 0) { printf("   (no ntdll.dll in %s: execution test skipped)\n", dir); return; }
    struct winios_signed_image img = { .name = "ntdll.dll", .fd = fd, .view = WINIOS_SIGNED_VIEW_NATIVE };
    CHECK(wi_signed_find(&img), "ntdll.dll not found");
    struct ref_image ref;
    char *base = map_and_compare(path, "ntdll.dll", 0, &img, (uintptr_t)img.base, &ref);
    close(fd);
    if (!base) return;
    // data sections as ntdll would protect them: the code reads its tables through adrp
    for (unsigned i = 0; i < ref.nsec; i++)
        if (!(ref.sec[i].characteristics & (REF_SCN_EXECUTE | REF_SCN_WRITE)))
            mprotect(base + ref.sec[i].va, ref.sec[i].map_size, PROT_READ);

    unsigned sid = ref_export_rva(&ref, "RtlLengthRequiredSid"), crc = ref_export_rva(&ref, "RtlComputeCrc32");
    unsigned strl = ref_export_rva(&ref, "strlen");
    CHECK(sid && crc && strl, "exports not found (RtlLengthRequiredSid %#x RtlComputeCrc32 %#x strlen %#x)", sid, crc, strl);
    if (!(in_ranges(&img, sid) && in_ranges(&img, crc) && in_ranges(&img, strl))) {
        // --fixed-base=skip: pages with relocations stay unsigned (ntdll would prime them)
        CHECK(!(img.flags & WINIOS_SIGNED_ALL_CODE), "exports are not in signed pages");
        printf("   (the functions are on pages without signed code in this configuration: not executed)\n");
        ref_free(&ref);
        return;
    }
    printf("   ntdll.dll at %p%s: RtlLengthRequiredSid +%#x, RtlComputeCrc32 +%#x, strlen +%#x\n", (void *)base,
           img.base ? " (fixed base)" : "", sid, crc, strl);
    if (!sid || !crc || !strl) return;
    // In this process: the remapped pages are not inherited by a child (VM_INHERIT_NONE).
    // Windows ARM64 and macOS arm64 pass integer arguments the same way (x0..x7).
    uint32_t (*length_required_sid)(uint32_t) = (void *)(base + sid);
    uint32_t (*crc32)(uint32_t, const unsigned char *, int) = (void *)(base + crc);
    size_t (*pstrlen)(const char *) = (void *)(base + strl);
    struct sigaction sa = { .sa_handler = on_fault }, old_segv, old_bus;
    sigaction(SIGSEGV, &sa, &old_segv);
    sigaction(SIGBUS, &sa, &old_bus);
    volatile int step = 0;
    if (!sigsetjmp(fault_jmp, 1)) {
        uint32_t r1 = length_required_sid(3);
        step = 1;
        uint32_t r2 = crc32(0, (const unsigned char *)"123456789", 9);   // table in .rdata, via adrp
        step = 2;
        size_t r3 = pstrlen("signed pages");
        step = 3;
        CHECK(r1 == 20 && r2 == 0xcbf43926 && r3 == 12, "results %u %#x %zu", r1, r2, r3);
        if (r1 == 20 && r2 == 0xcbf43926 && r3 == 12)
            printf("   ok: RtlLengthRequiredSid(3) = 20, RtlComputeCrc32(\"123456789\") = 0xcbf43926, strlen = 12\n");
    } else CHECK(0, "fault while executing ntdll.dll code from signed pages (step %d)", step);

    // a store into signed code must fault (it can never be written)
    volatile int stored = 0;
    if (!sigsetjmp(fault_jmp, 1)) {
        *(volatile char *)(base + crc) = 0;
        stored = 1;
    }
    CHECK(!stored, "a store into signed code didn't fault");
    sigaction(SIGSEGV, &old_segv, NULL);
    sigaction(SIGBUS, &old_bus, NULL);
    ref_free(&ref);
    munmap(base, (ref.size + PG - 1) & ~(PG - 1));
}

static void copy_file(const char *from, const char *to, long flip_at) {
    FILE *in = fopen(from, "rb"), *out = fopen(to, "wb");
    static char buf[1 << 16];
    size_t n;
    long pos = 0;
    while ((n = fread(buf, 1, sizeof buf, in)) > 0) {
        if (flip_at >= pos && flip_at < pos + (long)n) buf[flip_at - pos] ^= 0x40;
        fwrite(buf, 1, n, out);
        pos += n;
    }
    fclose(in);
    fclose(out);
}

static void test_identity(const char *dir, const char *tmp) {
    char src[1200], dst[1200];
    struct stat st;
    snprintf(src, sizeof src, "%s/kernel32.dll", dir);
    if (stat(src, &st)) { printf("   (no kernel32.dll: identity test skipped)\n"); return; }

    // the same bytes under another name: found (a prefix copy, box64ec.dll vs xtajit64.dll)
    snprintf(dst, sizeof dst, "%s/renamed-copy.dll", tmp);
    copy_file(src, dst, -1);
    int fd = open(dst, O_RDONLY);
    struct winios_signed_image img = { .name = "renamed-copy.dll", .fd = fd, .view = WINIOS_SIGNED_VIEW_NATIVE };
    CHECK(wi_signed_find(&img), "identical copy under another name not found");
    close(fd);

    // same name and size, one bit different in the last section: not found
    snprintf(dst, sizeof dst, "%s/kernel32.dll", tmp);
    copy_file(src, dst, st.st_size - 0x2000);
    fd = open(dst, O_RDONLY);
    struct winios_signed_image img2 = { .name = "kernel32.dll", .fd = fd, .view = WINIOS_SIGNED_VIEW_NATIVE };
    CHECK(!wi_signed_find(&img2), "modified kernel32.dll accepted");
    close(fd);

    // another size (e.g. the placeholder in the prefix's system32): not found, not even hashed
    wi_signed_stats before = wi_signed_get_stats();
    truncate(dst, 4096);
    fd = open(dst, O_RDONLY);
    struct winios_signed_image img3 = { .name = "kernel32.dll", .fd = fd, .view = WINIOS_SIGNED_VIEW_NATIVE };
    CHECK(!wi_signed_find(&img3), "truncated kernel32.dll accepted");
    close(fd);
    CHECK(wi_signed_get_stats().hashed == before.hashed, "a file of unknown size was hashed");
}

int main(int argc, char **argv) {
    if (argc < 4) { fprintf(stderr, "usage: %s <code dir> <pe dir> <tmp dir>\n", argv[0]); return 2; }
    const char *code = argv[1], *pe = argv[2], *tmp = argv[3];
    char path[1200];
    setvbuf(stdout, NULL, _IONBF, 0);

    snprintf(path, sizeof path, "%s/winedllcode.txt", code);
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); return 2; }
    expected = calloc(1, 8 << 20);
    expected[0] = '\n';
    fread(expected + 1, 1, (8 << 20) - 2, f);
    fclose(f);

    printf("== a stale code dylib is refused (child process)\n");
    fflush(stdout);
    pid_t pid = fork();
    if (!pid) {
        // an index whose dylib has another build id
        char cmd[4096];
        snprintf(cmd, sizeof cmd, "mkdir -p '%s/stale' && cp '%s/winedllcode.idx' '%s/stale/' && "
                 "for f in '%s'/winedllcode-*.so; do cp \"$f\" '%s/stale/'; done && "
                 "printf 'XXXX' | dd of='%s/stale/winedllcode.idx' bs=1 seek=%d conv=notrunc 2>/dev/null",
                 tmp, code, tmp, code, tmp, tmp, 64 + 64 /* build id of dylib 0 */);
        if (system(cmd)) _exit(9);
        snprintf(path, sizeof path, "%s/stale", tmp);
        _exit(wi_signed_init(path) == -1 ? 0 : 1);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0, "stale dylib accepted (status %#x)", status);

    printf("== index + code dylibs\n");
    int n = wi_signed_init(code);
    CHECK(n > 0, "wi_signed_init(%s) = %d: %s", code, n, wi_signed_error());
    if (n <= 0) return 1;

    printf("== every PE file: lookup by content, remap at the assigned / two arbitrary bases, compare with Wine's loader\n");
    DIR *d = opendir(pe);
    if (!d) { perror(pe); return 2; }
    struct dirent *e;
    char **names = NULL;
    size_t count = 0;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        names = realloc(names, (count + 1) * sizeof *names);
        names[count++] = strdup(e->d_name);
    }
    closedir(d);
    for (size_t i = 0; i < count; i++) {
        snprintf(path, sizeof path, "%s/%s", pe, names[i]);
        test_file(path, names[i]);
    }
    wi_signed_stats s = wi_signed_get_stats();
    printf("   %u files: %u images with signed code (%u image views, %u mappings compared), %u without native code,\n"
           "   %u whose code shares its pages with data (4 KB sections: stays primed), %u not PE\n",
           tot.files, tot.images, tot.views, tot.mappings, tot.no_code, tot.unsignable, tot.not_pe);
    printf("   compared %.1f MB of signed pages inside %.1f MB of images; executable pages wanted %.1f MB\n",
           tot.signed_bytes / 1048576.0, tot.image_bytes / 1048576.0, tot.wanted_bytes / 1048576.0);
    printf("   lookups %u (hashed %u files, %.1f MB, %.1f ms), maps %u (%.1f MB, %.1f ms = %.3f ms per image)\n",
           s.lookups, s.hashed, s.hashed_bytes / 1048576.0, s.hash_seconds * 1e3, s.mapped, s.mapped_bytes / 1048576.0,
           s.map_seconds * 1e3, s.mapped ? s.map_seconds * 1e3 / s.mapped : 0);

    printf("== identity: content, not name\n");
    test_identity(pe, tmp);

    printf("== execute ntdll.dll functions from remapped signed pages\n");
    test_execute(pe);

    printf("%s: %d checks, %d failures\n", failures ? "FAILED" : "PASSED", checks, failures);
    return failures != 0;
}
