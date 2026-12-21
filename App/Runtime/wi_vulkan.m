// Metal layers for Vulkan surfaces of Windows programs. See wi_vulkan.h and docs/m4/graphics.md.
// Plain Objective-C (QuartzCore + Metal, no UIKit), so tests/gfx-host can run it on the Mac.
#import "wi_vulkan.h"

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#include <os/lock.h>
#include <pthread.h>
#include <stdlib.h>
#include <sys/time.h>

#if !__has_feature(objc_arc)
#error "wi_vulkan.m needs ARC"
#endif

void wi_wine_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));   // wi_wine.c

static double now(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (double)tv.tv_sec + tv.tv_usec / 1e6;
}

// ---- state shared by Wine threads and the main thread --------------------------------------
@class WIMetalLayer;
static os_unfair_lock g_lock = OS_UNFAIR_LOCK_INIT;     // g_layers, the layers' wi_* fields, g_stats
static NSMutableArray<WIMetalLayer *> *g_layers;
static CALayer *g_container;                             // main thread only
static wi_vulkan_stats g_stats;
static unsigned g_next_id = 1;
static int g_readback_every = -1;                        // WINIOS_VK_READBACK, read once

static pthread_mutex_t g_pause_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_pause_cond = PTHREAD_COND_INITIALIZER;
static bool g_paused;

static int readback_every(void) {
    if (g_readback_every < 0) {
        const char *env = getenv("WINIOS_VK_READBACK");
        int n = env ? atoi(env) : 0;
        g_readback_every = n > 0 ? n : 0;
    }
    return g_readback_every;
}

// ---- debug read-back of presented frames --------------------------------------------------
static uint32_t crc32_update(uint32_t crc, const uint8_t *p, size_t n) {
    static uint32_t table[256];
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = c & 1 ? 0xedb88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
    });
    crc = ~crc;
    while (n--) crc = table[(crc ^ *p++) & 0xff] ^ (crc >> 8);
    return ~crc;
}

static void read_back(id<MTLTexture> tex, unsigned sid, unsigned long frame) {
    static id<MTLCommandQueue> queue;
    static id<MTLDevice> queue_device;
    const char *fmt;
    bool rgba = false;
    switch (tex.pixelFormat) {
    case MTLPixelFormatBGRA8Unorm: fmt = "bgra8"; break;
    case MTLPixelFormatBGRA8Unorm_sRGB: fmt = "bgra8-srgb"; break;
    case MTLPixelFormatRGBA8Unorm: fmt = "rgba8"; rgba = true; break;
    case MTLPixelFormatRGBA8Unorm_sRGB: fmt = "rgba8-srgb"; rgba = true; break;
    default:
        wi_wine_log("vulkan: surface %u readback frame %lu: pixel format %lu not supported", sid, frame,
                    (unsigned long)tex.pixelFormat);
        return;
    }
    if (tex.framebufferOnly) {
        wi_wine_log("vulkan: surface %u readback frame %lu: texture is framebuffer-only", sid, frame);
        return;
    }
    if (queue_device != tex.device) { queue = [tex.device newCommandQueue]; queue_device = tex.device; }
    NSUInteger w = tex.width, h = tex.height, bpr = w * 4;
    id<MTLBuffer> buf = [tex.device newBufferWithLength:bpr * h options:MTLResourceStorageModeShared];
    id<MTLCommandBuffer> cb = [queue commandBuffer];
    id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
    [blit copyFromTexture:tex sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0)
               sourceSize:MTLSizeMake(w, h, 1) toBuffer:buf destinationOffset:0
      destinationBytesPerRow:bpr destinationBytesPerImage:bpr * h];
    [blit endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    if (cb.status != MTLCommandBufferStatusCompleted || !buf) {
        wi_wine_log("vulkan: surface %u readback frame %lu failed (status %ld)", sid, frame, (long)cb.status);
        return;
    }
    const uint8_t *px = buf.contents;
    uint32_t crc = crc32_update(0, px, bpr * h);
    unsigned long long sum[3] = {0, 0, 0}, lit = 0;
    for (NSUInteger i = 0; i < w * h; i++) {
        const uint8_t *p = px + i * 4;
        unsigned b = rgba ? p[2] : p[0], g = p[1], r = rgba ? p[0] : p[2];
        sum[0] += b; sum[1] += g; sum[2] += r;
        if (b + g + r > 24) lit++;
    }
    double n = (double)(w * h);
    os_unfair_lock_lock(&g_lock);
    g_stats.readbacks++;
    g_stats.last_crc = crc;
    os_unfair_lock_unlock(&g_lock);
    wi_wine_log("vulkan: surface %u readback frame %lu %lux%lu %s crc 0x%08x mean b,g,r %.0f,%.0f,%.0f lit %.1f%%",
                sid, frame, (unsigned long)w, (unsigned long)h, fmt, crc, sum[0] / n, sum[1] / n, sum[2] / n,
                100.0 * lit / n);
}

