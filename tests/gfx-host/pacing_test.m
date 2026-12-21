// Mac frame-pacing test of the app's Metal layer host (App/Runtime/wi_vulkan.m) with MoltenVK for
// macOS, presenting the way wined3d's Vulkan swapchain does (dlls/wined3d/swapchain.c,
// wined3d_swapchain_vk_blit): per present, wait for the command buffer that used this semaphore
// slot (image_count presents ago), acquire, copy into the image, submit, present (FIFO).
// docs/m4/frame-pacing.md. Run by tests/gfx-host/pacing.sh.
//
// Environment:
//   PACE_IMAGES=2|3     swapchain minImageCount (wined3d asks for 2 for a D3D9 program with one back buffer)
//   PACE_HZ=35          the program's tick: presents a new frame at most this often, on absolute tick
//                       boundaries (Doom: 35); 0 = as fast as presenting allows (vktri)
//   PACE_SECONDS=4      how long
//   PACE_WORK_MS=0      CPU time per frame before presenting (the game's own work)
//   plus the app's switches (WINIOS_VK_DRAWABLES, WINIOS_VK_FLUSH).
// Output: wi_vulkan's own lines ("[app] vulkan: surface 1 pacing ...") and a summary line
//   "pace: images 2, tick 35 Hz, 119 frames in 4.00 s = 29.8 fps".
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
#define VK(call) do { VkResult r_ = (call); if (r_ < 0) { printf("FAIL: %s = %d\n", #call, r_); exit(1); } } while (0)

static void *g_layer;
static volatile int g_stop;
static volatile unsigned long g_frames;
static int g_width = 1125, g_height = 480;
static double g_t0, g_t1;

static double env_num(const char *name, double def) {
    const char *v = getenv(name);
    return v && *v ? atof(v) : def;
}

