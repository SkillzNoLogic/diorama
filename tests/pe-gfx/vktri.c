/* vktri: a spinning triangle drawn with Vulkan (vulkan-1.dll -> winevulkan -> win32u ->
 * MoltenVK on a Metal layer of the app). "[vktri] frame N, X fps" every 60 frames; exits after
 * GFX_FRAMES frames (default 300) with "[vktri] ok, N frames, X fps" or the failing call.
 * Shaders: shaders/vktri.{vert,frag} (glslc output committed as .inc). docs/m4/graphics.md.
 * GFX_EARLY=1: create the Vulkan instance and enumerate devices before the window exists. */
#define VK_USE_PLATFORM_WIN32_KHR
#include "gfxtest.h"
#include <math.h>
#include <string.h>
#include <vulkan/vulkan.h>

static const uint32_t vert_spv[] = {
#include "shaders/vktri.vert.inc"
};
static const uint32_t frag_spv[] = {
#include "shaders/vktri.frag.inc"
};

static PFN_vkGetInstanceProcAddr gipa;
#define F(inst, name) PFN_##name name = (PFN_##name)gipa(inst, #name)
#define VK(call) do { VkResult r_ = (call); if (r_ < 0) fail(#call, "VkResult %d", r_); } while (0)

#define MAX_IMAGES 8

