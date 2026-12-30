/*
 * vkgfx.c - Vulkan graphics-path smoke test for the v3dv ICD on v3d.sys (Phase 4C). No loader: loads the ICD directly.
 *  T1 vkCmdFillBuffer          T2 vkCmdCopyBuffer
 *  T3 vkCmdClearColorImage + vkCmdCopyImageToBuffer (readback)
 *  T4 render pass (LOAD_OP_CLEAR) on a 64x64 RGBA8 image + copy to buffer   (binner + renderer)
 * Usage: vkgfx.exe [path\to\vulkan_broadcom.dll]     env V3D_SHIM_LOG=<file> for shim diagnostics
 */
#define VK_NO_PROTOTYPES
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <vulkan/vulkan.h>

static PFN_vkVoidFunction (VKAPI_PTR *icd_gipa)(VkInstance, const char *);
static PFN_vkVoidFunction (VKAPI_PTR *dev_gdpa)(VkDevice, const char *);
#define CK(name, r) do { VkResult _r = (r); printf("%-36s -> %d%s\n", name, (int)_r, _r ? "  <== FAILED" : ""); fflush(stdout); if (_r) return 10; } while (0)
#define IFN(n) PFN_##n n = (PFN_##n)icd_gipa(inst, #n); if (!n) { printf("missing %s\n", #n); return 11; }
#define DFN(n) PFN_##n n = (PFN_##n)dev_gdpa(dev, #n); if (!n) { printf("missing %s\n", #n); return 12; }

static VkPhysicalDeviceMemoryProperties mp;
static uint32_t find_mt(uint32_t bits, VkMemoryPropertyFlags want)
{
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) return i;
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++) if (bits & (1u << i)) return i;
    return 0;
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
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "vkgfx", 1, "none", 1, VK_API_VERSION_1_1 };
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app };
    CK("vkCreateInstance", vkCreateInstance(&ici, NULL, &inst));
    IFN(vkEnumeratePhysicalDevices); IFN(vkGetPhysicalDeviceMemoryProperties); IFN(vkCreateDevice); IFN(vkGetDeviceProcAddr);
    uint32_t n = 1; VkPhysicalDevice pd;
    VkResult r = vkEnumeratePhysicalDevices(inst, &n, &pd);
    CK("vkEnumeratePhysicalDevices", r == VK_INCOMPLETE ? VK_SUCCESS : r);
    vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    float prio = 1.0f;
    VkDeviceQueueCreateInfo dq = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, 0, 1, &prio };
    VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, NULL, 0, 1, &dq };
    VkDevice dev;
    CK("vkCreateDevice", vkCreateDevice(pd, &dci, NULL, &dev));
    dev_gdpa = (void *)vkGetDeviceProcAddr(dev, "vkGetDeviceProcAddr");
    DFN(vkGetDeviceQueue); DFN(vkCreateBuffer); DFN(vkGetBufferMemoryRequirements); DFN(vkAllocateMemory); DFN(vkBindBufferMemory);
    DFN(vkMapMemory); DFN(vkCreateCommandPool); DFN(vkAllocateCommandBuffers); DFN(vkBeginCommandBuffer); DFN(vkEndCommandBuffer);
    DFN(vkQueueSubmit); DFN(vkCreateFence); DFN(vkWaitForFences); DFN(vkResetFences); DFN(vkCmdFillBuffer); DFN(vkCmdCopyBuffer);
    DFN(vkCreateImage); DFN(vkGetImageMemoryRequirements); DFN(vkBindImageMemory); DFN(vkCmdClearColorImage);
    DFN(vkCmdCopyImageToBuffer); DFN(vkCmdPipelineBarrier); DFN(vkCreateImageView); DFN(vkCreateRenderPass);
    DFN(vkCreateFramebuffer); DFN(vkCmdBeginRenderPass); DFN(vkCmdEndRenderPass); DFN(vkResetCommandBuffer);

    VkQueue q; vkGetDeviceQueue(dev, 0, 0, &q);
    VkCommandPoolCreateInfo cpi = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, 0 };
    VkCommandPool pool; CK("vkCreateCommandPool", vkCreateCommandPool(dev, &cpi, NULL, &pool));
    VkCommandBufferAllocateInfo cai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
    VkCommandBuffer cb; CK("vkAllocateCommandBuffers", vkAllocateCommandBuffers(dev, &cai, &cb));
    VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkFence fence; CK("vkCreateFence", vkCreateFence(dev, &fci, NULL, &fence));

    /* two 4 KB host buffers A, B */
    VkBuffer buf[2]; uint32_t *map[2];
    for (int i = 0; i < 2; i++) {
        VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, 16384, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE };
        CK("vkCreateBuffer", vkCreateBuffer(dev, &bi, NULL, &buf[i]));
        VkMemoryRequirements mr; vkGetBufferMemoryRequirements(dev, buf[i], &mr);
        VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, mr.size, find_mt(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) };
        VkDeviceMemory mem; CK("vkAllocateMemory", vkAllocateMemory(dev, &mai, NULL, &mem));
        CK("vkBindBufferMemory", vkBindBufferMemory(dev, buf[i], mem, 0));
        CK("vkMapMemory", vkMapMemory(dev, mem, 0, VK_WHOLE_SIZE, 0, (void **)&map[i]));
        memset(map[i], 0, 16384);
    }
    VkCommandBufferBeginInfo bbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cb };
