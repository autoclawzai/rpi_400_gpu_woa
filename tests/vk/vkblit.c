/*
 * vkblit.c - image copy / blit (TFU path) on the v3dv ICD / v3d.sys (Phase 4C, TFU layout check).
 * For each size: pattern buffer -> image A (vkCmdCopyBufferToImage), A -> B (vkCmdCopyImage), A -> C (vkCmdBlitImage 1:1),
 * then B and C -> buffer and compare with the pattern. Check V3D_SHIM_LOG for SUBMIT_TFU lines.
 * Usage: vkblit.exe [path\to\vulkan_broadcom.dll]
 */
#define VK_NO_PROTOTYPES
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <vulkan/vulkan.h>

static PFN_vkVoidFunction (VKAPI_PTR *icd_gipa)(VkInstance, const char *);
static PFN_vkVoidFunction (VKAPI_PTR *dev_gdpa)(VkDevice, const char *);
#define CK(name, r) do { VkResult _r = (r); if (_r) { printf("%-36s -> %d  <== FAILED\n", name, (int)_r); fflush(stdout); return 10; } } while (0)
#define IFN(n) PFN_##n n = (PFN_##n)icd_gipa(inst, #n); if (!n) { printf("missing %s\n", #n); return 11; }
#define DFN(n) PFN_##n n = (PFN_##n)dev_gdpa(dev, #n); if (!n) { printf("missing %s\n", #n); return 12; }

static VkPhysicalDeviceMemoryProperties mp;
static uint32_t find_mt(uint32_t bits, VkMemoryPropertyFlags want)
{
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++) if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) return i;
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++) if (bits & (1u << i)) return i;
    return 0;
}
static VkDevice dev;
static PFN_vkCreateBuffer pCB; static PFN_vkGetBufferMemoryRequirements pGBR; static PFN_vkAllocateMemory pAM; static PFN_vkBindBufferMemory pBB; static PFN_vkMapMemory pMM;
static PFN_vkCreateImage pCI; static PFN_vkGetImageMemoryRequirements pGIR; static PFN_vkBindImageMemory pBI;
static int mkbuf(VkDeviceSize size, void **map, VkBuffer *b)
{
    VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE };
    if (pCB(dev, &bi, NULL, b)) return 1;
    VkMemoryRequirements mr; pGBR(dev, *b, &mr);
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, mr.size, find_mt(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) };
    VkDeviceMemory m; if (pAM(dev, &mai, NULL, &m)) return 2;
    if (pBB(dev, *b, m, 0)) return 3;
    return pMM(dev, m, 0, VK_WHOLE_SIZE, 0, map) ? 4 : 0;
}
static int mkimg(uint32_t w, uint32_t h, VkImage *img)
{
    VkImageCreateInfo ii = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0, VK_IMAGE_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, { w, h, 1 }, 1, 1, VK_SAMPLE_COUNT_1_BIT,
        VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED };
    if (pCI(dev, &ii, NULL, img)) return 1;
    VkMemoryRequirements mr; pGIR(dev, *img, &mr);
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, mr.size, find_mt(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) };
    VkDeviceMemory m; if (pAM(dev, &mai, NULL, &m)) return 2;
    return pBI(dev, *img, m, 0) ? 3 : 0;
}

int main(int argc, char **argv)
{
    HMODULE h = LoadLibraryA(argc > 1 ? argv[1] : "vulkan_broadcom.dll");
    if (!h) { printf("LoadLibrary failed: %lu\n", GetLastError()); return 1; }
    icd_gipa = (void *)GetProcAddress(h, "vk_icdGetInstanceProcAddr");
    uint32_t (*neg)(uint32_t *) = (void *)GetProcAddress(h, "vk_icdNegotiateLoaderICDInterfaceVersion");
    uint32_t ver = 5; if (neg) neg(&ver);
    VkInstance inst = NULL;
    PFN_vkCreateInstance vkCreateInstance = (PFN_vkCreateInstance)icd_gipa(NULL, "vkCreateInstance");
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "vkblit", 1, "none", 1, VK_API_VERSION_1_1 };
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app };
    CK("vkCreateInstance", vkCreateInstance(&ici, NULL, &inst));
    IFN(vkEnumeratePhysicalDevices); IFN(vkGetPhysicalDeviceMemoryProperties); IFN(vkCreateDevice); IFN(vkGetDeviceProcAddr);
    uint32_t n = 1; VkPhysicalDevice pd;
    VkResult r = vkEnumeratePhysicalDevices(inst, &n, &pd); CK("enumerate", r == VK_INCOMPLETE ? VK_SUCCESS : r);
    vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    float prio = 1.0f;
    VkDeviceQueueCreateInfo dq = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, 0, 1, &prio };
    VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, NULL, 0, 1, &dq };
    CK("vkCreateDevice", vkCreateDevice(pd, &dci, NULL, &dev));
    dev_gdpa = (void *)vkGetDeviceProcAddr(dev, "vkGetDeviceProcAddr");
    DFN(vkGetDeviceQueue); DFN(vkCreateBuffer); DFN(vkGetBufferMemoryRequirements); DFN(vkAllocateMemory); DFN(vkBindBufferMemory);
    DFN(vkMapMemory); DFN(vkCreateCommandPool); DFN(vkAllocateCommandBuffers); DFN(vkBeginCommandBuffer); DFN(vkEndCommandBuffer);
    DFN(vkQueueSubmit); DFN(vkCreateFence); DFN(vkWaitForFences); DFN(vkResetFences); DFN(vkResetCommandBuffer); DFN(vkCreateImage);
    DFN(vkGetImageMemoryRequirements); DFN(vkBindImageMemory); DFN(vkCmdCopyBufferToImage); DFN(vkCmdCopyImageToBuffer);
    DFN(vkCmdCopyImage); DFN(vkCmdBlitImage); DFN(vkCmdPipelineBarrier);
    pCB = vkCreateBuffer; pGBR = vkGetBufferMemoryRequirements; pAM = vkAllocateMemory; pBB = vkBindBufferMemory; pMM = vkMapMemory;
    pCI = vkCreateImage; pGIR = vkGetImageMemoryRequirements; pBI = vkBindImageMemory;
    VkQueue q; vkGetDeviceQueue(dev, 0, 0, &q);
    VkCommandPoolCreateInfo cpi = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, 0 };
    VkCommandPool pool; CK("pool", vkCreateCommandPool(dev, &cpi, NULL, &pool));
    VkCommandBufferAllocateInfo cai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
    VkCommandBuffer cb; CK("cmdbuf", vkAllocateCommandBuffers(dev, &cai, &cb));
    VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkFence fence; CK("fence", vkCreateFence(dev, &fci, NULL, &fence));
    VkCommandBufferBeginInfo bbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cb };
    VkMemoryBarrier mb = { VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT };
