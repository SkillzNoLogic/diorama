/* vkinfo: what the Vulkan driver offers, with the features and extensions that Wine's
 * Direct3D (wined3d's Vulkan renderer), DXVK and VKD3D-Proton depend on.
 * Windows program (vulkan-1.dll); also builds natively for macOS against MoltenVK
 * (tests/pe-gfx/build.sh --mac) to compare. docs/m4/graphics.md.
 * Final line: "[vkinfo] ok, <device>, Vulkan x.y.z, N device extensions" or FAIL. */
#ifdef _WIN32
# define VK_USE_PLATFORM_WIN32_KHR
# include "gfxtest.h"
#else
# include <dlfcn.h>
# include <stdarg.h>
# include <stdio.h>
# include <stdlib.h>
static const char *gfx_name = "vkinfo";
static void out(const char *fmt, ...)
{ va_list ap; va_start(ap, fmt); printf("[%s] ", gfx_name); vprintf(fmt, ap); printf("\n"); va_end(ap); }
static void fail(const char *call, const char *fmt, ...)
{ char m[512]; va_list ap; va_start(ap, fmt); vsnprintf(m, sizeof(m), fmt, ap); va_end(ap); out("FAIL %s: %s", call, m); exit(1); }
#endif
#include <string.h>
#include <vulkan/vulkan.h>

static PFN_vkGetInstanceProcAddr gipa;
#define F(inst, name) PFN_##name name = (PFN_##name)gipa(inst, #name)

static const char *const interesting[] =
{
    /* DXVK 2.x requires (dxvk_adapter.cpp / dxvk_device_info.h of 2.4-2.7) */
    "VK_EXT_robustness2", "VK_KHR_maintenance5", "VK_KHR_pipeline_library", "VK_EXT_extended_dynamic_state3",
    /* DXVK optional, used when present */
    "VK_EXT_transform_feedback", "VK_EXT_graphics_pipeline_library", "VK_EXT_custom_border_color",
    "VK_EXT_depth_clip_enable", "VK_EXT_depth_bias_control", "VK_EXT_conservative_rasterization",
    "VK_EXT_memory_priority", "VK_EXT_non_seamless_cube_map", "VK_EXT_line_rasterization",
    "VK_EXT_multi_draw", "VK_EXT_shader_module_identifier", "VK_EXT_swapchain_maintenance1",
    "VK_EXT_vertex_attribute_divisor", "VK_KHR_vertex_attribute_divisor", "VK_EXT_attachment_feedback_loop_layout",
    "VK_KHR_present_id", "VK_KHR_present_wait", "VK_EXT_fragment_shader_interlock", "VK_EXT_shader_stencil_export",
    "VK_EXT_4444_formats", "VK_KHR_maintenance6", "VK_EXT_descriptor_buffer", "VK_KHR_load_store_op_none",
    "VK_EXT_extended_dynamic_state", "VK_EXT_extended_dynamic_state2",
    /* VKD3D-Proton (D3D12) */
    "VK_EXT_mutable_descriptor_type", "VK_VALVE_mutable_descriptor_type", "VK_KHR_buffer_device_address",
    "VK_EXT_shader_demote_to_helper_invocation", "VK_KHR_draw_indirect_count", "VK_EXT_image_view_min_lod",
    "VK_KHR_fragment_shader_barycentric", "VK_EXT_mesh_shader", "VK_KHR_ray_tracing_pipeline",
    "VK_KHR_timeline_semaphore", "VK_KHR_dynamic_rendering", "VK_KHR_synchronization2", "VK_EXT_sampler_filter_minmax",
    "VK_KHR_shader_float_controls", "VK_EXT_subgroup_size_control", "VK_KHR_shader_integer_dot_product",
    /* wined3d's Vulkan renderer */
    "VK_KHR_maintenance1", "VK_KHR_shader_draw_parameters", "VK_KHR_sampler_mirror_clamp_to_edge",
    "VK_EXT_host_query_reset", "VK_KHR_swapchain", "VK_EXT_portability_subset" /* MoltenVK: not fully conformant */,
};

static int has_ext(const VkExtensionProperties *e, uint32_t n, const char *name)
{
    for (uint32_t i = 0; i < n; i++) if (!strcmp(e[i].extensionName, name)) return 1;
    return 0;
}