static void *render_thread(void *arg) {
    unsigned want_images = (unsigned)env_num("PACE_IMAGES", 2);
    double hz = env_num("PACE_HZ", 35), work = env_num("PACE_WORK_MS", 0) / 1000;
    VkInstance inst;
    const char *exts[] = {"VK_KHR_surface", "VK_EXT_metal_surface"};
    VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_2};
    VkInstanceCreateInfo ici = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app,
                                .enabledExtensionCount = 2, .ppEnabledExtensionNames = exts};
    F(NULL, vkCreateInstance);
    VK(vkCreateInstance(&ici, NULL, &inst));
    F(inst, vkCreateMetalSurfaceEXT); F(inst, vkEnumeratePhysicalDevices); F(inst, vkCreateDevice);
    F(inst, vkGetPhysicalDeviceSurfaceCapabilitiesKHR);
    F(inst, vkGetDeviceQueue); F(inst, vkCreateSwapchainKHR); F(inst, vkGetSwapchainImagesKHR);
    F(inst, vkDestroySwapchainKHR); F(inst, vkAcquireNextImageKHR); F(inst, vkQueuePresentKHR);
    F(inst, vkCreateCommandPool); F(inst, vkAllocateCommandBuffers); F(inst, vkBeginCommandBuffer);
    F(inst, vkEndCommandBuffer); F(inst, vkCmdPipelineBarrier); F(inst, vkCmdClearColorImage);
    F(inst, vkQueueSubmit); F(inst, vkCreateSemaphore); F(inst, vkCreateFence); F(inst, vkWaitForFences);
    F(inst, vkResetFences); F(inst, vkDeviceWaitIdle); F(inst, vkResetCommandBuffer);

    VkMetalSurfaceCreateInfoEXT sci = {.sType = VK_STRUCTURE_TYPE_METAL_SURFACE_CREATE_INFO_EXT,
                                       .pLayer = (__bridge const CAMetalLayer *)g_layer};
    VkSurfaceKHR surface;
    VK(vkCreateMetalSurfaceEXT(inst, &sci, NULL, &surface));
    uint32_t n = 1;
    VkPhysicalDevice pd;
    VK(vkEnumeratePhysicalDevices(inst, &n, &pd));
    float prio = 1;
    VkDeviceQueueCreateInfo qci = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1, .pQueuePriorities = &prio};
    const char *dexts[] = {"VK_KHR_swapchain"};
    VkDeviceCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qci,
                              .enabledExtensionCount = 1, .ppEnabledExtensionNames = dexts};
    VkDevice dev;
    VK(vkCreateDevice(pd, &dci, NULL, &dev));
    VkQueue q;
    vkGetDeviceQueue(dev, 0, 0, &q);

    VkSurfaceCapabilitiesKHR caps;
    VK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(pd, surface, &caps));
    VkSwapchainCreateInfoKHR sc_info = {.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, .surface = surface,
        .minImageCount = want_images, .imageFormat = VK_FORMAT_B8G8R8A8_UNORM, .imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR,
        .imageExtent = {g_width, g_height}, .imageArrayLayers = 1,
        .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
        .preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR, .compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
        .presentMode = VK_PRESENT_MODE_FIFO_KHR, .clipped = VK_TRUE};
    VkSwapchainKHR sc;
    VK(vkCreateSwapchainKHR(dev, &sc_info, NULL, &sc));
    VkImage images[8];
    uint32_t count = 8;
    VK(vkGetSwapchainImagesKHR(dev, sc, &count, images));
    printf("pace: surface caps min %u max %u images; swapchain has %u images, FIFO\n", caps.minImageCount,
           caps.maxImageCount, count);

    // wined3d: one semaphore pair and one command buffer id per swapchain image
    VkCommandPoolCreateInfo pci = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                   .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT};
    VkCommandPool pool;
    VK(vkCreateCommandPool(dev, &pci, NULL, &pool));
    VkCommandBuffer cbs[8];
    VkCommandBufferAllocateInfo cai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool,
                                       .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = count};
    VK(vkAllocateCommandBuffers(dev, &cai, cbs));
    VkSemaphore available[8], presentable[8];
    VkFence fences[8];
    VkSemaphoreCreateInfo semi = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkFenceCreateInfo fci = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = VK_FENCE_CREATE_SIGNALED_BIT};
    for (uint32_t i = 0; i < count; i++) {
        VK(vkCreateSemaphore(dev, &semi, NULL, &available[i]));
        VK(vkCreateSemaphore(dev, &semi, NULL, &presentable[i]));
        VK(vkCreateFence(dev, &fci, NULL, &fences[i]));
    }

    unsigned long current = 0;
    double tick = hz > 0 ? 1 / hz : 0, next_tick = CACurrentMediaTime();
    g_t0 = CACurrentMediaTime();
    while (!g_stop) {
        if (tick > 0) {      // Doom without uncapped frame rate: a new frame only when a tick has passed
            double t = CACurrentMediaTime();
            while (t < next_tick) { usleep((useconds_t)((next_tick - t) * 1e6 > 1000 ? 1000 : (next_tick - t) * 1e6 + 1)); t = CACurrentMediaTime(); }
            while (next_tick <= t) next_tick += tick;
        }
        if (work > 0) { double end = CACurrentMediaTime() + work; while (CACurrentMediaTime() < end) {} }
        uint32_t slot = current++ % count, idx;
        VK(vkWaitForFences(dev, 1, &fences[slot], VK_TRUE, UINT64_MAX));    // wined3d_context_vk_wait_command_buffer
        VK(vkResetFences(dev, 1, &fences[slot]));
        VkResult r = vkAcquireNextImageKHR(dev, sc, UINT64_MAX, available[slot], VK_NULL_HANDLE, &idx);
        if (r < 0) { printf("FAIL: acquire %d\n", r); exit(1); }
        VkCommandBuffer cb = cbs[slot];
        VkCommandBufferBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        VK(vkResetCommandBuffer(cb, 0));
        VK(vkBeginCommandBuffer(cb, &bi));
        VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkImageMemoryBarrier b1 = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = images[idx], .subresourceRange = range};
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b1);
        float c = (float)(current % 60) / 60;
        VkClearColorValue clear = {.float32 = {c, 0.3f, 1 - c, 1}};
        vkCmdClearColorImage(cb, images[idx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &clear, 1, &range);
        VkImageMemoryBarrier b2 = b1;
        b2.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; b2.dstAccessMask = 0;
        b2.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; b2.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, NULL, 0, NULL, 1, &b2);
        VK(vkEndCommandBuffer(cb));
        VkPipelineStageFlags ws = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
        VkSubmitInfo si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .waitSemaphoreCount = 1, .pWaitSemaphores = &available[slot],
            .pWaitDstStageMask = &ws, .commandBufferCount = 1, .pCommandBuffers = &cb, .signalSemaphoreCount = 1,
            .pSignalSemaphores = &presentable[slot]};
        VK(vkQueueSubmit(q, 1, &si, fences[slot]));
        VkPresentInfoKHR pi = {.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .waitSemaphoreCount = 1,
                               .pWaitSemaphores = &presentable[slot], .swapchainCount = 1, .pSwapchains = &sc, .pImageIndices = &idx};
        r = vkQueuePresentKHR(q, &pi);
        if (r < 0) { printf("FAIL: present %d\n", r); exit(1); }
        wi_vulkan_surface_presented(g_layer);
        g_frames++;
    }
    g_t1 = CACurrentMediaTime();
    vkDeviceWaitIdle(dev);
    vkDestroySwapchainKHR(dev, sc, NULL);
    return NULL;
}