// ---- the layer ----------------------------------------------------------------------------
@interface WIMetalLayer : CAMetalLayer {
@public
    // under g_lock
    unsigned wi_id;
    int wi_left, wi_top, wi_right, wi_bottom, wi_visible;
    bool wi_dirty, wi_removed, wi_has_frame;
    // main thread only
    bool wi_attached;
    // rendering thread
    unsigned long wi_frames, wi_drawables, wi_fps_frames;
    double wi_created, wi_fps_time;
}
@end

@implementation WIMetalLayer

- (id<CAMetalDrawable>)nextDrawable {
    pthread_mutex_lock(&g_pause_mutex);
    if (g_paused) {
        os_unfair_lock_lock(&g_lock);
        g_stats.paused_waits++;
        os_unfair_lock_unlock(&g_lock);
        while (g_paused) pthread_cond_wait(&g_pause_cond, &g_pause_mutex);
    }
    pthread_mutex_unlock(&g_pause_mutex);

    // MoltenVK sets the layer's device, pixel format and drawable size on this thread, a Wine
    // thread without a run loop, so Core Animation never commits those changes on its own and the
    // render server shows nothing of the drawables (measured on the phone 2026-12-21: frames were
    // presented, the screen kept the window's bitmap). Commit them here; cheap when nothing changed.
    [CATransaction flush];
    id<CAMetalDrawable> drawable = [super nextDrawable];
    if (!drawable) return nil;
    unsigned long n = ++wi_drawables;
    os_unfair_lock_lock(&g_lock);
    g_stats.drawables++;
    os_unfair_lock_unlock(&g_lock);
    int every = readback_every();
    if (every && n % (unsigned long)every == 0) {
        static dispatch_queue_t queue;
        static dispatch_once_t once;
        dispatch_once(&once, ^{ queue = dispatch_queue_create("winios.vulkan.readback", DISPATCH_QUEUE_SERIAL); });
        unsigned sid = wi_id;
        [drawable addPresentedHandler:^(id<MTLDrawable> presented) {
            id<CAMetalDrawable> d = (id<CAMetalDrawable>)presented;
            dispatch_async(queue, ^{ read_back(d.texture, sid, n); });
        }];
    }
    return drawable;
}

// MoltenVK compares the swapchain size with the layer's size in pixels (its own category
// method on CAMetalLayer) and returns VK_SUBOPTIMAL_KHR from every acquire and present when
// they differ. Here they differ by design whenever Windows scales a program (a DPI-unaware
// program at 200 % renders 640x480 into a 1280x960 client area; the layer stretches it). Wine
// already checks the swapchain against the window's client rectangle and reports a resize, so
// MoltenVK is told the size it rendered is the right one. Measured on the Mac
// (tests/gfx-host): without this, 241 of 242 acquires/presents were VK_SUBOPTIMAL_KHR.
- (CGSize)naturalDrawableSizeMVK {
    CGSize size = self.drawableSize;
    if (size.width > 0 && size.height > 0) return size;
    CGFloat scale = self.contentsScale;
    return CGSizeMake(self.bounds.size.width * scale, self.bounds.size.height * scale);
}

// MoltenVK makes the drawables framebuffer-only when the program doesn't read swapchain
// images; the debug read-back needs to copy them.
- (void)setFramebufferOnly:(BOOL)framebufferOnly {
    [super setFramebufferOnly:readback_every() ? NO : framebufferOnly];
    [CATransaction flush];
}

// Core Animation keeps changes made outside an explicit transaction in an implicit one per
// thread, committed only by that thread's run loop. MoltenVK sets these from whichever Wine
// thread creates or resizes the swapchain (for Direct3D: not the thread that presents), and Wine
// threads have no run loop, so commit each change at once on the thread that made it.
- (void)setDevice:(id<MTLDevice>)device { [super setDevice:device]; [CATransaction flush]; }
- (void)setPixelFormat:(MTLPixelFormat)pixelFormat { [super setPixelFormat:pixelFormat]; [CATransaction flush]; }
- (void)setDrawableSize:(CGSize)drawableSize { [super setDrawableSize:drawableSize]; [CATransaction flush]; }
- (void)setMaximumDrawableCount:(NSUInteger)count { [super setMaximumDrawableCount:count]; [CATransaction flush]; }
- (void)setColorspace:(CGColorSpaceRef)colorspace { [super setColorspace:colorspace]; [CATransaction flush]; }
- (void)setPresentsWithTransaction:(BOOL)value { [super setPresentsWithTransaction:value]; [CATransaction flush]; }
- (void)setContentsScale:(CGFloat)scale { [super setContentsScale:scale]; [CATransaction flush]; }
- (void)setWantsExtendedDynamicRangeContent:(BOOL)value { [super setWantsExtendedDynamicRangeContent:value]; [CATransaction flush]; }

