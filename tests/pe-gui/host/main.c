/* Host-side check, app half: the real App/Runtime/wi_display.c loads the (macOS build of
 * the) driver the way the app does on the phone, then the test in stubs.c drives it. */
#include <dlfcn.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "wi_display.h"

void wi_wine_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    putchar('\n');
}

static uint32_t *g_pixels;
static const char *g_outdir;

// The host's copy of the desktop, read back through the same call the UI uses.
static const uint32_t *pixels(void) {
    CGImageRef image = wi_display_copy_image(NULL);
    if (!image) { fprintf(stderr, "no image\n"); exit(2); }
    CFDataRef data = CGDataProviderCopyData(CGImageGetDataProvider(image));
    free(g_pixels);
    g_pixels = malloc((size_t)CFDataGetLength(data));
    CFDataGetBytes(data, CFRangeMake(0, CFDataGetLength(data)), (UInt8 *)g_pixels);
    CFRelease(data);
    CGImageRelease(image);
    return g_pixels;
}

static void snapshot(const char *name) {
    char path[1024];
    snprintf(path, sizeof path, "%s/host-compositor-%s.png", g_outdir, name);
    if (wi_display_save_png(path)) { fprintf(stderr, "can't write %s\n", path); exit(2); }
    printf("wrote %s\n", path);
}

int two_processes(const char *dir, const uint32_t *(*pixels)(void));    // two.c

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: %s <dir with wineuikit.so> <png output dir>\n", argv[0]); return 2; }
    g_outdir = argv[2];
    wi_display_configure(402, 780, 96);
    if (wi_display_install(0, argv[1])) { fprintf(stderr, "install: %s\n", wi_display_error()); return 2; }
    char path[1024];
    snprintf(path, sizeof path, "%s/wineuikit.so", argv[1]);
    void *drv = dlopen(path, RTLD_NOW);   // the same image wi_display_install() loaded
    int (*test)(const uint32_t *(*)(void), int, int, int (*)(int, int, unsigned, int), int (*)(unsigned, unsigned),
                void (*)(const char *)) = dlsym(drv, "compositor_test");
    if (!test) { fprintf(stderr, "no compositor_test\n"); return 2; }
    int rc = test(pixels, 402, 780, wi_display_pointer, wi_display_key, snapshot);
    wi_display_stats s = wi_display_get_stats();
    printf("presents %lu, %.2f Mpixels, %.2f ms in present, pointer events %lu, key events %lu\n", s.presents,
           s.pixels / 1e6, s.present_seconds * 1e3, s.pointer_events, s.key_events);
    dlclose(drv);
    wi_display_uninstall(0);
    return two_processes(argv[1], pixels) | rc;
}
