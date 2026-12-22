/* A Windows program that starts other processes, for docs/m5/multiprocess.md (MP-3).
 *
 *   multiproc.exe [console|gui|all|stress|leftover] [fast]
 *
 * One line per check, "[multiproc] PASS <what>" or "[multiproc] FAIL <what>", then a summary.
 * console: pipes, handles, exit codes, TerminateProcess, a crash, a grandchild, many processes.
 * gui:     the parent and a child with windows on one desktop: clicks and keys, Vulkan in both,
 *          sound in both; then a window of a child that outlives the parent.
 * stress:  20 children (not part of all) that draw and play and are terminated at any moment, while
 *          the parent draws all the time.
 * leftover: ends and leaves a child without a window behind; the app has to deal with that.
 * The part can also come from the environment, MULTIPROC_PART.
 * fast:    shorter phases (the Mac test). The other arguments are roles of the children. */
#define COBJMACROS
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define VK_USE_PLATFORM_WIN32_KHR
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

static int passed, failed, fast;
static char self[MAX_PATH];
static const char *who = "parent";

static void say(const char *fmt, ...)
{
    char line[512];
    va_list ap;
    int n = snprintf(line, sizeof(line), "[multiproc] ");
    va_start(ap, fmt);
    n += vsnprintf(line + n, sizeof(line) - n - 2, fmt, ap);
    va_end(ap);
    if (n > (int)sizeof(line) - 2) n = sizeof(line) - 2;
    line[n++] = '\n';
    fwrite(line, 1, n, stdout);
    fflush(stdout);
}

static int check(int ok, const char *fmt, ...)
{
    char text[400];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    if (ok) passed++; else failed++;
    say("%s %s", ok ? "PASS" : "FAIL", text);
    return ok;
}

/* CreateProcess of this program in a role; returns the process handle or NULL */
static HANDLE start(const char *args, STARTUPINFOA *si, BOOL inherit, const char *dir, void *env, DWORD *pid)
{
    STARTUPINFOA none = { sizeof(none) };
    PROCESS_INFORMATION pi;
    char cmd[600];

    snprintf(cmd, sizeof(cmd), "\"%s\" %s", self, args);
    if (!CreateProcessA(NULL, cmd, NULL, NULL, inherit, 0, env, dir, si ? si : &none, &pi)) return NULL;
    CloseHandle(pi.hThread);
    if (pid) *pid = pi.dwProcessId;
    return pi.hProcess;
}

static DWORD exit_code(HANDLE process, DWORD timeout)
{
    DWORD code = 0xdeadbeef;
    if (!process) return code;
    if (WaitForSingleObject(process, timeout)) return 0xdeadbeef;
    GetExitCodeProcess(process, &code);
    CloseHandle(process);
    return code;
}

/* what both processes see */
struct shared
{
    LONG ping, pong;
    LONG turns[2];
    HWND hwnd[2];
    LONG clicks[2], keys[2];
    LONG frames[2], vk_result[2], vk_done[2];
    LONG sound_ms[2], sound_result[2], sound_done[2];
};
static struct shared *shared;

static struct shared *map_shared(int create)
{
    HANDLE map = create ? CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, sizeof(struct shared), "multiproc-shared")
                        : OpenFileMappingA(FILE_MAP_ALL_ACCESS, FALSE, "multiproc-shared");
    return map ? MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, 0) : NULL;
}

static int wait_for(volatile LONG *value, LONG at_least, DWORD timeout)
{
    DWORD t0 = GetTickCount();
    while (*value < at_least) { if (GetTickCount() - t0 > timeout) return 0; Sleep(5); }
    return 1;
}

/* ---- console part ---- */

static unsigned work(unsigned seed, int rounds)
{
    while (rounds--) seed = seed * 1664525 + 1013904223 + (seed >> 7);
    return seed;
}

static int read_line(HANDLE pipe, char *buf, DWORD size)
{
    DWORD n, len = 0;
    while (len < size - 1 && ReadFile(pipe, buf + len, 1, &n, NULL) && n) if (buf[len++] == '\n') break;
    buf[len] = 0;
    while (len && (buf[len - 1] == '\n' || buf[len - 1] == '\r')) buf[--len] = 0;
    return len;
}