@end

// ---- host functions (Wine threads, win32u's surface lock held) ----------------------------
// Wine threads have no autorelease pool: every function here drains its own.
void *wi_vulkan_surface_create(unsigned long long hwnd) { @autoreleasepool {
    WIMetalLayer *layer = [[WIMetalLayer alloc] init];
    if (!layer) return NULL;
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    layer.opaque = YES;
    layer.hidden = YES;                     // until the first frame
    layer.contentsScale = 1.0;              // bounds are desktop pixels = drawable pixels
    layer.anchorPoint = CGPointMake(0.5, 0.5);
    layer.contentsGravity = kCAGravityResize;
    layer.framebufferOnly = YES;            // (the override above decides)
    [CATransaction commit];
    layer->wi_created = now();
    os_unfair_lock_lock(&g_lock);
    if (!g_layers) g_layers = [NSMutableArray array];
    layer->wi_id = g_next_id++;
    [g_layers addObject:layer];
    g_stats.surfaces++;
    g_stats.created++;
    os_unfair_lock_unlock(&g_lock);
    wi_wine_log("vulkan: surface %u: Metal layer for hwnd %#llx%s", layer->wi_id, hwnd,
                readback_every() ? " (read-back on)" : "");
    return (__bridge_retained void *)layer;
}}

void wi_vulkan_surface_update(void *handle, int left, int top, int right, int bottom, int visible) { @autoreleasepool {
    WIMetalLayer *layer = (__bridge WIMetalLayer *)handle;
    bool attached, moved;
    os_unfair_lock_lock(&g_lock);
    moved = layer->wi_left != left || layer->wi_top != top || layer->wi_right != right || layer->wi_bottom != bottom;
    if (moved || layer->wi_visible != visible) layer->wi_dirty = true;
    layer->wi_left = left; layer->wi_top = top; layer->wi_right = right; layer->wi_bottom = bottom;
    layer->wi_visible = visible;
    attached = layer->wi_attached;
    os_unfair_lock_unlock(&g_lock);
    // Not in a layer tree yet: give it its size now, so that MoltenVK sees the right surface
    // size when the program creates its swapchain right after this. Afterwards only the main
    // thread changes it (wi_vulkan_sync).
    if (!attached && moved && right > left && bottom > top) {
        [CATransaction begin];
        [CATransaction setDisableActions:YES];
        layer.bounds = CGRectMake(0, 0, right - left, bottom - top);
        layer.position = CGPointMake(left + (right - left) / 2.0, top + (bottom - top) / 2.0);
        [CATransaction commit];
    }
    if (moved) wi_wine_log("vulkan: surface %u at %d,%d %dx%d%s", layer->wi_id, left, top, right - left,
                           bottom - top, visible ? "" : " (hidden)");
}}

void wi_vulkan_surface_presented(void *handle) { @autoreleasepool {
    WIMetalLayer *layer = (__bridge WIMetalLayer *)handle;
    double t = now();
    unsigned long n = ++layer->wi_frames;
    os_unfair_lock_lock(&g_lock);
    g_stats.frames++;
    if (!layer->wi_has_frame) { layer->wi_has_frame = true; layer->wi_dirty = true; }
    os_unfair_lock_unlock(&g_lock);
    if (n == 1) {
        CGSize size = layer.drawableSize;
        wi_wine_log("vulkan: surface %u first frame %.3f s after creation, drawable %.0fx%.0f", layer->wi_id,
                    t - layer->wi_created, size.width, size.height);
        layer->wi_fps_time = t;
        layer->wi_fps_frames = 1;
    } else if (n % 60 == 0) {
        CGSize size = layer.drawableSize;
        double fps = t > layer->wi_fps_time ? (n - layer->wi_fps_frames) / (t - layer->wi_fps_time) : 0;
        wi_wine_log("vulkan: surface %u frame %lu, %.1f fps, drawable %.0fx%.0f", layer->wi_id, n, fps,
                    size.width, size.height);
        layer->wi_fps_time = t;
        layer->wi_fps_frames = n;
    }
}}

void wi_vulkan_surface_destroy(void *handle) { @autoreleasepool {
    WIMetalLayer *layer = (__bridge_transfer WIMetalLayer *)handle;   // drops Wine's reference
    os_unfair_lock_lock(&g_lock);
    layer->wi_removed = true;
    if (g_stats.surfaces) g_stats.surfaces--;
    bool attached = layer->wi_attached;
    if (!attached) [g_layers removeObject:layer];   // never shown: nothing for the main thread to do
    os_unfair_lock_unlock(&g_lock);
    wi_wine_log("vulkan: surface %u destroyed after %lu frames", layer->wi_id, layer->wi_frames);
}}