#define RUN(name) do { CK(name " end", vkEndCommandBuffer(cb)); CK(name " submit", vkQueueSubmit(q, 1, &si, fence)); \
        CK(name " wait", vkWaitForFences(dev, 1, &fence, VK_TRUE, 5000000000ull)); vkResetFences(dev, 1, &fence); vkResetCommandBuffer(cb, 0); } while (0)
    int fails = 0;

    /* T1 fill */
    CK("T1 begin", vkBeginCommandBuffer(cb, &bbi));
    vkCmdFillBuffer(cb, buf[0], 0, 4096, 0xDEADBEEF);
    RUN("T1 fill");
    { int bad = 0; for (int i = 0; i < 1024; i++) if (map[0][i] != 0xDEADBEEF) bad++;
      printf("T1 FillBuffer: %s (%d/1024 bad, first=0x%08x)\n", bad ? "FAIL" : "PASS", bad, map[0][0]); fails += bad != 0; }

    /* T2 copy A -> B */
    CK("T2 begin", vkBeginCommandBuffer(cb, &bbi));
    VkBufferCopy bc = { 0, 0, 4096 };
    vkCmdCopyBuffer(cb, buf[0], buf[1], 1, &bc);
    RUN("T2 copy");
    { int bad = 0; for (int i = 0; i < 1024; i++) if (map[1][i] != 0xDEADBEEF) bad++;
      printf("T2 CopyBuffer: %s (%d/1024 bad, first=0x%08x)\n", bad ? "FAIL" : "PASS", bad, map[1][0]); fails += bad != 0; }

    /* image 64x64 RGBA8 */
    VkImageCreateInfo ii = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0, VK_IMAGE_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, { 64, 64, 1 }, 1, 1,
        VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
        VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED };
    VkImage img; CK("vkCreateImage", vkCreateImage(dev, &ii, NULL, &img));
    VkMemoryRequirements imr; vkGetImageMemoryRequirements(dev, img, &imr);
    VkMemoryAllocateInfo imai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, imr.size, find_mt(imr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) };
    VkDeviceMemory imem; CK("image alloc", vkAllocateMemory(dev, &imai, NULL, &imem));
    CK("vkBindImageMemory", vkBindImageMemory(dev, img, imem, 0));
    VkImageSubresourceRange sr = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    VkBufferImageCopy bic = { 0, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { 0, 0, 0 }, { 64, 64, 1 } };

    /* T3 clear + readback */
    memset(map[1], 0, 16384);
    CK("T3 begin", vkBeginCommandBuffer(cb, &bbi));
    VkImageMemoryBarrier b1 = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, 0, img, sr };
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b1);
    VkClearColorValue cc; cc.float32[0] = 1.0f; cc.float32[1] = 0.0f; cc.float32[2] = 0.0f; cc.float32[3] = 1.0f;     /* red -> 0xFF0000FF */
    vkCmdClearColorImage(cb, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &cc, 1, &sr);
    VkImageMemoryBarrier b2 = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0, 0, img, sr };
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b2);
    vkCmdCopyImageToBuffer(cb, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf[1], 1, &bic);
    RUN("T3 clear");
    { int bad = 0; for (int i = 0; i < 4096; i++) if (map[1][i] != 0xFF0000FF) bad++;
      printf("T3 ClearColorImage: %s (%d/4096 bad, px0=0x%08x px4095=0x%08x)\n", bad ? "FAIL" : "PASS", bad, map[1][0], map[1][4095]); fails += bad != 0; }

    /* T4 render pass clear (green) */
    memset(map[1], 0, 16384);
    VkAttachmentDescription ad = { 0, VK_FORMAT_R8G8B8A8_UNORM, VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE,
        VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL };
    VkAttachmentReference ar = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sp = { 0, VK_PIPELINE_BIND_POINT_GRAPHICS, 0, NULL, 1, &ar };
    VkRenderPassCreateInfo rpi = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, NULL, 0, 1, &ad, 1, &sp };
    VkRenderPass rp; CK("vkCreateRenderPass", vkCreateRenderPass(dev, &rpi, NULL, &rp));
    VkImageViewCreateInfo vi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, img, VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, { 0, 0, 0, 0 }, sr };
    VkImageView iv; CK("vkCreateImageView", vkCreateImageView(dev, &vi, NULL, &iv));
    VkFramebufferCreateInfo fbi = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, NULL, 0, rp, 1, &iv, 64, 64, 1 };
    VkFramebuffer fb; CK("vkCreateFramebuffer", vkCreateFramebuffer(dev, &fbi, NULL, &fb));
    CK("T4 begin", vkBeginCommandBuffer(cb, &bbi));
    VkClearValue cv; cv.color.float32[0] = 0.0f; cv.color.float32[1] = 1.0f; cv.color.float32[2] = 0.0f; cv.color.float32[3] = 1.0f;   /* 0xFF00FF00 */
    VkRenderPassBeginInfo rbi = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, NULL, rp, fb, { { 0, 0 }, { 64, 64 } }, 1, &cv };
    vkCmdBeginRenderPass(cb, &rbi, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdEndRenderPass(cb);
    vkCmdCopyImageToBuffer(cb, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf[1], 1, &bic);
    RUN("T4 renderpass");
    { int bad = 0; for (int i = 0; i < 4096; i++) if (map[1][i] != 0xFF00FF00) bad++;
      printf("T4 RenderPass clear: %s (%d/4096 bad, px0=0x%08x px4095=0x%08x)\n", bad ? "FAIL" : "PASS", bad, map[1][0], map[1][4095]); fails += bad != 0; }

    printf("RESULT: %s (%d failed)\n", fails ? "FAIL" : "PASS", fails);
    return fails ? 20 : 0;
}