static void console_part(void)
{
    SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
    STARTUPINFOA si = { sizeof(si) };
    HANDLE in_r, in_w, out_r, out_w, yes, no, h, mutex, event, list[64];
    char args[200], line[400], expect[200], temp[MAX_PATH];
    DWORD n, pid = 0, code, t0;
    int i, ok;

    /* pipes and handles; both alive */
    CreatePipe(&in_r, &in_w, &sa, 0);
    CreatePipe(&out_r, &out_w, &sa, 0);
    SetHandleInformation(in_w, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
    yes = CreateEventA(&sa, TRUE, FALSE, NULL);
    no = CreateEventA(NULL, TRUE, FALSE, NULL);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = in_r;
    si.hStdOutput = out_w;
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    snprintf(args, sizeof(args), "child:pipe %Iu %Iu", (SIZE_T)yes, (SIZE_T)no);
    h = start(args, &si, TRUE, NULL, NULL, &pid);
    CloseHandle(in_r);
    CloseHandle(out_w);
    if (check(h != NULL, "CreateProcess (error %lu)", h ? 0 : GetLastError()))
    {
        read_line(out_r, line, sizeof(line));
        snprintf(expect, sizeof(expect), "hello from %lu", pid);
        check(!strcmp(line, expect), "child's output through a pipe: \"%s\"", line);
        check(WaitForSingleObject(h, 0) == WAIT_TIMEOUT, "parent and child run at the same time");
        WriteFile(in_w, "ping 42\n", 8, &n, NULL);
        read_line(out_r, line, sizeof(line));
        check(!strcmp(line, "pong 42"), "child answers on its input: \"%s\"", line);
        read_line(out_r, line, sizeof(line));
        check(!strcmp(line, "inherited 1 other 0"), "only inheritable handles arrive: \"%s\"", line);
        check(WaitForSingleObject(yes, 2000) == WAIT_OBJECT_0, "event set by the child through an inherited handle");
        CloseHandle(in_w);
        code = exit_code(h, 10000);
        check(code == 42, "exit code 42 (%lu)", code);
        check(!read_line(out_r, line, sizeof(line)), "the pipe ends with the child");
    }
    CloseHandle(out_r);

    /* ending in other ways */
    event = CreateEventA(NULL, FALSE, FALSE, "multiproc-ready");
    h = start("child:sleep", NULL, FALSE, NULL, NULL, NULL);
    ok = WaitForSingleObject(event, 10000) == WAIT_OBJECT_0;
    TerminateProcess(h, 77);
    check(ok && (code = exit_code(h, 10000)) == 77, "TerminateProcess of a child with 4 threads: exit code 77");
    h = start("child:crash", NULL, FALSE, NULL, NULL, NULL);
    code = exit_code(h, 20000);
    check(code == 0xc0000005, "a child that crashes: exit code 0x%lx, the parent goes on", code);
    mutex = CreateMutexA(NULL, FALSE, "multiproc-mutex");
    h = start("child:mutex", NULL, FALSE, NULL, NULL, NULL);
    ok = WaitForSingleObject(event, 10000) == WAIT_OBJECT_0;
    check(ok && WaitForSingleObject(mutex, 10000) == WAIT_ABANDONED, "a mutex of a child that ended is abandoned");
    exit_code(h, 10000);

    /* directory and environment */
    GetTempPathA(sizeof(temp), temp);
    snprintf(line, sizeof(line), "child:where %s.", temp);      /* (it ends in a backslash) */
    h = start(line, NULL, FALSE, temp, (void *)"MULTIPROC=own block\0SystemRoot=C:\\windows\0", NULL);
    code = exit_code(h, 10000);
    check(code == 0, "own current directory and environment (%lu)", code);

    /* a grandchild that outlives the child */
    h = start("child:launcher", NULL, FALSE, NULL, NULL, NULL);
    code = exit_code(h, 10000);
    check(code > 1 && code != 0xdeadbeef, "a child that starts another and ends");
    h = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_INFORMATION, FALSE, code);
    ok = h && WaitForSingleObject(h, 0) == WAIT_TIMEOUT;
    check(WaitForSingleObject(event, 10000) == WAIT_OBJECT_0 && ok, "the grandchild runs on after its parent");
    code = exit_code(h, 10000);
    check(code == 5, "and ends with exit code 5 (%lu)", code);

    /* both at work: shared memory and x64 code in two processes at once */
    shared = map_shared(1);
    h = start("child:work", NULL, FALSE, NULL, NULL, NULL);
    ok = wait_for(&shared->pong, 1, 10000);
    t0 = GetTickCount();
    for (i = 1; ok && i <= 200; i++) { InterlockedIncrement(&shared->ping); ok = wait_for(&shared->pong, i + 1, 5000); }
    check(ok, "200 rounds through shared memory in %lu ms", GetTickCount() - t0);
    ok = work(1, 20000000) == (unsigned)exit_code(h, 60000);
    check(ok, "both computed the same at the same time");

    /* many, one after the other and at once */
    t0 = GetTickCount();
    for (i = ok = 0; i < 10; i++) ok += exit_code(start("child:quick", NULL, FALSE, NULL, NULL, NULL), 10000) == 7;
    check(ok == 10, "%d of 10 children one after the other, %lu ms each", ok, (GetTickCount() - t0) / 10);
    for (n = 0; n < 40; n++) if (!(list[n] = start("child:sleep", NULL, FALSE, NULL, NULL, NULL))) break;
    code = GetLastError();
    check(n >= 2 && n < 40, "%lu children at once, then CreateProcess fails with error %lu", n, code);
    for (i = 0; i < (int)n; i++) TerminateProcess(list[i], 1);
    for (i = ok = 0; i < (int)n; i++) ok += exit_code(list[i], 10000) == 1;
    check(ok == (int)n, "all of them ended");
    check(exit_code(start("child:quick", NULL, FALSE, NULL, NULL, NULL), 10000) == 7, "and another one starts");
}

