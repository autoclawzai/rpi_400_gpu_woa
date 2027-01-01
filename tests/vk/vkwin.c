/*
 * vkwin.c - visible demo: a spinning triangle rendered by the VideoCore VI (v3dv ICD on v3d.sys), shown in a window.
 * Every frame: GPU renders 512x512 BGRA offscreen (SUBMIT_CL), copy image -> host buffer, StretchDIBits to the window (GDI).
 * This is the "manual present" path of Phase 5. Must run in the logged-in desktop session to be visible.
 * Usage: vkwin.exe [seconds=30] [path\to\vulkan_broadcom.dll]      ESC or closing the window quits.
 * Writes vkwin.log next to the exe (frames, fps, average GPU ms).
 */
#define VK_NO_PROTOTYPES
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdlib.h>
#include <vulkan/vulkan.h>
#include "spin_spv.h"
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")

#ifdef VKW_W
#define W VKW_W
#else
#define W 512
#endif
#ifdef VKW_H
#define H VKW_H
#else
#define H 512
#endif

static PFN_vkVoidFunction (VKAPI_PTR *icd_gipa)(VkInstance, const char *);
static PFN_vkVoidFunction (VKAPI_PTR *dev_gdpa)(VkDevice, const char *);
static FILE *g_log;
static void LOG(const char *fmt, ...)
{
    char b[512]; va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
    if (g_log) { fputs(b, g_log); fflush(g_log); }
    fputs(b, stdout); fflush(stdout);
}
#define CK(name, r) do { VkResult _r = (r); if (_r) { LOG("%s -> %d  <== FAILED\n", name, (int)_r); return 10; } } while (0)
#define IFN(n) PFN_##n n = (PFN_##n)icd_gipa(inst, #n); if (!n) { LOG("missing %s\n", #n); return 11; }
#define DFN(n) PFN_##n n = (PFN_##n)dev_gdpa(dev, #n); if (!n) { LOG("missing %s\n", #n); return 12; }

static VkPhysicalDeviceMemoryProperties mp;
static uint32_t find_mt(uint32_t bits, VkMemoryPropertyFlags want)
{
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++) if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) return i;
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++) if (bits & (1u << i)) return i;
    return 0;
}
static volatile int g_quit;
static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_CLOSE || m == WM_DESTROY || (m == WM_KEYDOWN && w == VK_ESCAPE)) { g_quit = 1; if (m != WM_KEYDOWN) PostQuitMessage(0); return 0; }
    if (m == WM_ERASEBKGND) return 1;
    return DefWindowProcA(h, m, w, l);
}
static double qpc_ms(void) { LARGE_INTEGER f, c; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&c); return 1000.0 * (double)c.QuadPart / (double)f.QuadPart; }