// ---- main thread ----------------------------------------------------------------------------
void wi_vulkan_note(const char *text) { wi_wine_log("vulkan: host: %s", text); }

void wi_vulkan_attach(void *container) {
    CALayer *c = (__bridge CALayer *)container;
    if (c == g_container) return;
    NSArray<WIMetalLayer *> *layers;
    os_unfair_lock_lock(&g_lock);
    layers = [g_layers copy];
    for (WIMetalLayer *l in layers) { l->wi_attached = false; l->wi_dirty = true; }
    os_unfair_lock_unlock(&g_lock);
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    for (WIMetalLayer *l in layers) [l removeFromSuperlayer];
    [CATransaction commit];
    g_container = c;
    wi_vulkan_sync();
}

void wi_vulkan_sync(void) {
    struct change { WIMetalLayer *layer; int l, t, r, b; bool show, remove, attach; };
    NSMutableArray<WIMetalLayer *> *changed = [NSMutableArray array];
    struct change *changes = NULL;
    size_t count = 0;

    os_unfair_lock_lock(&g_lock);
    for (WIMetalLayer *l in g_layers) if (l->wi_dirty || l->wi_removed || (g_container && !l->wi_attached)) [changed addObject:l];
    if (changed.count) changes = calloc(changed.count, sizeof(*changes));
    for (WIMetalLayer *l in changed) {
        if (!changes) break;
        struct change *c = &changes[count++];
        c->l = l->wi_left; c->t = l->wi_top; c->r = l->wi_right; c->b = l->wi_bottom;
        c->show = l->wi_visible && l->wi_has_frame && c->r > c->l && c->b > c->t;
        c->remove = l->wi_removed;
        c->attach = g_container && !l->wi_attached && !l->wi_removed;
        l->wi_dirty = false;
        if (c->attach) l->wi_attached = true;
        if (c->remove) { l->wi_attached = false; [g_layers removeObject:l]; }
    }
    os_unfair_lock_unlock(&g_lock);
    if (!count) { free(changes); return; }

    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    for (size_t i = 0; i < count; i++) {
        WIMetalLayer *l = changed[i];
        struct change *c = &changes[i];
        if (c->remove) { [l removeFromSuperlayer]; continue; }
        if (c->attach) [g_container addSublayer:l];
        if (c->r > c->l && c->b > c->t) {
            CGRect bounds = CGRectMake(0, 0, c->r - c->l, c->b - c->t);
            if (!CGRectEqualToRect(l.bounds, bounds)) l.bounds = bounds;
            l.position = CGPointMake(c->l + (c->r - c->l) / 2.0, c->t + (c->b - c->t) / 2.0);
        }
        if (getenv("WINIOS_VK_TINT") && !l.borderWidth) {     // debug (MetalLayerHost): where this layer is
            CGColorRef blue = CGColorCreateSRGB(0, 0, 1, 1), yellow = CGColorCreateSRGB(1, 1, 0, 1);
            l.backgroundColor = blue;
            l.borderColor = yellow;
            l.borderWidth = 4;
            CGColorRelease(blue);
            CGColorRelease(yellow);
            CGRect f = l.frame, sb = l.superlayer.bounds;
            wi_wine_log("vulkan: surface %u tint: frame %.0f,%.0f %.0fx%.0f in container %.0fx%.0f, superlayer %d, opacity %.2f, drawable %.0fx%.0f, device %s, pixel format %lu",
                        l->wi_id, f.origin.x, f.origin.y, f.size.width, f.size.height, sb.size.width, sb.size.height,
                        l.superlayer != nil, l.opacity, l.drawableSize.width, l.drawableSize.height,
                        l.device ? l.device.name.UTF8String : "(none)", (unsigned long)l.pixelFormat);
        }
        if (l.hidden == c->show) {
            l.hidden = !c->show;
            wi_wine_log("vulkan: surface %u %s", l->wi_id, c->show ? "shown" : "hidden");
        }
    }
    [CATransaction commit];
    free(changes);
}

void wi_vulkan_set_paused(bool paused) {
    pthread_mutex_lock(&g_pause_mutex);
    bool changed = g_paused != paused;
    g_paused = paused;
    if (!paused) pthread_cond_broadcast(&g_pause_cond);
    pthread_mutex_unlock(&g_pause_mutex);
    if (changed && g_stats.created)
        wi_wine_log("vulkan: rendering %s", paused ? "paused (app not active)" : "resumed");
}

wi_vulkan_stats wi_vulkan_get_stats(void) {
    os_unfair_lock_lock(&g_lock);
    wi_vulkan_stats s = g_stats;
    os_unfair_lock_unlock(&g_lock);
    return s;
}