static DWORD WINAPI sleeper(void *arg) { Sleep(60000); return 0; }

static int console_child(const char *role, int argc, char **argv)
{
    HANDLE event = OpenEventA(EVENT_ALL_ACCESS, FALSE, "multiproc-ready"), h;
    char line[200], buf[MAX_PATH], temp[MAX_PATH];
    DWORD n, pid;
    int i;

    if (!strcmp(role, "pipe"))
    {
        HANDLE in = GetStdHandle(STD_INPUT_HANDLE), out = GetStdHandle(STD_OUTPUT_HANDLE);
        HANDLE yes = (HANDLE)(SIZE_T)_strtoui64(argv[2], NULL, 10), no = (HANDLE)(SIZE_T)_strtoui64(argv[3], NULL, 10);
        n = snprintf(line, sizeof(line), "hello from %lu\n", GetCurrentProcessId());
        WriteFile(out, line, n, &n, NULL);
        read_line(in, line, sizeof(line));
        n = snprintf(buf, sizeof(buf), "pong %s\ninherited %d other %d\n", line + 5, SetEvent(yes), SetEvent(no));
        WriteFile(out, buf, n, &n, NULL);
        while (read_line(in, line, sizeof(line))) ;   /* until the parent closes it */
        return 42;
    }
    if (!strcmp(role, "sleep"))
    {
        for (i = 0; i < 3; i++) CreateThread(NULL, 0, sleeper, NULL, 0, NULL);
        SetEvent(event);
        Sleep(60000);
        return 0;
    }
    if (!strcmp(role, "crash"))
    {
        SetErrorMode(SEM_NOGPFAULTERRORBOX | SEM_FAILCRITICALERRORS);
        *(volatile int *)16 = 1;
        return 0;
    }
    if (!strcmp(role, "mutex"))
    {
        h = OpenMutexA(MUTEX_ALL_ACCESS, FALSE, "multiproc-mutex");
        WaitForSingleObject(h, INFINITE);
        SetEvent(event);
        Sleep(200);
        return 0;
    }
    if (!strcmp(role, "where"))
    {
        GetFullPathNameA(argv[2], sizeof(temp), temp, NULL);
        if ((n = strlen(temp)) && temp[n - 1] == '\\') temp[n - 1] = 0;
        GetCurrentDirectoryA(sizeof(buf), buf);
        if (_stricmp(buf, temp)) { say("child: directory is %s, not %s", buf, temp); return 1; }
        if (!GetEnvironmentVariableA("MULTIPROC", line, sizeof(line)) || strcmp(line, "own block")) return 2;
        return 0;
    }
    if (!strcmp(role, "launcher"))
    {
        if (!(h = start("child:grandchild", NULL, FALSE, NULL, NULL, &pid))) return 1;
        return pid;
    }
    if (!strcmp(role, "grandchild")) { Sleep(700); SetEvent(event); Sleep(300); return 5; }
    if (!strcmp(role, "work"))
    {
        if (!(shared = map_shared(0))) return 0;
        InterlockedIncrement(&shared->pong);
        for (i = 1; i <= 200; i++) { if (!wait_for(&shared->ping, i, 5000)) return 0; InterlockedIncrement(&shared->pong); }
        return work(1, 20000000);
    }
    if (!strcmp(role, "quick")) return 7;
    return 99;
}

/* ---- Vulkan: clears the window in one colour, frame after frame ---- */

#define VKTRY(call) do { VkResult r_ = (call); if (r_ < 0) { say("%s: %s: VkResult %d", who, #call, r_); return r_; } } while (0)