#define BAR() vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, NULL, 0, NULL)
#define SUBMIT(tag) do { CK(tag " end", vkEndCommandBuffer(cb)); CK(tag " submit", vkQueueSubmit(q, 1, &si, fence)); \
        CK(tag " wait", vkWaitForFences(dev, 1, &fence, VK_TRUE, 8000000000ull)); vkResetFences(dev, 1, &fence); vkResetCommandBuffer(cb, 0); } while (0)

    static const uint32_t sizes[][2] = { { 64, 64 }, { 100, 60 }, { 256, 256 }, { 512, 128 } };
    int fails = 0;
    for (int s = 0; s < 4; s++) {
        uint32_t w = sizes[s][0], hh = sizes[s][1], px = w * hh;
        VkBuffer sb, rb; uint32_t *smap, *rmap; VkImage A, B, C;
        CK("buf", mkbuf(px * 4, (void **)&smap, &sb)); CK("buf", mkbuf(px * 4, (void **)&rmap, &rb));
        CK("imgA", mkimg(w, hh, &A)); CK("imgB", mkimg(w, hh, &B)); CK("imgC", mkimg(w, hh, &C));
        for (uint32_t y = 0; y < hh; y++) for (uint32_t x = 0; x < w; x++) smap[y * w + x] = 0xFF000000u | (y << 12) | (x << 2) | (x & 3);
        VkImageSubresourceLayers sl = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        VkBufferImageCopy bic = { 0, 0, 0, sl, { 0, 0, 0 }, { w, hh, 1 } };
        VkImageCopy ic = { sl, { 0, 0, 0 }, sl, { 0, 0, 0 }, { w, hh, 1 } };
        VkImageBlit ib = { sl, { { 0, 0, 0 }, { (int)w, (int)hh, 1 } }, sl, { { 0, 0, 0 }, { (int)w, (int)hh, 1 } } };
        CK("s begin", vkBeginCommandBuffer(cb, &bbi));
        vkCmdCopyBufferToImage(cb, sb, A, VK_IMAGE_LAYOUT_GENERAL, 1, &bic); BAR();
        vkCmdCopyImage(cb, A, VK_IMAGE_LAYOUT_GENERAL, B, VK_IMAGE_LAYOUT_GENERAL, 1, &ic); BAR();
        vkCmdBlitImage(cb, A, VK_IMAGE_LAYOUT_GENERAL, C, VK_IMAGE_LAYOUT_GENERAL, 1, &ib, VK_FILTER_NEAREST); BAR();
        SUBMIT("upload+copy+blit");
        const char *nm[2] = { "CopyImage", "BlitImage" }; VkImage im[2] = { B, C };
        for (int k = 0; k < 2; k++) {
            memset(rmap, 0, px * 4);
            CK("r begin", vkBeginCommandBuffer(cb, &bbi));
            vkCmdCopyImageToBuffer(cb, im[k], VK_IMAGE_LAYOUT_GENERAL, rb, 1, &bic);
            SUBMIT("readback");
            uint32_t bad = 0, first = 0xffffffff;
            for (uint32_t i = 0; i < px; i++) if (rmap[i] != smap[i]) { if (!bad) first = i; bad++; }
            printf("%4ux%-4u %-9s %s (%u/%u bad", w, hh, nm[k], bad ? "FAIL" : "PASS", bad, px);
            if (bad) printf(", first at (%u,%u) got 0x%08x want 0x%08x", first % w, first / w, rmap[first], smap[first]);
            printf(")\n"); fflush(stdout);
            fails += bad != 0;
        }
    }
    printf("RESULT: %s (%d failed)\n", fails ? "FAIL" : "PASS", fails);
    return fails ? 20 : 0;
}