int main(void)
{
    gfx_name = "vktri";
    int frames = gfx_frames();
    HMODULE lib = LoadLibraryA("vulkan-1.dll");
    if (!lib) fail("LoadLibrary(vulkan-1.dll)", "error %lu", GetLastError());
    gipa = (PFN_vkGetInstanceProcAddr)GetProcAddress(lib, "vkGetInstanceProcAddr");

    int early = gfx_early();
    HWND hwnd = early ? NULL : gfx_window("vktri", 640, 480);

    F(NULL, vkCreateInstance);
    const char *iexts[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WIN32_SURFACE_EXTENSION_NAME};
    VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "vktri", .apiVersion = VK_API_VERSION_1_1};
    VkInstanceCreateInfo ici = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app,
                                .enabledExtensionCount = 2, .ppEnabledExtensionNames = iexts};
    VkInstance inst;
    VK(vkCreateInstance(&ici, NULL, &inst));
    if (early)
    {
        PFN_vkEnumeratePhysicalDevices enum_devices = (PFN_vkEnumeratePhysicalDevices)gipa(inst, "vkEnumeratePhysicalDevices");
        uint32_t count = 0;
        VK(enum_devices(inst, &count, NULL));
        out("early: Vulkan instance and %u device(s) before any window", count);
        hwnd = gfx_window("vktri", 640, 480);
    }
    F(inst, vkCreateWin32SurfaceKHR); F(inst, vkEnumeratePhysicalDevices); F(inst, vkGetPhysicalDeviceProperties);
    F(inst, vkGetPhysicalDeviceQueueFamilyProperties); F(inst, vkGetPhysicalDeviceSurfaceSupportKHR);
    F(inst, vkGetPhysicalDeviceSurfaceCapabilitiesKHR); F(inst, vkGetPhysicalDeviceSurfaceFormatsKHR);
    F(inst, vkCreateDevice); F(inst, vkGetDeviceProcAddr);

    VkWin32SurfaceCreateInfoKHR sci = {.sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR,
                                       .hinstance = GetModuleHandleA(NULL), .hwnd = hwnd};
    VkSurfaceKHR surface;
    VK(vkCreateWin32SurfaceKHR(inst, &sci, NULL, &surface));

    uint32_t n = 1;
    VkPhysicalDevice pd;
    VkResult r = vkEnumeratePhysicalDevices(inst, &n, &pd);
    if (r < 0 || !n) fail("vkEnumeratePhysicalDevices", "VkResult %d, %u devices", r, n);
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(pd, &props);
    out("device: %s, Vulkan %u.%u.%u", props.deviceName, VK_API_VERSION_MAJOR(props.apiVersion),
        VK_API_VERSION_MINOR(props.apiVersion), VK_API_VERSION_PATCH(props.apiVersion));

    uint32_t nq = 0, qf = ~0u;
    VkQueueFamilyProperties qfp[16];
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, NULL);
    if (nq > 16) nq = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, qfp);
    for (uint32_t i = 0; i < nq && qf == ~0u; i++)
    {
        VkBool32 present = VK_FALSE;
        vkGetPhysicalDeviceSurfaceSupportKHR(pd, i, surface, &present);
        if ((qfp[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && present) qf = i;
    }
    if (qf == ~0u) fail("vkGetPhysicalDeviceSurfaceSupportKHR", "no graphics queue can present");

    float prio = 1;
    VkDeviceQueueCreateInfo qci = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = qf,
                                   .queueCount = 1, .pQueuePriorities = &prio};
    const char *dexts[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    VkDeviceCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qci,
                              .enabledExtensionCount = 1, .ppEnabledExtensionNames = dexts};
    VkDevice dev;
    VK(vkCreateDevice(pd, &dci, NULL, &dev));
#define D(name) PFN_##name name = (PFN_##name)vkGetDeviceProcAddr(dev, #name)
    D(vkGetDeviceQueue); D(vkCreateSwapchainKHR); D(vkDestroySwapchainKHR); D(vkGetSwapchainImagesKHR);
    D(vkAcquireNextImageKHR); D(vkQueuePresentKHR); D(vkCreateImageView); D(vkDestroyImageView);
    D(vkCreateRenderPass); D(vkCreateFramebuffer); D(vkDestroyFramebuffer); D(vkCreateShaderModule);
    D(vkCreatePipelineLayout); D(vkCreateGraphicsPipelines); D(vkCreateCommandPool); D(vkAllocateCommandBuffers);
    D(vkBeginCommandBuffer); D(vkEndCommandBuffer); D(vkCmdBeginRenderPass); D(vkCmdEndRenderPass);
    D(vkCmdBindPipeline); D(vkCmdDraw); D(vkCmdPushConstants); D(vkCmdSetViewport); D(vkCmdSetScissor);
    D(vkQueueSubmit); D(vkCreateSemaphore); D(vkCreateFence); D(vkWaitForFences); D(vkResetFences);
    D(vkDeviceWaitIdle); D(vkResetCommandBuffer);
    VkQueue queue;
    vkGetDeviceQueue(dev, qf, 0, &queue);

    /* surface format: BGRA8 if offered */
    uint32_t nf = 0;
    VkSurfaceFormatKHR fmts[32], fmt;
    vkGetPhysicalDeviceSurfaceFormatsKHR(pd, surface, &nf, NULL);
    if (nf > 32) nf = 32;
    VK(vkGetPhysicalDeviceSurfaceFormatsKHR(pd, surface, &nf, fmts));
    if (!nf) fail("vkGetPhysicalDeviceSurfaceFormatsKHR", "no formats");
    fmt = fmts[0];
    for (uint32_t i = 0; i < nf; i++) if (fmts[i].format == VK_FORMAT_B8G8R8A8_UNORM) fmt = fmts[i];

    VkAttachmentDescription att = {.format = fmt.format, .samples = VK_SAMPLE_COUNT_1_BIT, .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
        .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE, .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        .finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR};
    VkAttachmentReference ref = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sub = {.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS, .colorAttachmentCount = 1, .pColorAttachments = &ref};
    VkSubpassDependency dep = {.srcSubpass = VK_SUBPASS_EXTERNAL, .dstSubpass = 0,
        .srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, .dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT};
    VkRenderPassCreateInfo rpci = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .attachmentCount = 1, .pAttachments = &att,
                                   .subpassCount = 1, .pSubpasses = &sub, .dependencyCount = 1, .pDependencies = &dep};
    VkRenderPass rp;
    VK(vkCreateRenderPass(dev, &rpci, NULL, &rp));

    VkShaderModuleCreateInfo smci = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof(vert_spv), .pCode = vert_spv};
    VkShaderModule vs, fs;
    VK(vkCreateShaderModule(dev, &smci, NULL, &vs));
    smci.codeSize = sizeof(frag_spv); smci.pCode = frag_spv;
    VK(vkCreateShaderModule(dev, &smci, NULL, &fs));
    VkPushConstantRange pcr = {VK_SHADER_STAGE_VERTEX_BIT, 0, 2 * sizeof(float)};
    VkPipelineLayoutCreateInfo plci = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .pushConstantRangeCount = 1, .pPushConstantRanges = &pcr};
    VkPipelineLayout pl;
    VK(vkCreatePipelineLayout(dev, &plci, NULL, &pl));
    VkPipelineShaderStageCreateInfo stages[2] = {
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vs, .pName = "main"},
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fs, .pName = "main"}};
    VkPipelineVertexInputStateCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                 .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkPipelineViewportStateCreateInfo vps = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
    VkPipelineRasterizationStateCreateInfo rs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE, .frontFace = VK_FRONT_FACE_CLOCKWISE, .lineWidth = 1};
    VkPipelineMultisampleStateCreateInfo ms = {.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                               .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    VkPipelineColorBlendAttachmentState cba = {.colorWriteMask = 0xf};
    VkPipelineColorBlendStateCreateInfo cb = {.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1, .pAttachments = &cba};
    VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo ds = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2, .pDynamicStates = dyn};
    VkGraphicsPipelineCreateInfo gpci = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .stageCount = 2, .pStages = stages,
        .pVertexInputState = &vi, .pInputAssemblyState = &ia, .pViewportState = &vps, .pRasterizationState = &rs,
        .pMultisampleState = &ms, .pColorBlendState = &cb, .pDynamicState = &ds, .layout = pl, .renderPass = rp};
    VkPipeline pipe;
    double t0 = gfx_now();
    VK(vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gpci, NULL, &pipe));
    out("pipeline created in %.0f ms", (gfx_now() - t0) * 1000);

    VkCommandPoolCreateInfo cpci = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                    .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = qf};
    VkCommandPool pool;
    VK(vkCreateCommandPool(dev, &cpci, NULL, &pool));
    VkCommandBufferAllocateInfo cbai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool,
                                        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    VkCommandBuffer cmd;
    VK(vkAllocateCommandBuffers(dev, &cbai, &cmd));
    VkSemaphoreCreateInfo semci = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkSemaphore acquired, rendered;
    VK(vkCreateSemaphore(dev, &semci, NULL, &acquired));
    VK(vkCreateSemaphore(dev, &semci, NULL, &rendered));
    VkFenceCreateInfo fci = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = VK_FENCE_CREATE_SIGNALED_BIT};
    VkFence fence;
    VK(vkCreateFence(dev, &fci, NULL, &fence));

    VkSwapchainKHR sc = VK_NULL_HANDLE;
    VkImage images[MAX_IMAGES];
    VkImageView views[MAX_IMAGES];
    VkFramebuffer fbs[MAX_IMAGES];
    uint32_t nimg = 0;
    VkExtent2D extent = {0, 0};
    int need_swapchain = 1, recreated = 0, suboptimal = 0;
    struct gfx_counter counter = {0};

    while (counter.frames < frames && !gfx_closed)
    {
        gfx_pump();
        if (need_swapchain || gfx_resized)
        {
            VkSurfaceCapabilitiesKHR caps;
            vkDeviceWaitIdle(dev);
            VK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(pd, surface, &caps));
            gfx_resized = 0;
            if (!caps.currentExtent.width || !caps.currentExtent.height) { Sleep(16); continue; }   /* minimized */
            for (uint32_t i = 0; i < nimg; i++) { vkDestroyFramebuffer(dev, fbs[i], NULL); vkDestroyImageView(dev, views[i], NULL); }
            extent = caps.currentExtent;
            VkSwapchainCreateInfoKHR swci = {.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, .surface = surface,
                .minImageCount = caps.minImageCount + 1 > caps.maxImageCount && caps.maxImageCount ? caps.maxImageCount : caps.minImageCount + 1,
                .imageFormat = fmt.format, .imageColorSpace = fmt.colorSpace, .imageExtent = extent, .imageArrayLayers = 1,
                .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, .preTransform = caps.currentTransform,
                .compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, .presentMode = VK_PRESENT_MODE_FIFO_KHR,
                .clipped = VK_TRUE, .oldSwapchain = sc};
            VkSwapchainKHR old = sc;
            VK(vkCreateSwapchainKHR(dev, &swci, NULL, &sc));
            if (old) { vkDestroySwapchainKHR(dev, old, NULL); recreated++; }
            nimg = MAX_IMAGES;
            VK(vkGetSwapchainImagesKHR(dev, sc, &nimg, images));
            for (uint32_t i = 0; i < nimg; i++)
            {
                VkImageViewCreateInfo ivci = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = images[i],
                    .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = fmt.format,
                    .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
                VK(vkCreateImageView(dev, &ivci, NULL, &views[i]));
                VkFramebufferCreateInfo fbci = {.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = rp,
                    .attachmentCount = 1, .pAttachments = &views[i], .width = extent.width, .height = extent.height, .layers = 1};
                VK(vkCreateFramebuffer(dev, &fbci, NULL, &fbs[i]));
            }
            out("swapchain %ux%u, %u images, format %d%s", extent.width, extent.height, nimg, fmt.format,
                recreated ? " (recreated)" : "");
            need_swapchain = 0;
        }

        uint32_t idx;
        VK(vkWaitForFences(dev, 1, &fence, VK_TRUE, UINT64_MAX));
        r = vkAcquireNextImageKHR(dev, sc, UINT64_MAX, acquired, VK_NULL_HANDLE, &idx);
        if (r == VK_ERROR_OUT_OF_DATE_KHR) { need_swapchain = 1; continue; }
        if (r < 0) fail("vkAcquireNextImageKHR", "VkResult %d", r);
        if (r == VK_SUBOPTIMAL_KHR) suboptimal++;
        VK(vkResetFences(dev, 1, &fence));

        VK(vkResetCommandBuffer(cmd, 0));
        VkCommandBufferBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        VK(vkBeginCommandBuffer(cmd, &bi));
        VkClearValue clear = {.color = {.float32 = {0.05f, 0.05f, 0.12f, 1.0f}}};
        VkRenderPassBeginInfo rpbi = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = rp, .framebuffer = fbs[idx],
                                      .renderArea = {{0, 0}, extent}, .clearValueCount = 1, .pClearValues = &clear};
        vkCmdBeginRenderPass(cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
        VkViewport vp = {0, 0, (float)extent.width, (float)extent.height, 0, 1};
        VkRect2D scissor = {{0, 0}, extent};
        vkCmdSetViewport(cmd, 0, 1, &vp);
        vkCmdSetScissor(cmd, 0, 1, &scissor);
        float pc[2] = {counter.frames * 0.05f, (float)extent.width / (float)extent.height};
        vkCmdPushConstants(cmd, pl, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(pc), pc);
        vkCmdDraw(cmd, 3, 1, 0, 0);
        vkCmdEndRenderPass(cmd);
        VK(vkEndCommandBuffer(cmd));
        VkPipelineStageFlags wait = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        VkSubmitInfo si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .waitSemaphoreCount = 1, .pWaitSemaphores = &acquired,
            .pWaitDstStageMask = &wait, .commandBufferCount = 1, .pCommandBuffers = &cmd,
            .signalSemaphoreCount = 1, .pSignalSemaphores = &rendered};
        VK(vkQueueSubmit(queue, 1, &si, fence));
        VkPresentInfoKHR pi = {.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .waitSemaphoreCount = 1, .pWaitSemaphores = &rendered,
                               .swapchainCount = 1, .pSwapchains = &sc, .pImageIndices = &idx};
        r = vkQueuePresentKHR(queue, &pi);
        if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR) { need_swapchain = 1; suboptimal++; }
        else if (r < 0) fail("vkQueuePresentKHR", "VkResult %d", r);
        gfx_frame_done(&counter);
    }
    vkDeviceWaitIdle(dev);
    if (recreated || suboptimal) out("swapchain recreated %d time(s), %d suboptimal/out-of-date results", recreated, suboptimal);
    gfx_finish(&counter);
    return 0;
}