static int vulkan_clear(HWND hwnd, float r, float g, float b, DWORD ms, LONG *frames)
{
    HMODULE lib = LoadLibraryA("vulkan-1.dll");
    PFN_vkGetInstanceProcAddr gipa = lib ? (PFN_vkGetInstanceProcAddr)GetProcAddress(lib, "vkGetInstanceProcAddr") : NULL;
    const char *iext[] = { "VK_KHR_surface", "VK_KHR_win32_surface" }, *dext[] = { "VK_KHR_swapchain" };
    VkInstance inst;
    VkSurfaceKHR surface;
    VkPhysicalDevice pd;
    VkDevice dev;
    VkQueue queue;
    VkSwapchainKHR sc;
    VkImage images[8];
    VkCommandPool pool;
    VkCommandBuffer cb;
    VkSemaphore acquired, done;
    VkFence fence;
    VkSurfaceCapabilitiesKHR caps;
    VkSurfaceFormatKHR fmt[32];
    uint32_t count = 1, nf = 32, idx, i;
    float prio = 1;
    DWORD t0;

    if (!gipa) { say("%s: no vulkan-1.dll", who); return -1; }
#define I(name) PFN_##name name = (PFN_##name)gipa(inst, #name)
#define D(name) PFN_##name name = (PFN_##name)vkGetDeviceProcAddr(dev, #name)
    PFN_vkCreateInstance vkCreateInstance = (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
    VkInstanceCreateInfo ici = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .enabledExtensionCount = 2, .ppEnabledExtensionNames = iext };
    VKTRY(vkCreateInstance(&ici, NULL, &inst));
    I(vkCreateWin32SurfaceKHR); I(vkDestroySurfaceKHR); I(vkEnumeratePhysicalDevices); I(vkCreateDevice); I(vkGetDeviceProcAddr);
    I(vkGetPhysicalDeviceSurfaceCapabilitiesKHR); I(vkGetPhysicalDeviceSurfaceFormatsKHR); I(vkDestroyInstance);
    VkWin32SurfaceCreateInfoKHR wci = { .sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR, .hinstance = GetModuleHandleA(NULL), .hwnd = hwnd };
    VKTRY(vkCreateWin32SurfaceKHR(inst, &wci, NULL, &surface));
    VKTRY(vkEnumeratePhysicalDevices(inst, &count, &pd));
    VkDeviceQueueCreateInfo qci = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1, .pQueuePriorities = &prio };
    VkDeviceCreateInfo dci = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qci,
                               .enabledExtensionCount = 1, .ppEnabledExtensionNames = dext };
    VKTRY(vkCreateDevice(pd, &dci, NULL, &dev));
    D(vkGetDeviceQueue); D(vkCreateSwapchainKHR); D(vkDestroySwapchainKHR); D(vkGetSwapchainImagesKHR); D(vkAcquireNextImageKHR);
    D(vkQueuePresentKHR); D(vkCreateCommandPool); D(vkAllocateCommandBuffers); D(vkBeginCommandBuffer); D(vkEndCommandBuffer);
    D(vkResetCommandBuffer); D(vkCmdPipelineBarrier); D(vkCmdClearColorImage); D(vkQueueSubmit); D(vkCreateSemaphore);
    D(vkCreateFence); D(vkWaitForFences); D(vkResetFences); D(vkDeviceWaitIdle); D(vkDestroyDevice);
    D(vkDestroyCommandPool); D(vkDestroySemaphore); D(vkDestroyFence);
    vkGetDeviceQueue(dev, 0, 0, &queue);
    VKTRY(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(pd, surface, &caps));
    VKTRY(vkGetPhysicalDeviceSurfaceFormatsKHR(pd, surface, &nf, fmt));
    for (i = idx = 0; i < nf; i++) if (fmt[i].format == VK_FORMAT_B8G8R8A8_UNORM) { idx = i; break; }
    VkSwapchainCreateInfoKHR sci = { .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, .surface = surface, .minImageCount = 3,
        .imageFormat = fmt[idx].format, .imageColorSpace = fmt[idx].colorSpace, .imageExtent = caps.currentExtent, .imageArrayLayers = 1,
        .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, .preTransform = caps.currentTransform,
        .compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, .presentMode = VK_PRESENT_MODE_FIFO_KHR, .clipped = VK_TRUE };
    VKTRY(vkCreateSwapchainKHR(dev, &sci, NULL, &sc));
    count = 8;
    VKTRY(vkGetSwapchainImagesKHR(dev, sc, &count, images));
    VkCommandPoolCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT };
    VKTRY(vkCreateCommandPool(dev, &pci, NULL, &pool));
    VkCommandBufferAllocateInfo cai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool, .commandBufferCount = 1 };
    VKTRY(vkAllocateCommandBuffers(dev, &cai, &cb));
    VkSemaphoreCreateInfo sei = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    VKTRY(vkCreateSemaphore(dev, &sei, NULL, &acquired));
    VKTRY(vkCreateSemaphore(dev, &sei, NULL, &done));
    VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = VK_FENCE_CREATE_SIGNALED_BIT };
    VKTRY(vkCreateFence(dev, &fci, NULL, &fence));

    for (t0 = GetTickCount(); GetTickCount() - t0 < ms;)
    {
        VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        VkClearColorValue color = { .float32 = { r, g, b, 1 } };
        VkPipelineStageFlags stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
        VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
        VKTRY(vkWaitForFences(dev, 1, &fence, VK_TRUE, UINT64_MAX));
        VKTRY(vkAcquireNextImageKHR(dev, sc, UINT64_MAX, acquired, VK_NULL_HANDLE, &idx));
        VKTRY(vkResetFences(dev, 1, &fence));
        VKTRY(vkResetCommandBuffer(cb, 0));
        VKTRY(vkBeginCommandBuffer(cb, &bi));
        VkImageMemoryBarrier b1 = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
            .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = images[idx], .subresourceRange = range }, b2 = b1;
        vkCmdPipelineBarrier(cb, stage, stage, 0, 0, NULL, 0, NULL, 1, &b1);
        vkCmdClearColorImage(cb, images[idx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &color, 1, &range);
        b2.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b2.dstAccessMask = 0;
        b2.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b2.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        vkCmdPipelineBarrier(cb, stage, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, NULL, 0, NULL, 1, &b2);
        VKTRY(vkEndCommandBuffer(cb));
        VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .waitSemaphoreCount = 1, .pWaitSemaphores = &acquired, .pWaitDstStageMask = &stage,
                            .commandBufferCount = 1, .pCommandBuffers = &cb, .signalSemaphoreCount = 1, .pSignalSemaphores = &done };
        VKTRY(vkQueueSubmit(queue, 1, &si, fence));
        VkPresentInfoKHR pi = { .sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .waitSemaphoreCount = 1, .pWaitSemaphores = &done,
                                .swapchainCount = 1, .pSwapchains = &sc, .pImageIndices = &idx };
        VKTRY(vkQueuePresentKHR(queue, &pi));
        InterlockedIncrement(frames);
    }
    vkDeviceWaitIdle(dev);
    vkDestroyFence(dev, fence, NULL);
    vkDestroySemaphore(dev, acquired, NULL);
    vkDestroySemaphore(dev, done, NULL);
    vkDestroyCommandPool(dev, pool, NULL);
    vkDestroySwapchainKHR(dev, sc, NULL);
    vkDestroyDevice(dev, NULL);
    vkDestroySurfaceKHR(inst, surface, NULL);
    vkDestroyInstance(inst, NULL);
    return 0;
}

