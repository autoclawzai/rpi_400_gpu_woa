/* vkswap.c - Phase 5 test: REAL swapchain present through the Vulkan loader (VK_KHR_surface + VK_KHR_win32_surface + VK_KHR_swapchain).
 * Opens a window, creates the swapchain, and for N seconds acquires an image, clears it with an animated colour on the V3D GPU
 * (vkCmdClearColorImage) and presents it. Log: vkswap.log next to the exe. Usage: vkswap.exe [seconds] [client_w client_h] [path\to\vulkan-1.dll] */
#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <vulkan/vulkan.h>
#pragma comment(lib, "user32.lib")
static FILE *lg;
#define LOG(...) do { printf(__VA_ARGS__); if (lg) { fprintf(lg, __VA_ARGS__); fflush(lg); } fflush(stdout); } while (0)
#define CK(what, r) do { VkResult _r = (r); LOG("%-40s -> %d%s\n", what, (int)_r, _r ? "  <== FAILED" : ""); if (_r) { LOG("RESULT: FAIL (%s)\n", what); return 10; } } while (0)
static int g_quit;
static LRESULT CALLBACK WP(HWND h, UINT m, WPARAM w, LPARAM l) { if (m == WM_CLOSE || m == WM_DESTROY || (m == WM_KEYDOWN && w == VK_ESCAPE)) { g_quit = 1; return 0; } return DefWindowProcA(h, m, w, l); }
int main(int argc, char **argv)
{
    int seconds = argc > 1 ? atoi(argv[1]) : 15; char path[MAX_PATH]; GetModuleFileNameA(NULL, path, MAX_PATH); char *sl = strrchr(path, '\\'); if (sl) *sl = 0;
    char lp[MAX_PATH]; snprintf(lp, sizeof lp, "%s\\vkswap.log", path); lg = fopen(lp, "w");
    int cw = argc > 3 ? atoi(argv[2]) : 640, ch = argc > 3 ? atoi(argv[3]) : 448;
    HMODULE vk = LoadLibraryA(argc > 4 ? argv[4] : "C:\\Program Files\\V3D\\vulkan-1.dll"); if (!vk) { LOG("no loader\n"); return 1; }
    PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)GetProcAddress(vk, "vkGetInstanceProcAddr");
    WNDCLASSA wc = { 0 }; wc.lpfnWndProc = WP; wc.hInstance = GetModuleHandle(NULL); wc.lpszClassName = "vkswap"; wc.hCursor = LoadCursor(NULL, IDC_ARROW); RegisterClassA(&wc);
    RECT rc = { 0, 0, cw, ch }; AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
    HWND hw = CreateWindowA("vkswap", "vkswap - V3D GPU swapchain present", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 100, 100, rc.right - rc.left, rc.bottom - rc.top, NULL, NULL, wc.hInstance, NULL);
    ShowWindow(hw, SW_SHOW); SetForegroundWindow(hw);
    const char *ie[] = { "VK_KHR_surface", "VK_KHR_win32_surface" };
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "vkswap", 1, "none", 1, VK_API_VERSION_1_1 };
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app, 0, NULL, 2, ie };
    VkInstance inst; CK("vkCreateInstance(surface exts)", ((PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance"))(&ici, NULL, &inst));
#define I(n) PFN_##n n = (PFN_##n)gipa(inst, #n)
    I(vkEnumeratePhysicalDevices); I(vkCreateWin32SurfaceKHR); I(vkGetPhysicalDeviceSurfaceSupportKHR); I(vkGetPhysicalDeviceSurfaceCapabilitiesKHR);
    I(vkGetPhysicalDeviceSurfaceFormatsKHR); I(vkGetPhysicalDeviceSurfacePresentModesKHR); I(vkCreateDevice); I(vkGetDeviceProcAddr); I(vkDestroySurfaceKHR);
    uint32_t n = 1; VkPhysicalDevice pd; CK("vkEnumeratePhysicalDevices", vkEnumeratePhysicalDevices(inst, &n, &pd));
    VkWin32SurfaceCreateInfoKHR sci = { VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR, NULL, 0, wc.hInstance, hw }; VkSurfaceKHR sf;
    CK("vkCreateWin32SurfaceKHR", vkCreateWin32SurfaceKHR(inst, &sci, NULL, &sf));
    VkBool32 sup = 0; CK("vkGetPhysicalDeviceSurfaceSupportKHR", vkGetPhysicalDeviceSurfaceSupportKHR(pd, 0, sf, &sup)); LOG("  supported=%u\n", sup);
    VkSurfaceCapabilitiesKHR cap; CK("SurfaceCapabilities", vkGetPhysicalDeviceSurfaceCapabilitiesKHR(pd, sf, &cap));
    LOG("  minImages %u maxImages %u extent %ux%u usage 0x%x\n", cap.minImageCount, cap.maxImageCount, cap.currentExtent.width, cap.currentExtent.height, cap.supportedUsageFlags);
    uint32_t nf = 0; vkGetPhysicalDeviceSurfaceFormatsKHR(pd, sf, &nf, NULL); VkSurfaceFormatKHR *fm = calloc(nf, sizeof *fm); vkGetPhysicalDeviceSurfaceFormatsKHR(pd, sf, &nf, fm);
    VkSurfaceFormatKHR sel = fm[0]; for (uint32_t i = 0; i < nf; i++) { LOG("  format %u colorspace %u\n", fm[i].format, fm[i].colorSpace); if (fm[i].format == VK_FORMAT_B8G8R8A8_UNORM) sel = fm[i]; }
    uint32_t np = 0; vkGetPhysicalDeviceSurfacePresentModesKHR(pd, sf, &np, NULL); VkPresentModeKHR pm[8]; if (np > 8) np = 8; vkGetPhysicalDeviceSurfacePresentModesKHR(pd, sf, &np, pm);
    for (uint32_t i = 0; i < np; i++) LOG("  present mode %d\n", (int)pm[i]);
    float pr = 1; VkDeviceQueueCreateInfo qi = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, 0, 1, &pr }; const char *de[] = { "VK_KHR_swapchain" };
    VkDeviceCreateInfo di = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, NULL, 0, 1, &qi, 0, NULL, 1, de }; VkDevice dev; CK("vkCreateDevice(swapchain)", vkCreateDevice(pd, &di, NULL, &dev));
#define D(n) PFN_##n n = (PFN_##n)vkGetDeviceProcAddr(dev, #n)
    D(vkGetDeviceQueue); D(vkCreateSwapchainKHR); D(vkGetSwapchainImagesKHR); D(vkAcquireNextImageKHR); D(vkQueuePresentKHR); D(vkCreateCommandPool); D(vkAllocateCommandBuffers);
    D(vkBeginCommandBuffer); D(vkEndCommandBuffer); D(vkCmdPipelineBarrier); D(vkCmdClearColorImage); D(vkQueueSubmit); D(vkCreateSemaphore); D(vkCreateFence);
    D(vkWaitForFences); D(vkResetFences); D(vkResetCommandBuffer); D(vkDeviceWaitIdle); D(vkDestroySwapchainKHR);
    VkQueue q; vkGetDeviceQueue(dev, 0, 0, &q);
    if (argc > 5 && argv[5][0] == 'o') {   /* mode "own": clear a normal (non-swapchain) image, OPTIMAL and LINEAR, no WSI involved */
        PFN_vkGetPhysicalDeviceMemoryProperties gmp = (PFN_vkGetPhysicalDeviceMemoryProperties)gipa(inst, "vkGetPhysicalDeviceMemoryProperties");
        VkPhysicalDeviceMemoryProperties mp; gmp(pd, &mp);
        D(vkCreateImage); D(vkGetImageMemoryRequirements); D(vkAllocateMemory); D(vkBindImageMemory); D(vkMapMemory);
        D(vkCreateCommandPool); D(vkAllocateCommandBuffers); D(vkBeginCommandBuffer); D(vkEndCommandBuffer); D(vkCmdClearColorImage); D(vkCmdPipelineBarrier); D(vkQueueSubmit); D(vkCreateFence); D(vkWaitForFences);
        VkCommandPoolCreateInfo cp2 = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0, 0 }; VkCommandPool pl; vkCreateCommandPool(dev, &cp2, NULL, &pl);
        VkCommandBufferAllocateInfo ca2 = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, pl, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 }; VkCommandBuffer c2; vkAllocateCommandBuffers(dev, &ca2, &c2);
        int fails = 0;
        for (int v = 0; v < 4; v++) {
            int lin = v & 1; uint32_t W = v < 2 ? (uint32_t)cw : 64, H = v < 2 ? (uint32_t)ch : 64;
            VkImageCreateInfo ii = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0, VK_IMAGE_TYPE_2D, VK_FORMAT_B8G8R8A8_UNORM, { W, H, 1 }, 1, 1, VK_SAMPLE_COUNT_1_BIT,
                lin ? VK_IMAGE_TILING_LINEAR : VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED };
            VkImage img; VkResult r = vkCreateImage(dev, &ii, NULL, &img); VkMemoryRequirements mr; vkGetImageMemoryRequirements(dev, img, &mr);
            uint32_t mt = 0; for (uint32_t i = 0; i < mp.memoryTypeCount; i++) if ((mr.memoryTypeBits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) { mt = i; break; }
            VkMemoryAllocateInfo ma = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, mr.size, mt }; VkDeviceMemory mem; r |= vkAllocateMemory(dev, &ma, NULL, &mem); r |= vkBindImageMemory(dev, img, mem, 0);
            VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT }; vkBeginCommandBuffer(c2, &bi);
            VkImageSubresourceRange rg = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
            VkImageMemoryBarrier b1 = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, img, rg };
            vkCmdPipelineBarrier(c2, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b1);
            VkClearColorValue cv = { { 0.0f, 1.0f, 0.0f, 1.0f } }; vkCmdClearColorImage(c2, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &cv, 1, &rg); vkEndCommandBuffer(c2);
            VkFenceCreateInfo fi2 = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO }; VkFence fe; vkCreateFence(dev, &fi2, NULL, &fe);
            VkSubmitInfo s2 = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &c2 }; VkResult rs = vkQueueSubmit(q, 1, &s2, fe); VkResult rw = rs ? rs : vkWaitForFences(dev, 1, &fe, VK_TRUE, 8000000000ull);
            int px = -1; if (!r && !rw && lin) { uint8_t *m; if (!vkMapMemory(dev, mem, 0, mr.size, 0, (void **)&m)) px = m[1]; }
            LOG("own clear %ux%u %s: setup=%d submit=%d wait=%d%s\n", W, H, lin ? "LINEAR " : "OPTIMAL", (int)r, (int)rs, (int)rw, px >= 0 ? (px == 255 ? "  pixel OK" : "  pixel BAD") : "");
            if (r || rs || rw) { fails++; break; }
        }
        LOG("RESULT: %s (own-image clear test)\n", fails ? "FAIL" : "PASS"); return fails ? 30 : 0;
    }
    VkSwapchainCreateInfoKHR sc = { VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR };
    sc.surface = sf; sc.minImageCount = cap.minImageCount < 2 ? 2 : cap.minImageCount; sc.imageFormat = sel.format; sc.imageColorSpace = sel.colorSpace; sc.imageExtent = cap.currentExtent;
    if (sc.imageExtent.width == 0xFFFFFFFFu) { sc.imageExtent.width = 640; sc.imageExtent.height = 480; }
    sc.imageArrayLayers = 1; sc.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT; sc.preTransform = cap.currentTransform;
    sc.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR; sc.presentMode = VK_PRESENT_MODE_FIFO_KHR; sc.clipped = VK_TRUE; sc.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VkSwapchainKHR swc; CK("vkCreateSwapchainKHR", vkCreateSwapchainKHR(dev, &sc, NULL, &swc));
    uint32_t ni = 0; vkGetSwapchainImagesKHR(dev, swc, &ni, NULL); VkImage *im = calloc(ni, sizeof *im); CK("vkGetSwapchainImagesKHR", vkGetSwapchainImagesKHR(dev, swc, &ni, im)); LOG("  swapchain images: %u\n", ni);
    VkCommandPoolCreateInfo cpi = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, 0 }; VkCommandPool pool; CK("vkCreateCommandPool", vkCreateCommandPool(dev, &cpi, NULL, &pool));
    VkCommandBufferAllocateInfo cai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 }; VkCommandBuffer cb; CK("vkAllocateCommandBuffers", vkAllocateCommandBuffers(dev, &cai, &cb));
    VkSemaphoreCreateInfo semi = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO }; VkSemaphore sAcq, sRen; vkCreateSemaphore(dev, &semi, NULL, &sAcq); vkCreateSemaphore(dev, &semi, NULL, &sRen);
    VkFenceCreateInfo fi = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, NULL, VK_FENCE_CREATE_SIGNALED_BIT }; VkFence fence; vkCreateFence(dev, &fi, NULL, &fence);
    LARGE_INTEGER f, t0, t1; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t0); int frames = 0, bad = 0; double tacq = 0, tsub = 0, tpre = 0;
    for (;;) {
        MSG m; while (PeekMessageA(&m, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageA(&m); }
        QueryPerformanceCounter(&t1); double el = (double)(t1.QuadPart - t0.QuadPart) / f.QuadPart; if (g_quit || el >= seconds) break;
        LARGE_INTEGER a0, a1, a2, a3; uint32_t idx = 0; QueryPerformanceCounter(&a0);
        VkResult r = vkAcquireNextImageKHR(dev, swc, UINT64_MAX, sAcq, VK_NULL_HANDLE, &idx); QueryPerformanceCounter(&a1);
        if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) { LOG("acquire failed %d\n", (int)r); bad++; break; }
        vkWaitForFences(dev, 1, &fence, VK_TRUE, UINT64_MAX); vkResetFences(dev, 1, &fence); vkResetCommandBuffer(cb, 0);
        VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT }; vkBeginCommandBuffer(cb, &bi);
        VkImageSubresourceRange rg = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        VkImageMemoryBarrier b1 = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, im[idx], rg };
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b1);
        float ph = (float)el; VkClearColorValue cv = { { 0.5f + 0.5f * sinf(ph * 2.0f), 0.5f + 0.5f * sinf(ph * 2.0f + 2.1f), 0.5f + 0.5f * sinf(ph * 2.0f + 4.2f), 1.0f } };
        vkCmdClearColorImage(cb, im[idx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &cv, 1, &rg);
        VkImageMemoryBarrier b2 = b1; b2.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; b2.dstAccessMask = 0; b2.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; b2.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, NULL, 0, NULL, 1, &b2); vkEndCommandBuffer(cb);
        VkPipelineStageFlags ws = VK_PIPELINE_STAGE_TRANSFER_BIT; VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 1, &sAcq, &ws, 1, &cb, 1, &sRen };
        r = vkQueueSubmit(q, 1, &si, fence); QueryPerformanceCounter(&a2); if (r) { LOG("submit failed %d\n", (int)r); bad++; break; }
        VkPresentInfoKHR pi = { VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, NULL, 1, &sRen, 1, &swc, &idx };
        r = vkQueuePresentKHR(q, &pi); QueryPerformanceCounter(&a3); if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) { LOG("present failed %d\n", (int)r); bad++; break; }
        tacq += (double)(a1.QuadPart - a0.QuadPart) / f.QuadPart; tsub += (double)(a2.QuadPart - a1.QuadPart) / f.QuadPart; tpre += (double)(a3.QuadPart - a2.QuadPart) / f.QuadPart;
        frames++; if (frames == 1) LOG("first frame presented\n");
    }
    vkDeviceWaitIdle(dev); QueryPerformanceCounter(&t1); double el = (double)(t1.QuadPart - t0.QuadPart) / f.QuadPart;
    LOG("RESULT: %s frames=%d time=%.1fs avg_fps=%.1f acquire=%.2fms submit=%.2fms present=%.2fms\n", (bad || frames < 10) ? "FAIL" : "PASS", frames, el, frames / el,
        frames ? 1000 * tacq / frames : 0, frames ? 1000 * tsub / frames : 0, frames ? 1000 * tpre / frames : 0);
    return (bad || frames < 10) ? 20 : 0;
}
