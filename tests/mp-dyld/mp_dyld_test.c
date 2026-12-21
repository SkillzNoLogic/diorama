/* Mac only proof for docs/m5/multiprocess.md approach A:
 * can one Unix process hold several independent copies of Wine's unix libraries?
 * usage: mp_dyld_test <nb_threads offset> <ntdll0> <win32u0> <ntdll1> <win32u1> */
#include <dlfcn.h>
#include <mach-o/dyld.h>
#include <mach-o/getsect.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const struct mach_header_64 *image_of(void *handle, const char *sym)
{
    void *p = dlsym(handle, sym);
    Dl_info info;
    if (!p || !dladdr(p, &info)) return NULL;
    return info.dli_fbase;
}
static const char *path_of(const void *addr)
{
    Dl_info info;
    return dladdr(addr, &info) ? info.dli_fname : "?";
}
static void list_images(const char *when)
{
    printf("  images (%s):\n", when);
    for (uint32_t i = 0; i < _dyld_image_count(); i++)
        if (strstr(_dyld_get_image_name(i), ".so")) printf("    %s\n", _dyld_get_image_name(i));
}
/* which ntdll image does a win32u image's GOT point into? */
static void check_binding(const char *name, const struct mach_header_64 *mh)
{
    unsigned long size = 0;
    void **got = (void **)getsectiondata(mh, "__DATA_CONST", "__got", &size);
    if (!got) got = (void **)getsectiondata(mh, "__DATA", "__got", &size);
    int n = 0;
    const char *first = NULL; int same = 1;
    for (unsigned long i = 0; i < size / sizeof(void *); i++)
    {
        const char *p = path_of(got[i]);
        if (!strstr(p, "ntdll")) continue;
        if (!first) first = p; else if (strcmp(first, p)) same = 0;
        n++;
    }
    printf("  %s: %d GOT entries point into %s%s\n", name, n, first ? first : "(none)", same ? "" : " (and others!)");
}

int main(int argc, char **argv)
{
    if (argc < 6) { fprintf(stderr, "usage\n"); return 2; }
    unsigned long off = strtoul(argv[1], NULL, 0);
    void *h[4];
    for (int i = 0; i < 4; i++)
    {
        h[i] = dlopen(argv[2 + i], RTLD_NOW | RTLD_LOCAL);
        printf("  dlopen %s -> %p%s%s\n", argv[2 + i], h[i], h[i] ? "" : " ", h[i] ? "" : dlerror());
        if (!h[i]) return 1;
    }
    list_images("after loading both copies");
    const struct mach_header_64 *n0 = image_of(h[0], "NtClose"), *n1 = image_of(h[2], "NtClose");
    const struct mach_header_64 *w0 = image_of(h[1], "NtGdiAbortDoc"), *w1 = image_of(h[3], "NtGdiAbortDoc");
    printf("  ntdll copy 0 at %p, copy 1 at %p: %s\n", (void*)n0, (void*)n1, n0 == n1 ? "SAME image (no second copy)" : "two images");
    if (w0 && w1) { check_binding("win32u copy 0", w0); check_binding("win32u copy 1", w1); }

    /* globals: static int nb_threads = 1 in dlls/ntdll/unix/thread.c */
    int *g0 = (int *)((char *)n0 + off), *g1 = (int *)((char *)n1 + off);
    printf("  nb_threads: copy0 %d copy1 %d\n", *g0, *g1);
    *g0 = 77;
    printf("  after writing 77 into copy 0: copy0 %d copy1 %d -> %s\n", *g0, *g1,
           *g1 == 77 ? "SHARED" : "separate globals");
    if (n0 == n1) return 0;

    /* unload copy 1 (win32u first, then ntdll) and load it again: fresh globals? */
    *g1 = 55;
    dlclose(h[3]); dlclose(h[2]);
    int still = 0;
    for (uint32_t i = 0; i < _dyld_image_count(); i++)
        if (_dyld_get_image_header(i) == (const void *)n1) still = 1;
    printf("  dlclose copy 1: image %s\n", still ? "STILL LOADED" : "unloaded");
    h[2] = dlopen(argv[4], RTLD_NOW | RTLD_LOCAL);
    h[3] = dlopen(argv[5], RTLD_NOW | RTLD_LOCAL);
    n1 = image_of(h[2], "NtClose");
    g1 = (int *)((char *)n1 + off);
    printf("  reloaded copy 1 at %p: nb_threads %d (%s)\n", (void*)n1, *g1,
           *g1 == 1 ? "fresh initial value: slot reusable" : *g1 == 55 ? "OLD value: globals not reset" : "?");
    printf("  copy 0 untouched: nb_threads %d\n", *g0);
    return 0;
}
