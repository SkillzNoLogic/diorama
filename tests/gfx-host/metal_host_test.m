// Mac test of the app's Metal layer host (App/Runtime/wi_vulkan.m) with MoltenVK for macOS:
// plays the part of the display driver (wineuikit.drv/vulkan.c) and of a Vulkan program.
//   - the "driver" asks wi_vulkan for a layer, places it, reports presents
//   - a rendering thread clears swapchain images to a known colour through MoltenVK
//   - the main thread runs wi_vulkan_sync() like the display link does
// Checks: frames reach the layer, the debug read-back's checksum equals the one computed here
// for the clear colour, pausing holds the rendering thread, a resize is followed by MoltenVK
// without endless VK_SUBOPTIMAL_KHR. Run by tests/gfx-host/run.sh.
#import <Foundation/Foundation.h>
#import <QuartzCore/QuartzCore.h>
#import <AppKit/AppKit.h>
#define VK_USE_PLATFORM_METAL_EXT
#include <vulkan/vulkan.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "wi_vulkan.h"

void wi_wine_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    printf("[app] ");
    vprintf(fmt, ap);
    printf("\n");
    fflush(stdout);
    va_end(ap);
}

static PFN_vkGetInstanceProcAddr gipa;
#define F(inst, name) PFN_##name name = (PFN_##name)gipa(inst, #name)
static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); } \
                              else { printf("ok: "); printf(__VA_ARGS__); printf("\n"); } fflush(stdout); } while (0)
#define VK(call) do { VkResult r_ = (call); if (r_ < 0) { printf("FAIL: %s = %d\n", #call, r_); exit(1); } } while (0)

static void *g_layer;
static volatile int g_phase;            // 0 run, 1 resize requested, 2 stop
static volatile unsigned long g_frames, g_suboptimal, g_recreated;
static volatile int g_width = 320, g_height = 240;
static const VkClearColorValue clear = {.float32 = {0.0f, 0.8f, 0.2f, 1.0f}};   // UNORM: r 0, g 204, b 51

