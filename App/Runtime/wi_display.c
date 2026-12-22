// Host side of Wine's UIKit display driver. See wi_display.h and docs/m3/display-driver.md.
#include "wi_display.h"
#include "wi_input.h"
#include "wi_vulkan.h"
#include "wi_wine.h"
#include "winios_display.h"

#include <CoreFoundation/CoreFoundation.h>
#include <ImageIO/ImageIO.h>
#include <dlfcn.h>
#include <os/lock.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>

static os_unfair_lock g_lock = OS_UNFAIR_LOCK_INIT;   // g_front, g_dirty, g_stats
static int g_width, g_height, g_dpi;
static uint32_t *g_front;          // copy of the driver's desktop image
static bool g_have_image;
static CGRect g_dirty;             // since the last wi_display_copy_image()
static wi_display_stats g_stats;
static double g_t0;
static bool g_active;
static char g_error[256];

// The driver is unloaded when its Windows process has ended (wi_display_uninstall). Every call
// into it holds g_driver_lock for reading.
static pthread_rwlock_t g_driver_lock = PTHREAD_RWLOCK_INITIALIZER;
static void *g_driver;             // dlopen handle of wineuikit.so
static winios_display_pointer_event_fn g_pointer;
static winios_display_key_event_fn g_key;
static winios_display_is_running_fn g_running;

static double now(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (double)tv.tv_sec + tv.tv_usec / 1e6;
}

void wi_display_configure(int width, int height, int dpi) {
    os_unfair_lock_lock(&g_lock);
    if (!g_active) {
        g_width = width;
        g_height = height;
        g_dpi = dpi;
    }
    os_unfair_lock_unlock(&g_lock);
}

CGSize wi_display_size(void) { return CGSizeMake(g_width, g_height); }
const char *wi_display_error(void) { return g_error; }
bool wi_display_active(void) { return g_active; }

bool wi_display_running(void) {
    pthread_rwlock_rdlock(&g_driver_lock);
    bool running = g_active && g_running && g_running();
    pthread_rwlock_unlock(&g_driver_lock);
    return running;
}

bool wi_display_needs_refresh(void) {
    os_unfair_lock_lock(&g_lock);
    bool dirty = !CGRectIsEmpty(g_dirty);
    os_unfair_lock_unlock(&g_lock);
    return dirty;
}

// ---- host table (called on Wine threads with a driver lock held) -----------------------
static int h_get_display_info(struct winios_display_info *info) {
    if (g_width <= 0 || g_height <= 0) return -1;
    info->width = g_width;
    info->height = g_height;
    info->dpi = g_dpi;
    return 0;
}

static void h_present(const void *pixels, int width, int height, int stride,
                      int left, int top, int right, int bottom) {
    if (width != g_width || height != g_height || !g_front) return;
    if (left < 0) left = 0;
    if (top < 0) top = 0;
    if (right > width) right = width;
    if (bottom > height) bottom = height;
    if (left >= right || top >= bottom) return;

    double t = now();
    os_unfair_lock_lock(&g_lock);
    for (int y = top; y < bottom; y++)
        memcpy(g_front + (size_t)y * width + left,
               (const uint8_t *)pixels + (size_t)y * stride + (size_t)left * 4,
               (size_t)(right - left) * 4);
    CGRect r = CGRectMake(left, top, right - left, bottom - top);
    g_dirty = CGRectIsEmpty(g_dirty) ? r : CGRectUnion(g_dirty, r);
    g_have_image = true;
    g_stats.presents++;
    g_stats.pixels += (unsigned long long)(right - left) * (unsigned long long)(bottom - top);
    double t1 = now();
    g_stats.present_seconds += t1 - t;
    bool first = g_stats.first_present_time == 0;
    if (first) g_stats.first_present_time = t1 - g_t0;
    os_unfair_lock_unlock(&g_lock);
    // The first present comes from the driver's own initialisation (an empty desktop).
    if (first) wi_wine_log("display: first present %dx%d at +%.3f s", width, height, t1 - g_t0);
}

int wi_display_install(const char *unix_dir) {
    char path[1200];
    struct stat st;
    snprintf(path, sizeof path, "%s/wineuikit.so", unix_dir);
    if (stat(path, &st) != 0) {
        wi_wine_log("display: no wineuikit.so bundled; windowed programs can't create windows");
        return 1;
    }
    if (g_width <= 0 || g_height <= 0) {
        // No UI asked for a desktop (console test run): leave the driver without a host; it
        // then refuses to load and Wine uses its null driver.
        wi_wine_log("display: no desktop size configured; the UIKit driver stays unused");
        return 1;
    }
    void *drv = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!drv) {
        snprintf(g_error, sizeof g_error, "dlopen wineuikit.so: %s", dlerror());
        return -1;
    }
    g_driver = drv;
    winios_display_set_host_fn set_host = (winios_display_set_host_fn)dlsym(drv, "__wine_uikit_set_host");
    g_pointer = (winios_display_pointer_event_fn)dlsym(drv, "__wine_uikit_pointer_event");
    g_key = (winios_display_key_event_fn)dlsym(drv, "__wine_uikit_key_event");
    g_running = (winios_display_is_running_fn)dlsym(drv, "__wine_uikit_is_running");
    if (!set_host || !g_pointer || !g_key || !g_running) {
        snprintf(g_error, sizeof g_error, "wineuikit.so lacks the __wine_uikit_* interface");
        wi_display_uninstall();
        return -1;
    }
    uint32_t *front = calloc((size_t)g_width * (size_t)g_height, 4);
    if (!front) {
        snprintf(g_error, sizeof g_error, "out of memory for the desktop image");
        wi_display_uninstall();
        return -1;
    }
    os_unfair_lock_lock(&g_lock);
    g_front = front;
    g_have_image = false;
    g_dirty = CGRectZero;
    memset(&g_stats, 0, sizeof g_stats);
    os_unfair_lock_unlock(&g_lock);
    static const struct winios_display_host host = {
        .size = sizeof(host), .version = WINIOS_DISPLAY_HOST_VERSION,
        .get_display_info = h_get_display_info, .present = h_present,
        // Vulkan surfaces on Metal layers (wi_vulkan.m, docs/m4/graphics.md)
        .metal_surface_create = wi_vulkan_surface_create, .metal_surface_update = wi_vulkan_surface_update,
        .metal_surface_presented = wi_vulkan_surface_presented, .metal_surface_destroy = wi_vulkan_surface_destroy,
    };
    g_t0 = now();
    int rc = set_host(&host);
    if (rc) {
        snprintf(g_error, sizeof g_error, "__wine_uikit_set_host returned %d", rc);
        wi_display_uninstall();
        return -1;
    }
    wi_input_driver_loaded(drv);
    g_active = true;
    wi_wine_log("display: UIKit driver host installed, desktop %dx%d @ %d dpi", g_width, g_height,
                g_dpi ? g_dpi : 96);
    return 0;
}