int main(int argc, char **argv)
{
    char exedir[MAX_PATH], logpath[MAX_PATH], dllpath[MAX_PATH];
    GetModuleFileNameA(NULL, exedir, MAX_PATH); { char *s = strrchr(exedir, '\\'); if (s) *s = 0; }
    snprintf(logpath, sizeof logpath, "%s\\vkwin.log", exedir);
    g_log = fopen(logpath, "w");
    double seconds = argc > 1 ? atof(argv[1]) : 30.0; if (seconds <= 0) seconds = 30;
    snprintf(dllpath, sizeof dllpath, "%s", argc > 2 ? argv[2] : "");
    if (!dllpath[0]) snprintf(dllpath, sizeof dllpath, "%s\\vulkan_broadcom.dll", exedir);

    /* ---- window first, so a failure on the GPU side still shows something ---- */
    WNDCLASSA wc = { 0 }; wc.lpfnWndProc = wndproc; wc.hInstance = GetModuleHandleA(NULL); wc.lpszClassName = "V3DVkWin"; wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    RegisterClassA(&wc);
    RECT r = { 0, 0, W, H }; AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW & ~(WS_THICKFRAME | WS_MAXIMIZEBOX), FALSE);
    HWND hwnd = CreateWindowA("V3DVkWin", "VideoCore VI (V3D 4.2) - starting...", (WS_OVERLAPPEDWINDOW & ~(WS_THICKFRAME | WS_MAXIMIZEBOX)) | WS_VISIBLE,
                              80, 60, r.right - r.left, r.bottom - r.top, NULL, NULL, wc.hInstance, NULL);
    if (!hwnd) { LOG("CreateWindow failed %lu\n", GetLastError()); return 3; }
    SetForegroundWindow(hwnd);
    { DWORD sid = 0; ProcessIdToSessionId(GetCurrentProcessId(), &sid); LOG("window created (session %lu)\n", (unsigned long)sid); }

    HMODULE h = LoadLibraryA(dllpath);
    if (!h) { LOG("LoadLibrary(%s) failed: %lu\n", dllpath, GetLastError()); SetWindowTextA(hwnd, "ICD load failed"); Sleep(5000); return 1; }
    icd_gipa = (void *)GetProcAddress(h, "vk_icdGetInstanceProcAddr");
    uint32_t (*neg)(uint32_t *) = (void *)GetProcAddress(h, "vk_icdNegotiateLoaderICDInterfaceVersion");
    uint32_t ver = 5; if (neg) neg(&ver);

    VkInstance inst = NULL;
    PFN_vkCreateInstance vkCreateInstance = (PFN_vkCreateInstance)icd_gipa(NULL, "vkCreateInstance");
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "vkwin", 1, "none", 1, VK_API_VERSION_1_1 };
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app };
    CK("vkCreateInstance", vkCreateInstance(&ici, NULL, &inst));
    IFN(vkEnumeratePhysicalDevices); IFN(vkGetPhysicalDeviceMemoryProperties); IFN(vkCreateDevice); IFN(vkGetDeviceProcAddr); IFN(vkGetPhysicalDeviceProperties);
    uint32_t n = 1; VkPhysicalDevice pd;
    VkResult rr = vkEnumeratePhysicalDevices(inst, &n, &pd);
    CK("vkEnumeratePhysicalDevices", rr == VK_INCOMPLETE ? VK_SUCCESS : rr);
    VkPhysicalDeviceProperties pp; vkGetPhysicalDeviceProperties(pd, &pp);
    LOG("GPU: %s\n", pp.deviceName);
    vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    float prio = 1.0f;
    VkDeviceQueueCreateInfo dq = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, 0, 1, &prio };
    VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, NULL, 0, 1, &dq };
    VkDevice dev; CK("vkCreateDevice", vkCreateDevice(pd, &dci, NULL, &dev));
    dev_gdpa = (void *)vkGetDeviceProcAddr(dev, "vkGetDeviceProcAddr");
    DFN(vkGetDeviceQueue); DFN(vkCreateBuffer); DFN(vkGetBufferMemoryRequirements); DFN(vkAllocateMemory); DFN(vkBindBufferMemory);
    DFN(vkMapMemory); DFN(vkCreateCommandPool); DFN(vkAllocateCommandBuffers); DFN(vkBeginCommandBuffer); DFN(vkEndCommandBuffer);
    DFN(vkQueueSubmit); DFN(vkCreateFence); DFN(vkWaitForFences); DFN(vkResetFences); DFN(vkResetCommandBuffer); DFN(vkCreateImage);
    DFN(vkGetImageMemoryRequirements); DFN(vkBindImageMemory); DFN(vkCmdCopyImageToBuffer); DFN(vkCreateImageView); DFN(vkCreateRenderPass);
    DFN(vkCreateFramebuffer); DFN(vkCmdBeginRenderPass); DFN(vkCmdEndRenderPass); DFN(vkCreateShaderModule); DFN(vkCreatePipelineLayout);
    DFN(vkCreateGraphicsPipelines); DFN(vkCmdBindPipeline); DFN(vkCmdDraw); DFN(vkCmdPushConstants);

    VkQueue q; vkGetDeviceQueue(dev, 0, 0, &q);
    VkCommandPoolCreateInfo cpi = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, 0 };
    VkCommandPool pool; CK("vkCreateCommandPool", vkCreateCommandPool(dev, &cpi, NULL, &pool));
    VkCommandBufferAllocateInfo cai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
    VkCommandBuffer cb; CK("vkAllocateCommandBuffers", vkAllocateCommandBuffers(dev, &cai, &cb));
    VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkFence fence; CK("vkCreateFence", vkCreateFence(dev, &fci, NULL, &fence));

    VkBuffer buf; uint32_t *pix;
    VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, W * H * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE };
    CK("vkCreateBuffer", vkCreateBuffer(dev, &bi, NULL, &buf));
    VkMemoryRequirements mr; vkGetBufferMemoryRequirements(dev, buf, &mr);
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, mr.size, find_mt(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) };
    VkDeviceMemory mem; CK("vkAllocateMemory", vkAllocateMemory(dev, &mai, NULL, &mem));
    CK("vkBindBufferMemory", vkBindBufferMemory(dev, buf, mem, 0));
    CK("vkMapMemory", vkMapMemory(dev, mem, 0, VK_WHOLE_SIZE, 0, (void **)&pix));

    VkImageCreateInfo ii = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0, VK_IMAGE_TYPE_2D, VK_FORMAT_B8G8R8A8_UNORM, { W, H, 1 }, 1, 1,
        VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
        VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED };
    VkImage img; CK("vkCreateImage", vkCreateImage(dev, &ii, NULL, &img));
    VkMemoryRequirements imr; vkGetImageMemoryRequirements(dev, img, &imr);
    VkMemoryAllocateInfo imai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, imr.size, find_mt(imr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) };
    VkDeviceMemory imem; CK("image alloc", vkAllocateMemory(dev, &imai, NULL, &imem));
    CK("vkBindImageMemory", vkBindImageMemory(dev, img, imem, 0));
    VkImageSubresourceRange sr = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    VkAttachmentDescription ad = { 0, VK_FORMAT_B8G8R8A8_UNORM, VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE,
        VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL };
    VkAttachmentReference ar = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sp = { 0, VK_PIPELINE_BIND_POINT_GRAPHICS, 0, NULL, 1, &ar };
    VkRenderPassCreateInfo rpi = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, NULL, 0, 1, &ad, 1, &sp };
    VkRenderPass rp; CK("vkCreateRenderPass", vkCreateRenderPass(dev, &rpi, NULL, &rp));
    VkImageViewCreateInfo vi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, img, VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_B8G8R8A8_UNORM, { 0, 0, 0, 0 }, sr };
    VkImageView iv; CK("vkCreateImageView", vkCreateImageView(dev, &vi, NULL, &iv));
    VkFramebufferCreateInfo fbi = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, NULL, 0, rp, 1, &iv, W, H, 1 };
    VkFramebuffer fb; CK("vkCreateFramebuffer", vkCreateFramebuffer(dev, &fbi, NULL, &fb));

    VkShaderModuleCreateInfo smv = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof spin_vert_spv, spin_vert_spv };
    VkShaderModuleCreateInfo smf = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof spin_frag_spv, spin_frag_spv };
    VkShaderModule vs, fs;
    CK("vkCreateShaderModule vert", vkCreateShaderModule(dev, &smv, NULL, &vs));
    CK("vkCreateShaderModule frag", vkCreateShaderModule(dev, &smf, NULL, &fs));
    VkPushConstantRange pcr = { VK_SHADER_STAGE_VERTEX_BIT, 0, 8 };
    VkPipelineLayoutCreateInfo pli = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 0, NULL, 1, &pcr };
    VkPipelineLayout pl; CK("vkCreatePipelineLayout", vkCreatePipelineLayout(dev, &pli, NULL, &pl));
    VkPipelineShaderStageCreateInfo st[2] = {
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main" },
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main" } };
    VkPipelineVertexInputStateCreateInfo vin = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
    VkViewport vp = { 0, 0, W, H, 0, 1 }; VkRect2D sc = { { 0, 0 }, { W, H } };
    VkPipelineViewportStateCreateInfo vps = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, &vp, 1, &sc };
    VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, NULL, 0, VK_FALSE, VK_FALSE,
        VK_POLYGON_MODE_FILL, VK_CULL_MODE_NONE, VK_FRONT_FACE_COUNTER_CLOCKWISE, VK_FALSE, 0, 0, 0, 1.0f };
    VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, NULL, 0, VK_SAMPLE_COUNT_1_BIT };
    VkPipelineColorBlendAttachmentState cba = { VK_FALSE, 0, 0, 0, 0, 0, 0, 0xF };
    VkPipelineColorBlendStateCreateInfo cbs = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, NULL, 0, VK_FALSE, VK_LOGIC_OP_COPY, 1, &cba };
    VkGraphicsPipelineCreateInfo gpi = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, NULL, 0, 2, st, &vin, &ia, NULL, &vps, &rs, &ms, NULL, &cbs, NULL, pl, rp, 0 };
    VkPipeline pipe; CK("vkCreateGraphicsPipelines", vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gpi, NULL, &pipe));
    LOG("Vulkan ready, entering render loop (%.0f s)\n", seconds);

    BITMAPINFO bmi; memset(&bmi, 0, sizeof bmi);
    bmi.bmiHeader.biSize = sizeof bmi.bmiHeader; bmi.bmiHeader.biWidth = W; bmi.bmiHeader.biHeight = -H;      /* top-down */
    bmi.bmiHeader.biPlanes = 1; bmi.bmiHeader.biBitCount = 32; bmi.bmiHeader.biCompression = BI_RGB;
    HDC hdc = GetDC(hwnd);

    VkCommandBufferBeginInfo bbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cb };
    VkBufferImageCopy bic = { 0, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { 0, 0, 0 }, { W, H, 1 } };
    double t0 = qpc_ms(), tlast = t0, gpu_ms = 0, gpu_max = 0, pres_ms = 0; unsigned frames = 0, wframes = 0; int rc = 0;
    MSG msg;
    while (!g_quit && qpc_ms() - t0 < seconds * 1000.0) {
        while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) { if (msg.message == WM_QUIT) g_quit = 1; TranslateMessage(&msg); DispatchMessageA(&msg); }
        if (g_quit) break;
        double now = qpc_ms(), t = (now - t0) / 1000.0;
        float a = (float)(t * 1.5);
        VkClearValue cv; cv.color.float32[0] = 0.05f; cv.color.float32[1] = 0.05f + 0.05f * (float)(0.5 + 0.5 * __builtin_sin(t * 0.8)); cv.color.float32[2] = 0.15f; cv.color.float32[3] = 1.0f;
        float pc1[2] = { a, 1.0f }, pc2[2] = { -a * 1.7f, 0.5f };
        vkResetCommandBuffer(cb, 0);
        if (vkBeginCommandBuffer(cb, &bbi)) { rc = 20; LOG("begin failed\n"); break; }
        VkRenderPassBeginInfo rbi = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, NULL, rp, fb, { { 0, 0 }, { W, H } }, 1, &cv };
        vkCmdBeginRenderPass(cb, &rbi, VK_SUBPASS_CONTENTS_INLINE);
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
        vkCmdPushConstants(cb, pl, VK_SHADER_STAGE_VERTEX_BIT, 0, 8, pc1); vkCmdDraw(cb, 3, 1, 0, 0);
        vkCmdPushConstants(cb, pl, VK_SHADER_STAGE_VERTEX_BIT, 0, 8, pc2); vkCmdDraw(cb, 3, 1, 0, 0);
        vkCmdEndRenderPass(cb);
        vkCmdCopyImageToBuffer(cb, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf, 1, &bic);
        vkEndCommandBuffer(cb);
        double g0 = qpc_ms();
        if (vkQueueSubmit(q, 1, &si, fence)) { rc = 21; LOG("submit failed\n"); break; }
        if (vkWaitForFences(dev, 1, &fence, VK_TRUE, 5000000000ull)) { rc = 22; LOG("wait failed\n"); break; }
        vkResetFences(dev, 1, &fence);
        double g1 = qpc_ms(); gpu_ms += g1 - g0; if (g1 - g0 > gpu_max) gpu_max = g1 - g0;
        StretchDIBits(hdc, 0, 0, W, H, 0, 0, W, H, pix, &bmi, DIB_RGB_COLORS, SRCCOPY);
        double g2 = qpc_ms(); pres_ms += g2 - g1;
        frames++; wframes++;
        if (g2 - tlast >= 1000.0) {
            char title[160]; snprintf(title, sizeof title, "VideoCore VI (V3D 4.2) - GPU rendered - %.1f fps", wframes * 1000.0 / (g2 - tlast));
            SetWindowTextA(hwnd, title); tlast = g2; wframes = 0;
        }
    }
    double total = qpc_ms() - t0;
    LOG("RESULT: %s  frames=%u time=%.1fs avg_fps=%.1f avg_gpu_ms=%.2f max_gpu_ms=%.2f avg_present_ms=%.2f\n", rc ? "FAIL" : (frames ? "PASS" : "FAIL"), frames, total / 1000.0,
        frames * 1000.0 / total, frames ? gpu_ms / frames : 0.0, gpu_max, frames ? pres_ms / frames : 0.0);
    if (!rc && !frames) rc = 23;
    ReleaseDC(hwnd, hdc); DestroyWindow(hwnd);
    return rc;
}