int main(int argc, char **argv)
{
    VkInstance inst;
    VkResult r;
#ifdef _WIN32
    HMODULE lib = LoadLibraryA("vulkan-1.dll");
    gfx_name = "vkinfo";
    if (!lib) fail("LoadLibrary(vulkan-1.dll)", "error %lu", GetLastError());
    gipa = (PFN_vkGetInstanceProcAddr)GetProcAddress(lib, "vkGetInstanceProcAddr");
#else
    void *lib = dlopen(argc > 1 ? argv[1] : "libMoltenVK.dylib", RTLD_NOW);
    if (!lib) fail("dlopen", "%s", dlerror());
    gipa = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vkGetInstanceProcAddr");
#endif
    if (!gipa) fail("vkGetInstanceProcAddr", "not exported");

    F(NULL, vkEnumerateInstanceExtensionProperties);
    F(NULL, vkEnumerateInstanceVersion);
    F(NULL, vkCreateInstance);
    uint32_t iver = VK_API_VERSION_1_0, nie = 0;
    if (vkEnumerateInstanceVersion) vkEnumerateInstanceVersion(&iver);
    vkEnumerateInstanceExtensionProperties(NULL, &nie, NULL);
    VkExtensionProperties *ie = calloc(nie + 1, sizeof(*ie));
    vkEnumerateInstanceExtensionProperties(NULL, &nie, ie);
    out("instance: Vulkan %u.%u.%u, %u extensions", VK_API_VERSION_MAJOR(iver), VK_API_VERSION_MINOR(iver),
        VK_API_VERSION_PATCH(iver), nie);
    {
        char line[1024] = "";
        for (uint32_t i = 0; i < nie; i++)
        {
            if (strlen(line) + strlen(ie[i].extensionName) + 2 > 200) { out("  %s", line); line[0] = 0; }
            strcat(line, ie[i].extensionName); strcat(line, " ");
        }
        if (line[0]) out("  %s", line);
    }

    const char *want[4];
    uint32_t nwant = 0;
    if (has_ext(ie, nie, "VK_KHR_get_physical_device_properties2")) want[nwant++] = "VK_KHR_get_physical_device_properties2";
    if (has_ext(ie, nie, "VK_KHR_portability_enumeration")) want[nwant++] = "VK_KHR_portability_enumeration";
    VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "vkinfo",
                             .apiVersion = iver >= VK_MAKE_API_VERSION(0, 1, 4, 0) ? VK_MAKE_API_VERSION(0, 1, 4, 0) : iver};
    VkInstanceCreateInfo ici = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app,
                                .enabledExtensionCount = nwant, .ppEnabledExtensionNames = want};
    if (has_ext(ie, nie, "VK_KHR_portability_enumeration")) ici.flags |= 1; /* ENUMERATE_PORTABILITY */
    if ((r = vkCreateInstance(&ici, NULL, &inst))) fail("vkCreateInstance", "VkResult %d", r);

    F(inst, vkEnumeratePhysicalDevices);
    F(inst, vkGetPhysicalDeviceProperties2);
    F(inst, vkGetPhysicalDeviceFeatures2);
    F(inst, vkEnumerateDeviceExtensionProperties);
    F(inst, vkGetPhysicalDeviceMemoryProperties);
    F(inst, vkGetPhysicalDeviceFormatProperties);
    if (!vkGetPhysicalDeviceProperties2 || !vkGetPhysicalDeviceFeatures2) fail("vkGetPhysicalDeviceProperties2", "missing");
    uint32_t npd = 0;
    if ((r = vkEnumeratePhysicalDevices(inst, &npd, NULL)) || !npd) fail("vkEnumeratePhysicalDevices", "VkResult %d, %u devices", r, npd);
    VkPhysicalDevice pds[4];
    if (npd > 4) npd = 4;
    vkEnumeratePhysicalDevices(inst, &npd, pds);
    char summary[300] = "";

    for (uint32_t d = 0; d < npd; d++)
    {
        VkPhysicalDeviceDriverProperties drv = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
        VkPhysicalDeviceProperties2 p2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &drv};
        vkGetPhysicalDeviceProperties2(pds[d], &p2);
        VkPhysicalDeviceProperties *p = &p2.properties;
        out("device %u: %s, Vulkan %u.%u.%u, driver %s %s, vendor %#x device %#x, type %d", d, p->deviceName,
            VK_API_VERSION_MAJOR(p->apiVersion), VK_API_VERSION_MINOR(p->apiVersion), VK_API_VERSION_PATCH(p->apiVersion),
            drv.driverName, drv.driverInfo, p->vendorID, p->deviceID, p->deviceType);
        out("  limits: maxImageDimension2D %u, maxBoundDescriptorSets %u, maxPerStageDescriptorSamplers %u, "
            "maxPerStageDescriptorSampledImages %u, maxPerStageDescriptorUniformBuffers %u, maxVertexInputAttributes %u, "
            "maxColorAttachments %u, maxComputeSharedMemorySize %u, maxSamplerAnisotropy %.0f",
            p->limits.maxImageDimension2D, p->limits.maxBoundDescriptorSets, p->limits.maxPerStageDescriptorSamplers,
            p->limits.maxPerStageDescriptorSampledImages, p->limits.maxPerStageDescriptorUniformBuffers,
            p->limits.maxVertexInputAttributes, p->limits.maxColorAttachments, p->limits.maxComputeSharedMemorySize,
            p->limits.maxSamplerAnisotropy);

        VkPhysicalDeviceVulkan13Features f13 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
        VkPhysicalDeviceVulkan12Features f12 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, .pNext = &f13};
        VkPhysicalDeviceVulkan11Features f11 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, .pNext = &f12};
        VkPhysicalDeviceRobustness2FeaturesEXT rob = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT, .pNext = &f11};
        VkPhysicalDeviceTransformFeedbackFeaturesEXT xfb = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_FEATURES_EXT, .pNext = &rob};
        VkPhysicalDeviceFeatures2 f2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &xfb};
        int v13 = p->apiVersion >= VK_MAKE_API_VERSION(0, 1, 3, 0), v12 = p->apiVersion >= VK_MAKE_API_VERSION(0, 1, 2, 0);
        if (!v13) f12.pNext = NULL;
        if (!v12) rob.pNext = NULL;
        vkGetPhysicalDeviceFeatures2(pds[d], &f2);
        VkPhysicalDeviceFeatures *f = &f2.features;