int main(int argc, char **argv) {
    @autoreleasepool {
        const char *lib = argc > 1 ? argv[1] : "libMoltenVK.dylib";
        void *h = dlopen(lib, RTLD_NOW);
        if (!h) { printf("FAIL: dlopen %s: %s\n", lib, dlerror()); return 1; }
        gipa = (PFN_vkGetInstanceProcAddr)dlsym(h, "vkGetInstanceProcAddr");

        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        NSWindow *win = [[NSWindow alloc] initWithContentRect:NSMakeRect(60, 60, g_width, g_height)
                                                    styleMask:NSWindowStyleMaskTitled backing:NSBackingStoreBuffered defer:NO];
        win.contentView.wantsLayer = YES;
        CALayer *container = [CALayer layer];
        container.geometryFlipped = YES;
        container.frame = CGRectMake(0, 0, g_width, g_height);
        [win.contentView.layer addSublayer:container];
        [win makeKeyAndOrderFront:nil];
        [NSApp activateIgnoringOtherApps:YES];
        NSScreen *screen = win.screen ?: NSScreen.mainScreen;
        double hz = screen.maximumFramesPerSecond;
        if (getenv("PACE_SCREEN_HZ")) hz = env_num("PACE_SCREEN_HZ", hz);
        wi_vulkan_set_display_rate(hz);
        wi_vulkan_attach((__bridge void *)container);

        g_layer = wi_vulkan_surface_create(0x10020);
        wi_vulkan_surface_update(g_layer, 0, 0, g_width, g_height, 1);
        pthread_t t;
        pthread_create(&t, NULL, render_thread, NULL);
        double end = CFAbsoluteTimeGetCurrent() + env_num("PACE_SECONDS", 4);
        while (CFAbsoluteTimeGetCurrent() < end) {
            wi_vulkan_sync();
            NSEvent *ev;
            while ((ev = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:nil inMode:NSDefaultRunLoopMode dequeue:YES]))
                [NSApp sendEvent:ev];
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, 1.0 / 240, false);
        }
        g_stop = 1;
        pthread_join(t, NULL);
        double secs = g_t1 - g_t0;
        printf("pace: images %s, tick %s Hz, drawables %s, flush %s, screen up to %.0f Hz: %lu frames in %.2f s = %.1f fps\n",
               getenv("PACE_IMAGES") ?: "2", getenv("PACE_HZ") ?: "35", getenv("WINIOS_VK_DRAWABLES") ?: "default",
               getenv("WINIOS_VK_FLUSH") ?: "all", hz, g_frames, secs, g_frames / secs);
        wi_vulkan_surface_destroy(g_layer);
        return 0;
    }
}