void wi_display_uninstall(void) {
    wi_input_driver_loaded(NULL);
    pthread_rwlock_wrlock(&g_driver_lock);      // waits for calls into the driver
    void *drv = g_driver;
    g_driver = NULL;
    g_pointer = NULL;
    g_key = NULL;
    g_running = NULL;
    g_active = false;
    pthread_rwlock_unlock(&g_driver_lock);
    os_unfair_lock_lock(&g_lock);
    uint32_t *front = g_front;
    g_front = NULL;
    g_have_image = false;
    g_dirty = CGRectZero;
    os_unfair_lock_unlock(&g_lock);
    free(front);
    wi_vulkan_reset();
    if (drv) dlclose(drv);
}

// ---- image for the UI ------------------------------------------------------------------
static void release_copy(void *info, const void *data, size_t size) {
    (void)info; (void)size;
    free((void *)data);
}

CGImageRef wi_display_copy_image(CGRect *dirty) {
    if (dirty) *dirty = CGRectZero;
    os_unfair_lock_lock(&g_lock);
    int width = g_width, height = g_height;
    bool have = g_front && g_have_image;
    os_unfair_lock_unlock(&g_lock);
    if (!have) return NULL;
    size_t bytes = (size_t)width * (size_t)height * 4;
    uint32_t *copy = malloc(bytes);
    if (!copy) return NULL;
    os_unfair_lock_lock(&g_lock);
    // The program can have ended meanwhile, and the next one can have another desktop size.
    have = g_front && g_have_image && g_width == width && g_height == height;
    if (have) memcpy(copy, g_front, bytes);
    if (dirty) *dirty = g_dirty;
    g_dirty = CGRectZero;
    g_stats.images++;
    os_unfair_lock_unlock(&g_lock);
    if (!have) { free(copy); return NULL; }

    CGDataProviderRef provider = CGDataProviderCreateWithData(NULL, copy, bytes, release_copy);
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    // BGRA in memory = little-endian 32-bit with alpha first; the alpha byte is ignored.
    CGImageRef image = CGImageCreate((size_t)width, (size_t)height, 8, 32, (size_t)width * 4, space,
                                     kCGBitmapByteOrder32Little | kCGImageAlphaNoneSkipFirst,
                                     provider, NULL, false, kCGRenderingIntentDefault);
    CGColorSpaceRelease(space);
    CGDataProviderRelease(provider);
    return image;
}

int wi_display_save_png(const char *path) {
    CGImageRef image = wi_display_copy_image(NULL);
    if (!image) return -1;
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, (CFIndex)strlen(path), false);
    CGImageDestinationRef dest = url ? CGImageDestinationCreateWithURL(url, CFSTR("public.png"), 1, NULL) : NULL;
    int rc = -1;
    if (dest) {
        CGImageDestinationAddImage(dest, image, NULL);
        rc = CGImageDestinationFinalize(dest) ? 0 : -1;
        CFRelease(dest);
    }
    if (url) CFRelease(url);
    CGImageRelease(image);
    return rc;
}

// ---- input -----------------------------------------------------------------------------
int wi_display_pointer(int x, int y, unsigned int flags, int wheel) {
    pthread_rwlock_rdlock(&g_driver_lock);
    int rc = g_active && g_pointer ? g_pointer(x, y, flags, wheel) : -1;
    pthread_rwlock_unlock(&g_driver_lock);
    if (!rc) { os_unfair_lock_lock(&g_lock); g_stats.pointer_events++; os_unfair_lock_unlock(&g_lock); }
    return rc;
}

int wi_display_key(unsigned int scancode, unsigned int flags) {
    pthread_rwlock_rdlock(&g_driver_lock);
    int rc = g_active && g_key ? g_key(scancode, flags) : -1;
    pthread_rwlock_unlock(&g_driver_lock);
    if (!rc) { os_unfair_lock_lock(&g_lock); g_stats.key_events++; os_unfair_lock_unlock(&g_lock); }
    return rc;
}

wi_display_stats wi_display_get_stats(void) {
    os_unfair_lock_lock(&g_lock);
    wi_display_stats s = g_stats;
    os_unfair_lock_unlock(&g_lock);
    return s;
}