/* ---- sound: a tone through WASAPI; *played = how far the device got, in ms ---- */

#define HRTRY(call) do { HRESULT hr_ = (call); if (FAILED(hr_)) { say("%s: %s: 0x%08lx", who, #call, hr_); return hr_; } } while (0)

static int sound(double hz, DWORD ms, LONG *played)
{
    static const GUID clsid_enum = { 0xbcde0395, 0xe52f, 0x467c, { 0x8e, 0x3d, 0xc4, 0x57, 0x92, 0x91, 0x69, 0x2e } };
    static const GUID iid_enum = { 0xa95664d2, 0x9614, 0x4f35, { 0xa7, 0x46, 0xde, 0x8d, 0xb6, 0x36, 0x17, 0xe6 } };
    static const GUID iid_client = { 0x1cb9ad4c, 0xdbfa, 0x4c32, { 0xb1, 0x78, 0xc2, 0xf5, 0x68, 0xa7, 0x03, 0xb2 } };
    static const GUID iid_render = { 0xf294acfc, 0x3146, 0x4483, { 0xa7, 0xbf, 0xad, 0xdc, 0xa7, 0xc2, 0x60, 0xe2 } };
    static const GUID iid_clock = { 0xcd63314f, 0x3fba, 0x4a1b, { 0x81, 0x2c, 0xef, 0x96, 0x35, 0x87, 0x28, 0xe7 } };
    IMMDeviceEnumerator *devenum;
    IMMDevice *device;
    IAudioClient *client;
    IAudioRenderClient *render;
    IAudioClock *clock;
    WAVEFORMATEX fmt = { WAVE_FORMAT_PCM, 2, 48000, 48000 * 4, 4, 16, 0 };
    UINT32 size, padding, i;
    UINT64 pos, freq;
    double phase = 0;
    short *data;
    DWORD t0;

    HRTRY(CoInitializeEx(NULL, COINIT_MULTITHREADED));
    HRTRY(CoCreateInstance(&clsid_enum, NULL, CLSCTX_ALL, &iid_enum, (void **)&devenum));
    HRTRY(IMMDeviceEnumerator_GetDefaultAudioEndpoint(devenum, eRender, eConsole, &device));
    HRTRY(IMMDevice_Activate(device, &iid_client, CLSCTX_ALL, NULL, (void **)&client));
    HRTRY(IAudioClient_Initialize(client, AUDCLNT_SHAREMODE_SHARED,
                                  AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY, 2000000, 0, &fmt, NULL));
    HRTRY(IAudioClient_GetBufferSize(client, &size));
    HRTRY(IAudioClient_GetService(client, &iid_render, (void **)&render));
    HRTRY(IAudioClient_GetService(client, &iid_clock, (void **)&clock));
    HRTRY(IAudioClock_GetFrequency(clock, &freq));
    for (t0 = GetTickCount(); GetTickCount() - t0 < ms; Sleep(20))
    {
        HRTRY(IAudioClient_GetCurrentPadding(client, &padding));
        if (size > padding)
        {
            HRTRY(IAudioRenderClient_GetBuffer(render, size - padding, (BYTE **)&data));
            for (i = 0; i < size - padding; i++, phase += hz * 6.283185307 / 48000) data[i * 2] = data[i * 2 + 1] = (short)(3000 * sin(phase));
            HRTRY(IAudioRenderClient_ReleaseBuffer(render, size - padding, 0));
        }
        IAudioClient_Start(client);     /* (again: AUDCLNT_E_NOT_STOPPED) */
        HRTRY(IAudioClock_GetPosition(clock, &pos, NULL));
        *played = (LONG)(pos * 1000 / freq);
    }
    IAudioClient_Stop(client);
    IAudioClock_Release(clock);
    IAudioRenderClient_Release(render);
    IAudioClient_Release(client);
    IMMDevice_Release(device);
    IMMDeviceEnumerator_Release(devenum);
    CoUninitialize();
    return 0;
}

/* ---- windows ---- */