static void *render_thread(void *arg) {
    VkInstance inst;
    const char *exts[] = {"VK_KHR_surface", "VK_EXT_metal_surface"};
    VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_2};
    VkInstanceCreateInfo ici = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app,
                                .enabledExtensionCount = 2, .ppEnabledExtensionNames = exts};
    F(NULL, vkCreateInstance);
    VK(vkCreateInstance(&ici, NULL, &inst));
    F(inst, vkCreateMetalSurfaceEXT); F(inst, vkEnumeratePhysicalDevices); F(inst, vkCreateDevice);
    F(inst, vkGetPhysicalDeviceProperties); F(inst, vkGetPhysicalDeviceSurfaceCapabilitiesKHR);
    F(inst, vkGetDeviceQueue); F(inst, vkCreateSwapchainKHR); F(inst, vkGetSwapchainImagesKHR);
    F(inst, vkDestroySwapchainKHR); F(inst, vkAcquireNextImageKHR); F(inst, vkQueuePresentKHR);
    F(inst, vkCreateCommandPool); F(inst, vkAllocateCommandBuffers); F(inst, vkBeginCommandBuffer);
    F(inst, vkEndCommandBuffer); F(inst, vkCmdPipelineBarrier); F(inst, vkCmdClearColorImage);
    F(inst, vkQueueSubmit); F(inst, vkCreateSemaphore); F(inst, vkCreateFence); F(inst, vkWaitForFences);
    F(inst, vkResetFences); F(inst, vkDeviceWaitIdle); F(inst, vkResetCommandBuffer);

    VkMetalSurfaceCreateInfoEXT sci = {.sType = VK_STRUCTURE_TYPE_METAL_SURFACE_CREATE_INFO_EXT, .pLayer = (__bridge const CAMetalLayer *)g_layer};
    VkSurfaceKHR surface;
    VK(vkCreateMetalSurfaceEXT(inst, &sci, NULL, &surface));
    uint32_t n = 1;
    VkPhysicalDevice pd;
    VK(vkEnumeratePhysicalDevices(inst, &n, &pd));
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(pd, &props);
    printf("device: %s, Vulkan %u.%u.%u\n", props.deviceName, VK_API_VERSION_MAJOR(props.apiVersion),
           VK_API_VERSION_MINOR(props.apiVersion), VK_API_VERSION_PATCH(props.apiVersion));
    float prio = 1;
    VkDeviceQueueCreateInfo qci = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1, .pQueuePriorities = &prio};
    const char *dexts[] = {"VK_KHR_swapchain"};
    VkDeviceCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qci,
                              .enabledExtensionCount = 1, .ppEnabledExtensionNames = dexts};
    VkDevice dev;
    VK(vkCreateDevice(pd, &dci, NULL, &dev));
    VkQueue q;
    vkGetDeviceQueue(dev, 0, 0, &q);
    VkCommandPoolCreateInfo pci = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT};
    VkCommandPool pool;
    VK(vkCreateCommandPool(dev, &pci, NULL, &pool));
    VkCommandBufferAllocateInfo cai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool,
                                       .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    VkCommandBuffer cb;
    VK(vkAllocateCommandBuffers(dev, &cai, &cb));
    VkSemaphoreCreateInfo semi = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkSemaphore acquired, done;
    VK(vkCreateSemaphore(dev, &semi, NULL, &acquired));
    VK(vkCreateSemaphore(dev, &semi, NULL, &done));
    VkFenceCreateInfo fci = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = VK_FENCE_CREATE_SIGNALED_BIT};
    VkFence fence;
    VK(vkCreateFence(dev, &fci, NULL, &fence));

    VkSwapchainKHR sc = VK_NULL_HANDLE;
    VkImage images[8];
    uint32_t count = 0;
    int sw = 0, sh = 0;
    while (g_phase < 2) {
        if (!sc || sw != g_width || sh != g_height) {
            vkDeviceWaitIdle(dev);
            VkSurfaceCapabilitiesKHR caps;
            VK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(pd, surface, &caps));
            sw = g_width; sh = g_height;
            printf("surface capabilities: current extent %ux%u (want %dx%d)\n", caps.currentExtent.width,
                   caps.currentExtent.height, sw, sh);
            VkSwapchainCreateInfoKHR sci2 = {.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, .surface = surface,
                .minImageCount = 3, .imageFormat = VK_FORMAT_B8G8R8A8_UNORM, .imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR,
                .imageExtent = {sw, sh}, .imageArrayLayers = 1,
                .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                .preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR, .compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
                .presentMode = VK_PRESENT_MODE_FIFO_KHR, .clipped = VK_TRUE, .oldSwapchain = sc};
            VkSwapchainKHR old = sc;
            VK(vkCreateSwapchainKHR(dev, &sci2, NULL, &sc));
            if (old) { vkDestroySwapchainKHR(dev, old, NULL); g_recreated++; }
            count = 8;
            VK(vkGetSwapchainImagesKHR(dev, sc, &count, images));
        }
        uint32_t idx;
        VK(vkWaitForFences(dev, 1, &fence, VK_TRUE, UINT64_MAX));
        VkResult r = vkAcquireNextImageKHR(dev, sc, UINT64_MAX, acquired, VK_NULL_HANDLE, &idx);
        if (r == VK_ERROR_OUT_OF_DATE_KHR) { sw = 0; continue; }
        if (r == VK_SUBOPTIMAL_KHR) g_suboptimal++;
        VK(vkResetFences(dev, 1, &fence));
        VkCommandBufferBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        VK(vkResetCommandBuffer(cb, 0));
        VK(vkBeginCommandBuffer(cb, &bi));
        VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkImageMemoryBarrier b1 = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = images[idx], .subresourceRange = range};
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b1);
        vkCmdClearColorImage(cb, images[idx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &clear, 1, &range);
        VkImageMemoryBarrier b2 = b1;
        b2.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; b2.dstAccessMask = 0;
        b2.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; b2.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, NULL, 0, NULL, 1, &b2);
        VK(vkEndCommandBuffer(cb));
        VkPipelineStageFlags ws = VK_PIPELINE_STAGE_TRANSFER_BIT;
        VkSubmitInfo si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .waitSemaphoreCount = 1, .pWaitSemaphores = &acquired,
            .pWaitDstStageMask = &ws, .commandBufferCount = 1, .pCommandBuffers = &cb, .signalSemaphoreCount = 1, .pSignalSemaphores = &done};
        VK(vkQueueSubmit(q, 1, &si, fence));
        VkPresentInfoKHR pi = {.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .waitSemaphoreCount = 1, .pWaitSemaphores = &done,
                               .swapchainCount = 1, .pSwapchains = &sc, .pImageIndices = &idx};
        r = vkQueuePresentKHR(q, &pi);
        if (r == VK_SUBOPTIMAL_KHR) g_suboptimal++;
        else if (r == VK_ERROR_OUT_OF_DATE_KHR) sw = 0;
        else VK(r);
        wi_vulkan_surface_presented(g_layer);      // what the driver's client surface present() does
        g_frames++;
    }
    vkDeviceWaitIdle(dev);
    vkDestroySwapchainKHR(dev, sc, NULL);
    return NULL;
}