#define B(x) (x) ? "yes" : "NO"
        out("  core features: geometryShader %s, tessellationShader %s, robustBufferAccess %s, depthClamp %s, depthBiasClamp %s, "
            "fillModeNonSolid %s, dualSrcBlend %s, logicOp %s, independentBlend %s, multiDrawIndirect %s, drawIndirectFirstInstance %s",
            B(f->geometryShader), B(f->tessellationShader), B(f->robustBufferAccess), B(f->depthClamp), B(f->depthBiasClamp),
            B(f->fillModeNonSolid), B(f->dualSrcBlend), B(f->logicOp), B(f->independentBlend), B(f->multiDrawIndirect),
            B(f->drawIndirectFirstInstance));
        out("  core features: textureCompressionBC %s, occlusionQueryPrecise %s, pipelineStatisticsQuery %s, imageCubeArray %s, "
            "sampleRateShading %s, shaderClipDistance %s, shaderCullDistance %s, shaderFloat64 %s, shaderInt64 %s, shaderInt16 %s, "
            "vertexPipelineStoresAndAtomics %s, fragmentStoresAndAtomics %s, shaderStorageImageWriteWithoutFormat %s, "
            "shaderStorageImageReadWithoutFormat %s, variableMultisampleRate %s, samplerAnisotropy %s, depthBounds %s, wideLines %s",
            B(f->textureCompressionBC), B(f->occlusionQueryPrecise), B(f->pipelineStatisticsQuery), B(f->imageCubeArray),
            B(f->sampleRateShading), B(f->shaderClipDistance), B(f->shaderCullDistance), B(f->shaderFloat64), B(f->shaderInt64),
            B(f->shaderInt16), B(f->vertexPipelineStoresAndAtomics), B(f->fragmentStoresAndAtomics),
            B(f->shaderStorageImageWriteWithoutFormat), B(f->shaderStorageImageReadWithoutFormat), B(f->variableMultisampleRate),
            B(f->samplerAnisotropy), B(f->depthBounds), B(f->wideLines));
        if (v12)
            out("  1.2 features: timelineSemaphore %s, descriptorIndexing %s, bufferDeviceAddress %s, shaderFloat16 %s, "
                "samplerFilterMinmax %s, scalarBlockLayout %s, hostQueryReset %s, vulkanMemoryModel %s, "
                "descriptorBindingPartiallyBound %s, runtimeDescriptorArray %s; 1.1: shaderDrawParameters %s",
                B(f12.timelineSemaphore), B(f12.descriptorIndexing), B(f12.bufferDeviceAddress), B(f12.shaderFloat16),
                B(f12.samplerFilterMinmax), B(f12.scalarBlockLayout), B(f12.hostQueryReset), B(f12.vulkanMemoryModel),
                B(f12.descriptorBindingPartiallyBound), B(f12.runtimeDescriptorArray), B(f11.shaderDrawParameters));
        if (v13)
            out("  1.3 features: dynamicRendering %s, synchronization2 %s, maintenance4 %s, shaderDemoteToHelperInvocation %s, "
                "robustImageAccess %s, pipelineCreationCacheControl %s, shaderIntegerDotProduct %s",
                B(f13.dynamicRendering), B(f13.synchronization2), B(f13.maintenance4), B(f13.shaderDemoteToHelperInvocation),
                B(f13.robustImageAccess), B(f13.pipelineCreationCacheControl), B(f13.shaderIntegerDotProduct));

        uint32_t nde = 0;
        vkEnumerateDeviceExtensionProperties(pds[d], NULL, &nde, NULL);
        VkExtensionProperties *de = calloc(nde + 1, sizeof(*de));
        vkEnumerateDeviceExtensionProperties(pds[d], NULL, &nde, de);
        out("  robustness2: robustBufferAccess2 %s, robustImageAccess2 %s, nullDescriptor %s; transformFeedback %s, geometryStreams %s",
            B(rob.robustBufferAccess2), B(rob.robustImageAccess2), B(rob.nullDescriptor), B(xfb.transformFeedback),
            B(xfb.geometryStreams));
        {
            char line[1024] = "";
            out("  extensions used by D3D layers (present / MISSING):");
            for (size_t i = 0; i < sizeof(interesting) / sizeof(interesting[0]); i++)
            {
                char item[96];
                snprintf(item, sizeof(item), "%s %s, ", interesting[i], has_ext(de, nde, interesting[i]) ? "yes" : "MISSING");
                if (strlen(line) + strlen(item) > 200) { out("    %s", line); line[0] = 0; }
                strcat(line, item);
            }
            if (line[0]) out("    %s", line);
        }
        {
            char line[1024] = "";
            out("  all %u device extensions:", nde);
            for (uint32_t i = 0; i < nde; i++)
            {
                if (strlen(line) + strlen(de[i].extensionName) + 2 > 200) { out("    %s", line); line[0] = 0; }
                strcat(line, de[i].extensionName); strcat(line, " ");
            }
            if (line[0]) out("    %s", line);
        }
        VkPhysicalDeviceMemoryProperties mem;
        vkGetPhysicalDeviceMemoryProperties(pds[d], &mem);
        for (uint32_t h = 0; h < mem.memoryHeapCount; h++)
            out("  memory heap %u: %llu MB%s", h, (unsigned long long)(mem.memoryHeaps[h].size >> 20),
                mem.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT ? ", device local" : "");
        {
            static const struct { VkFormat f; const char *n; } fmts[] = {
                {VK_FORMAT_BC1_RGBA_UNORM_BLOCK, "BC1"}, {VK_FORMAT_BC3_UNORM_BLOCK, "BC3"}, {VK_FORMAT_BC7_UNORM_BLOCK, "BC7"},
                {VK_FORMAT_D24_UNORM_S8_UINT, "D24S8"}, {VK_FORMAT_D32_SFLOAT_S8_UINT, "D32S8"}, {VK_FORMAT_B8G8R8A8_UNORM, "BGRA8"},
                {VK_FORMAT_R16G16B16A16_SFLOAT, "RGBA16F"}, {VK_FORMAT_B5G6R5_UNORM_PACK16, "B5G6R5"}, {VK_FORMAT_A8B8G8R8_UNORM_PACK32, "ABGR8"},
            };
            char line[512] = "";
            for (size_t i = 0; i < sizeof(fmts) / sizeof(fmts[0]); i++)
            {
                VkFormatProperties fp;
                char item[64];
                vkGetPhysicalDeviceFormatProperties(pds[d], fmts[i].f, &fp);
                snprintf(item, sizeof(item), "%s %s, ", fmts[i].n,
                         fp.optimalTilingFeatures & (VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) ? "yes" : "NO");
                strcat(line, item);
            }
            out("  formats (sampled or depth): %s", line);
        }
        if (!d) snprintf(summary, sizeof(summary), "%s, Vulkan %u.%u.%u, %u device extensions", p->deviceName,
                         VK_API_VERSION_MAJOR(p->apiVersion), VK_API_VERSION_MINOR(p->apiVersion),
                         VK_API_VERSION_PATCH(p->apiVersion), nde);
        free(de);
    }
    out("ok, %s", summary);
    return 0;
}