#define WM_DO_VULKAN (WM_APP + 1)    /* wparam: ms */
#define WM_DO_SOUND  (WM_APP + 2)
static int me;                      /* 0 parent, 1 child, 2 orphan */
static volatile LONG clicks;
static const COLORREF colors[3] = { RGB(0xe0, 0x20, 0x20), RGB(0x20, 0xc0, 0x20), RGB(0xe0, 0xa0, 0x00) };
static HWND window;

static DWORD WINAPI vulkan_thread(void *arg)
{
    int r = me ? vulkan_clear(window, 0.0f, 0.8f, 0.8f, (DWORD)(SIZE_T)arg, &shared->frames[me])
               : vulkan_clear(window, 0.2f, 0.2f, 1.0f, (DWORD)(SIZE_T)arg, &shared->frames[me]);
    shared->vk_result[me] = r;
    InterlockedIncrement(&shared->vk_done[me]);
    return 0;
}

static DWORD WINAPI sound_thread(void *arg)
{
    shared->sound_result[me] = sound(me ? 660 : 440, (DWORD)(SIZE_T)arg, &shared->sound_ms[me]);
    InterlockedIncrement(&shared->sound_done[me]);
    return 0;
}

static LRESULT CALLBACK wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    PAINTSTRUCT ps;
    HBRUSH brush;
    RECT rc;
    int i;

    switch (msg)
    {
    case WM_PAINT:      /* one colour per process, a white square per click */
        BeginPaint(hwnd, &ps);
        GetClientRect(hwnd, &rc);
        brush = CreateSolidBrush(colors[me]);
        FillRect(ps.hdc, &rc, brush);
        DeleteObject(brush);
        for (i = 0; i < clicks; i++)
        {
            SetRect(&rc, 8 + i * 24, 8, 24 + i * 24, 24);
            FillRect(ps.hdc, &rc, GetStockObject(WHITE_BRUSH));
        }
        EndPaint(hwnd, &ps);
        return 0;
    case WM_LBUTTONDOWN:
        InterlockedIncrement(&clicks);
        if (me < 2) InterlockedIncrement(&shared->clicks[me]);
        InvalidateRect(hwnd, NULL, FALSE);
        SetForegroundWindow(hwnd);
        return 0;
    case WM_KEYDOWN:
        if (me < 2 && wp == 'K') InterlockedIncrement(&shared->keys[me]);
        return 0;
    case WM_DO_VULKAN: CloseHandle(CreateThread(NULL, 0, vulkan_thread, (void *)wp, 0, NULL)); return 0;
    case WM_DO_SOUND: CloseHandle(CreateThread(NULL, 0, sound_thread, (void *)wp, 0, NULL)); return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

/* a window at a place in percent of the desktop */
static HWND make_window(int l, int t, int r, int b)
{
    static const char *names[3] = { "multiproc parent", "multiproc child", "multiproc orphan" };
    WNDCLASSA wc = { .lpfnWndProc = wndproc, .hInstance = GetModuleHandleA(NULL), .lpszClassName = "multiproc",
                     .hCursor = LoadCursorA(NULL, (LPCSTR)IDC_ARROW) };
    int w = GetSystemMetrics(SM_CXSCREEN), h = GetSystemMetrics(SM_CYSCREEN);
    RegisterClassA(&wc);
    window = CreateWindowExA(0, "multiproc", names[me], WS_POPUP | WS_VISIBLE, w * l / 100, h * t / 100,
                             w * (r - l) / 100, h * (b - t) / 100, NULL, NULL, wc.hInstance, NULL);
    UpdateWindow(window);
    return window;
}

static void pump(DWORD ms)
{
    DWORD t0 = GetTickCount(), t;
    MSG msg;
    while ((t = GetTickCount() - t0) < ms)
    {
        while (PeekMessageA(&msg, 0, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageA(&msg); }
        MsgWaitForMultipleObjects(0, NULL, FALSE, ms - t < 20 ? ms - t : 20, QS_ALLINPUT);
    }
}

static int pump_until(volatile LONG *value, LONG at_least, DWORD timeout)
{
    DWORD t0 = GetTickCount();
    while (*value < at_least && GetTickCount() - t0 < timeout) pump(10);
    return *value >= at_least;
}

static void click(int x, int y)     /* percent */
{
    INPUT in[3] = { 0 };
    int i;
    for (i = 0; i < 3; i++) in[i].type = INPUT_MOUSE;
    in[0].mi.dx = (x * 65536 + 32768) / 100;
    in[0].mi.dy = (y * 65536 + 32768) / 100;
    in[0].mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE;
    in[1].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    in[2].mi.dwFlags = MOUSEEVENTF_LEFTUP;
    SendInput(3, in, sizeof(in[0]));
}

static void key_k(void)
{
    INPUT in[2] = { 0 };
    in[0].type = in[1].type = INPUT_KEYBOARD;
    in[0].ki.wVk = in[1].ki.wVk = 'K';
    in[1].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(2, in, sizeof(in[0]));
}

static HWND at(int x, int y)
{
    POINT pt = { GetSystemMetrics(SM_CXSCREEN) * x / 100, GetSystemMetrics(SM_CYSCREEN) * y / 100 };
    return WindowFromPoint(pt);
}

static void gui_part(void)
{
    DWORD pid = 0, owner = 0, t0, vk_ms = fast ? 2500 : 6000, snd_ms = fast ? 2000 : 5000;
    HANDLE child;
    LONG f0, f1, p, c;
    int i;

    if (!shared) shared = map_shared(1);
    memset(shared, 0, sizeof(*shared));
    say("desktop %dx%d", GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));
    /* parent (red) 5..65 % x 5..40 %, child (green) 35..95 % x 25..60 %, on top */
    shared->hwnd[0] = make_window(5, 5, 65, 40);
    pump(200);
    if (!check((child = start("child:window", NULL, FALSE, NULL, NULL, &pid)) != NULL, "a child with a window starts")) return;
    for (t0 = GetTickCount(); !shared->hwnd[1] && GetTickCount() - t0 < 20000;) pump(20);
    pump(500);
    GetWindowThreadProcessId(shared->hwnd[1], &owner);
    check(IsWindow(shared->hwnd[1]) && owner == pid, "the child's window is on the parent's desktop");
    check(at(50, 32) == shared->hwnd[1] && at(20, 15) == shared->hwnd[0], "it lies above the parent's where they overlap");
    say("LOOK 1: red window (parent), green window (child) over its lower right part");
    pump(fast ? 1500 : 3000);

    /* input */
    click(80, 50);
    check(pump_until(&shared->clicks[1], 1, 5000) && !shared->clicks[0], "a click on the child's window goes to the child");
    pump(200);
    key_k();
    check(pump_until(&shared->keys[1], 1, 5000) && !shared->keys[0], "a key goes to the child after that");
    click(20, 15);
    check(pump_until(&shared->clicks[0], 1, 5000) && shared->clicks[1] == 1, "a click on the parent's window goes to the parent");
    pump(200);
    key_k();
    check(pump_until(&shared->keys[0], 1, 5000) && shared->keys[1] == 1, "a key goes to the parent after that");
    SetWindowPos(shared->hwnd[1], HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    pump(200);
    check(at(50, 32) == shared->hwnd[1], "the parent puts the child's window on top");

    /* Vulkan in both at once */
    PostMessageA(shared->hwnd[0], WM_DO_VULKAN, vk_ms, 0);
    PostMessageA(shared->hwnd[1], WM_DO_VULKAN, vk_ms, 0);
    pump(vk_ms / 2);
    f0 = shared->frames[0];
    f1 = shared->frames[1];
    say("LOOK 2: blue (parent) and cyan (child, on top), drawn with Vulkan");
    pump(vk_ms / 4);
    p = shared->frames[0] - f0;
    c = shared->frames[1] - f1;
    check(p > 5 && c > 5, "Vulkan in both at the same time: %ld and %ld frames in %lu ms", p, c, vk_ms / 4);
    for (i = 0; i < 2; i++) pump_until(&shared->vk_done[i], 1, 20000);
    check(shared->vk_done[0] && shared->vk_done[1] && !shared->vk_result[0] && !shared->vk_result[1],
          "Vulkan ended without errors (%ld, %ld)", shared->vk_result[0], shared->vk_result[1]);
    pump(500);

    /* sound in both at once; the parent's ends first and must not take the child's with it */
    say("LISTEN: two tones together (440 and 660 Hz), then only the higher one");
    PostMessageA(shared->hwnd[0], WM_DO_SOUND, snd_ms / 2, 0);
    PostMessageA(shared->hwnd[1], WM_DO_SOUND, snd_ms, 0);
    for (i = 0; i < 2; i++) pump_until(&shared->sound_done[i], 1, 20000);
    check(!shared->sound_result[0] && shared->sound_ms[0] > (LONG)snd_ms / 4, "the parent's sound played: %ld ms", shared->sound_ms[0]);
    check(!shared->sound_result[1] && shared->sound_ms[1] > (LONG)snd_ms * 3 / 4, "the child's played on after it: %ld of %lu ms",
          shared->sound_ms[1], snd_ms);

    /* the child ends while it draws */
    PostMessageA(shared->hwnd[1], WM_DO_VULKAN, 20000, 0);
    f1 = shared->frames[1];
    pump_until(&shared->frames[1], f1 + 20, 10000);
    TerminateProcess(child, 9);
    check(exit_code(child, 10000) == 9, "TerminateProcess of the child while it draws with Vulkan");
    pump(300);
    check(!IsWindow(shared->hwnd[1]) && at(80, 50) == GetDesktopWindow(), "its window is gone");
    PostMessageA(shared->hwnd[0], WM_DO_VULKAN, 1000, 0);
    pump_until(&shared->vk_done[0], 2, 20000);
    check(shared->vk_done[0] == 2 && !shared->vk_result[0], "the parent still draws with Vulkan");
    say("LOOK 3: only the red window is left");
    pump(fast ? 1000 : 3000);

    /* a window that stays when this process ends */
    check((child = start("child:orphan", NULL, FALSE, NULL, NULL, NULL)) != NULL, "a second child starts");
    WaitForInputIdle(child, 5000);
    pump(1000);
    DestroyWindow(window);
}

static void stress_part(void)
{
    HANDLE child;
    DWORD t0;
    LONG f;
    int i, started = 0, ended = 0, drew = 0, alive = 0;

    shared = map_shared(1);
    make_window(5, 5, 65, 40);
    PostMessageA(window, WM_DO_VULKAN, 600000, 0);
    for (i = 0; i < 20; i++)
    {
        shared->hwnd[1] = 0;
        shared->frames[1] = shared->sound_ms[1] = 0;
        if (!(child = start("child:window", NULL, FALSE, NULL, NULL, NULL))) { say("no child %d: error %lu", i, GetLastError()); continue; }
        started++;
        for (t0 = GetTickCount(); !shared->hwnd[1] && GetTickCount() - t0 < 20000;) pump(5);
        PostMessageA(shared->hwnd[1], WM_DO_VULKAN, 20000, 0);
        PostMessageA(shared->hwnd[1], WM_DO_SOUND, 20000, 0);
        pump(150 + i * 37 % 500);
        drew += shared->frames[1] > 0;
        TerminateProcess(child, 100 + i);
        ended += exit_code(child, 10000) == (DWORD)(100 + i);
        f = shared->frames[0];
        alive += pump_until(&shared->frames[0], f + 5, 5000);
    }
    check(started == 20 && ended == 20, "%d children started, %d terminated (%d while they drew)", started, ended, drew);
    check(alive == 20, "the parent went on drawing after each (%d)", alive);
}

static int gui_child(int orphan)
{
    int x, y, i, ok;
    HANDLE parent = 0;
    MSG msg;

    if (!orphan)
    {
        if (!(shared = map_shared(0))) return 1;
        shared->hwnd[1] = make_window(35, 25, 95, 60);
        while (GetMessageA(&msg, 0, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageA(&msg); }
        return 0;
    }
    /* the parent has ended when its mapping is gone */
    make_window(10, 65, 90, 95);
    for (i = 0; i < 500; i++)
    {
        pump(20);
        if (!(parent = OpenFileMappingA(FILE_MAP_READ, FALSE, "multiproc-shared"))) break;
        CloseHandle(parent);
    }
    check(!parent, "orphan: the program that started this one has ended");
    pump(1500);
    x = GetSystemMetrics(SM_CXSCREEN) / 2;
    y = GetSystemMetrics(SM_CYSCREEN) * 80 / 100;
    ok = clicks;
    click(50, 80);
    check(pump_until(&clicks, ok + 1, 5000), "orphan: a click arrives");
    say("LOOK 4: only an orange window in the lower part. TAP it (at %d,%d) within %d s", x, y, fast ? 8 : 25);
    ok = clicks;
    if (pump_until(&clicks, ok + 1, fast ? 8000 : 25000)) check(1, "orphan: a tap from the app arrives after the first program has ended");
    else say("SKIP orphan: nobody tapped");
    pump(1000);
    say("%s orphan: %d passed, %d failed", failed ? "FAIL" : "PASS", passed, failed);
    return failed ? 1 : 0;
}

int main(int argc, char **argv)
{
    char part[32] = "all";
    int i, r;

    GetModuleFileNameA(NULL, self, sizeof(self));
    if (argc > 1 && !strncmp(argv[1], "child:", 6))
    {
        const char *role = argv[1] + 6;
        for (i = 2; i < argc; i++) if (!strcmp(argv[i], "fast")) fast = 1;
        who = "child";
        if (GetEnvironmentVariableA("MULTIPROC_FAST", NULL, 0)) fast = 1;
        me = !strcmp(role, "window") ? 1 : !strcmp(role, "orphan") ? 2 : 0;
        return me ? gui_child(me == 2) : console_child(role, argc, argv);
    }
    GetEnvironmentVariableA("MULTIPROC_PART", part, sizeof(part));      /* -wine-hello passes no arguments */
    for (i = 1; i < argc; i++) if (!strcmp(argv[i], "fast")) fast = 1; else snprintf(part, sizeof(part), "%s", argv[i]);
    if (GetEnvironmentVariableA("MULTIPROC_FAST", NULL, 0)) fast = 1;
    if (fast) SetEnvironmentVariableA("MULTIPROC_FAST", "1");
    say("start: %s, process %lu", part, GetCurrentProcessId());
    if (!strcmp(part, "leftover")) return check(start("child:sleep", NULL, FALSE, NULL, NULL, NULL) != NULL, "leftover") ? 0 : 1;
    if (!strcmp(part, "stress")) stress_part();
    if (!strcmp(part, "console") || !strcmp(part, "all")) console_part();
    if (!strcmp(part, "gui") || !strcmp(part, "all")) gui_part();
    r = failed ? 1 : 0;
    say("%s %s: %d passed, %d failed", failed ? "FAIL" : "PASS", part, passed, failed);
    return r;
}