static uint32_t crc32_of(const uint8_t *p, size_t n) {
    uint32_t crc = ~0u;
    while (n--) { crc ^= *p++; for (int k = 0; k < 8; k++) crc = crc & 1 ? 0xedb88320u ^ (crc >> 1) : crc >> 1; }
    return ~crc;
}

static void spin_main(double seconds) {
    double end = CFAbsoluteTimeGetCurrent() + seconds;
    while (CFAbsoluteTimeGetCurrent() < end) {
        wi_vulkan_sync();
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 1.0 / 60, false);
    }
}

int main(int argc, char **argv) {
    @autoreleasepool {
        const char *lib = argc > 1 ? argv[1] : "libMoltenVK.dylib";
        void *h = dlopen(lib, RTLD_NOW);
        if (!h) { printf("FAIL: dlopen %s: %s\n", lib, dlerror()); return 1; }
        gipa = (PFN_vkGetInstanceProcAddr)dlsym(h, "vkGetInstanceProcAddr");

        // A window, so that presented handlers fire as they do on the phone.
        [NSApplication sharedApplication];
        NSWindow *win = [[NSWindow alloc] initWithContentRect:NSMakeRect(100, 100, 400, 300)
                                                    styleMask:NSWindowStyleMaskTitled backing:NSBackingStoreBuffered defer:NO];
        win.contentView.wantsLayer = YES;
        CALayer *container = [CALayer layer];
        container.geometryFlipped = YES;            // desktop pixels, y down, as on iOS
        container.frame = CGRectMake(0, 0, 400, 300);
        [win.contentView.layer addSublayer:container];
        [win orderFront:nil];
        wi_vulkan_attach((__bridge void *)container);

        g_layer = wi_vulkan_surface_create(0x10020);
        wi_vulkan_surface_update(g_layer, 40, 30, 40 + g_width, 30 + g_height, 1);
        pthread_t t;
        pthread_create(&t, NULL, render_thread, NULL);
        spin_main(2.5);
        unsigned long f1 = g_frames;
        wi_vulkan_stats s = wi_vulkan_get_stats();
        CHECK(f1 >= 60, "frames rendered in 2.5 s: %lu", f1);
        CHECK(s.drawables >= f1 - 3, "drawables taken from the layer: %lu", s.drawables);

        // read-back checksum of a solid B8G8R8A8 image in the clear colour
        size_t px = (size_t)g_width * g_height;
        uint8_t *img = malloc(px * 4);
        for (size_t i = 0; i < px; i++) { img[i * 4] = 51; img[i * 4 + 1] = 204; img[i * 4 + 2] = 0; img[i * 4 + 3] = 255; }
        uint32_t want = crc32_of(img, px * 4);
        free(img);
        if (getenv("WINIOS_VK_READBACK")) {
            CHECK(s.readbacks > 0, "read-backs done: %lu", s.readbacks);
            CHECK(s.last_crc == want, "read-back crc 0x%08x, expected 0x%08x (320x240 of b,g,r 51,204,0)", s.last_crc, want);
        }

        // pause: the rendering thread must stop at its next drawable
        wi_vulkan_set_paused(true);
        spin_main(0.3);
        unsigned long f2 = g_frames;
        spin_main(0.7);
        unsigned long f3 = g_frames;
        s = wi_vulkan_get_stats();
        CHECK(f3 - f2 <= 1 && s.paused_waits >= 1, "paused: %lu frames in 0.7 s, %lu waits", f3 - f2, s.paused_waits);
        wi_vulkan_set_paused(false);
        spin_main(0.5);
        CHECK(g_frames > f3 + 10, "resumed: %lu frames in 0.5 s", g_frames - f3);

        // a window of another process above it: that part is cut out, frames go on
        int parts[2][4] = {{40, 30, 100, 270}, {100, 30, 360, 60}};
        CALayer *layer = (__bridge CALayer *)g_layer;
        wi_vulkan_surface_stack(g_layer, 3, 2, (const int (*)[4])parts);
        unsigned long fc = g_frames;
        spin_main(0.4);
        CGPathRef path = ((CAShapeLayer *)layer.mask).path;
        CHECK(path && layer.zPosition == 3 && CGPathContainsPoint(path, NULL, CGPointMake(10, 200), false) &&
              CGPathContainsPoint(path, NULL, CGPointMake(200, 10), false) && !CGPathContainsPoint(path, NULL, CGPointMake(200, 200), false),
              "partly covered: the layer's mask leaves the covered part out");
        CHECK(!layer.hidden && g_frames > fc + 5, "and frames go on: %lu in 0.4 s", g_frames - fc);
        wi_vulkan_surface_stack(g_layer, 3, 0, NULL);
        spin_main(0.1);
        CHECK(layer.hidden, "completely covered: hidden");
        wi_vulkan_surface_stack(g_layer, 4, -1, NULL);
        spin_main(0.1);
        CHECK(!layer.hidden && !layer.mask, "uncovered: shown without a mask");

        // resize, as the driver reports it: the program recreates its swapchain at the new size
        unsigned long sub0 = g_suboptimal, f4 = g_frames;
        wi_vulkan_surface_update(g_layer, 0, 0, 400, 300, 1);
        g_width = 400; g_height = 300;
        spin_main(1.5);
        CHECK(g_recreated >= 1, "swapchain recreated %lu time(s) after the resize", g_recreated);
        CHECK(g_suboptimal - sub0 <= 5, "VK_SUBOPTIMAL_KHR after the resize: %lu (frames %lu)", g_suboptimal - sub0, g_frames - f4);
        CHECK(g_frames > f4 + 30, "frames after the resize: %lu", g_frames - f4);

        // DPI scaling: the window's client area on the screen (raw pixels) is bigger than the
        // swapchain the program made (virtual pixels, a DPI-unaware program at 200 %). MoltenVK must
        // not report VK_SUBOPTIMAL_KHR for that: Wine decides about sizes.
        unsigned long sub1 = g_suboptimal, f5 = g_frames;
        wi_vulkan_surface_update(g_layer, 0, 0, 800, 600, 1);
        spin_main(1.0);
        CHECK(g_suboptimal - sub1 <= 2, "VK_SUBOPTIMAL_KHR with a 400x300 swapchain shown at 800x600: %lu (frames %lu)",
              g_suboptimal - sub1, g_frames - f5);

        g_phase = 2;
        pthread_join(t, NULL);
        wi_vulkan_surface_destroy(g_layer);
        spin_main(0.1);
        s = wi_vulkan_get_stats();
        CHECK(s.surfaces == 0 && container.sublayers.count == 0, "destroyed: %u surfaces, %lu sublayers", s.surfaces,
              (unsigned long)container.sublayers.count);
        printf("%s: %d failure(s), %lu frames\n", failures ? "FAILED" : "PASSED", failures, g_frames);
        return failures ? 1 : 0;
    }
}
