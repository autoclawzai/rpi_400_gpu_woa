/*
 * vkmsaa.c - 4x MSAA with render-pass resolve on the v3dv ICD / v3d.sys (Phase 4C).
 * Same triangle as vktri (top-left half, blue on green) rendered into a 4-sample image and resolved into a 64x64 RGBA8 image.
 * Interior pixels must be pure blue/green, the diagonal edge must contain blended pixels (proof that sampling is real).
 * Usage: vkmsaa.exe [path\to\vulkan_broadcom.dll]     env V3D_SHIM_LOG=<file>
 */
#define VK_NO_PROTOTYPES
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <vulkan/vulkan.h>
#include "tri_spv.h"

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
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "vktri", 1, "none", 1, VK_API_VERSION_1_1 };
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
    DFN(vkQueueSubmit); DFN(vkCreateFence); DFN(vkWaitForFences); DFN(vkCreateImage); DFN(vkGetImageMemoryRequirements);
    DFN(vkBindImageMemory); DFN(vkCmdCopyImageToBuffer); DFN(vkCreateImageView); DFN(vkCreateRenderPass); DFN(vkCreateFramebuffer);
    DFN(vkCmdBeginRenderPass); DFN(vkCmdEndRenderPass); DFN(vkCreateShaderModule); DFN(vkCreatePipelineLayout);
    DFN(vkCreateGraphicsPipelines); DFN(vkCmdBindPipeline); DFN(vkCmdDraw);

    VkQueue q; vkGetDeviceQueue(dev, 0, 0, &q);
    VkCommandPoolCreateInfo cpi = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0, 0 };
    VkCommandPool pool; CK("vkCreateCommandPool", vkCreateCommandPool(dev, &cpi, NULL, &pool));
    VkCommandBufferAllocateInfo cai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
    VkCommandBuffer cb; CK("vkAllocateCommandBuffers", vkAllocateCommandBuffers(dev, &cai, &cb));
    VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkFence fence; CK("vkCreateFence", vkCreateFence(dev, &fci, NULL, &fence));

    VkBuffer buf; uint32_t *map;
    VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, 16384, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE };
    CK("vkCreateBuffer", vkCreateBuffer(dev, &bi, NULL, &buf));
    VkMemoryRequirements mr; vkGetBufferMemoryRequirements(dev, buf, &mr);
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, mr.size, find_mt(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) };
    VkDeviceMemory mem; CK("vkAllocateMemory", vkAllocateMemory(dev, &mai, NULL, &mem));
    CK("vkBindBufferMemory", vkBindBufferMemory(dev, buf, mem, 0));
    CK("vkMapMemory", vkMapMemory(dev, mem, 0, VK_WHOLE_SIZE, 0, (void **)&map));
    memset(map, 0, 16384);

    VkImageCreateInfo ii = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0, VK_IMAGE_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, { 64, 64, 1 }, 1, 1,
        VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
        VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED };
    VkImage img; CK("vkCreateImage", vkCreateImage(dev, &ii, NULL, &img));
    VkMemoryRequirements imr; vkGetImageMemoryRequirements(dev, img, &imr);
    VkMemoryAllocateInfo imai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, imr.size, find_mt(imr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) };
    VkDeviceMemory imem; CK("image alloc", vkAllocateMemory(dev, &imai, NULL, &imem));
    CK("vkBindImageMemory", vkBindImageMemory(dev, img, imem, 0));
    VkImageSubresourceRange sr = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    VkImageCreateInfo mi = ii; mi.samples = VK_SAMPLE_COUNT_4_BIT; mi.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    VkImage mimg; CK("vkCreateImage msaa", vkCreateImage(dev, &mi, NULL, &mimg));
    VkMemoryRequirements mimr; vkGetImageMemoryRequirements(dev, mimg, &mimr);
    VkMemoryAllocateInfo mimai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, mimr.size, find_mt(mimr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) };
    VkDeviceMemory mimem; CK("msaa alloc", vkAllocateMemory(dev, &mimai, NULL, &mimem));
    CK("vkBindImageMemory msaa", vkBindImageMemory(dev, mimg, mimem, 0));

    VkAttachmentDescription ad[2] = {
        { 0, VK_FORMAT_R8G8B8A8_UNORM, VK_SAMPLE_COUNT_4_BIT, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_DONT_CARE,
          VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL },
        { 0, VK_FORMAT_R8G8B8A8_UNORM, VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_STORE,
          VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL } };
    VkAttachmentReference ar = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL }, rr = { 1, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sp = { 0, VK_PIPELINE_BIND_POINT_GRAPHICS, 0, NULL, 1, &ar, &rr };
    VkRenderPassCreateInfo rpi = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, NULL, 0, 2, ad, 1, &sp };
    VkRenderPass rp; CK("vkCreateRenderPass", vkCreateRenderPass(dev, &rpi, NULL, &rp));
    VkImageViewCreateInfo vi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, mimg, VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, { 0, 0, 0, 0 }, sr };
    VkImageView views[2];
    CK("vkCreateImageView msaa", vkCreateImageView(dev, &vi, NULL, &views[0]));
    vi.image = img;
    CK("vkCreateImageView resolve", vkCreateImageView(dev, &vi, NULL, &views[1]));
    VkFramebufferCreateInfo fbi = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, NULL, 0, rp, 2, views, 64, 64, 1 };
    VkFramebuffer fb; CK("vkCreateFramebuffer", vkCreateFramebuffer(dev, &fbi, NULL, &fb));

    VkShaderModuleCreateInfo smv = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof tri_vert_spv, tri_vert_spv };
    VkShaderModuleCreateInfo smf = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof tri_frag_spv, tri_frag_spv };
    VkShaderModule vs, fs;
    CK("vkCreateShaderModule vert", vkCreateShaderModule(dev, &smv, NULL, &vs));
    CK("vkCreateShaderModule frag", vkCreateShaderModule(dev, &smf, NULL, &fs));
    VkPipelineLayoutCreateInfo pli = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    VkPipelineLayout pl; CK("vkCreatePipelineLayout", vkCreatePipelineLayout(dev, &pli, NULL, &pl));
    VkPipelineShaderStageCreateInfo st[2] = {
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main" },
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main" } };
    VkPipelineVertexInputStateCreateInfo vin = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
    VkViewport vp = { 0, 0, 64, 64, 0, 1 }; VkRect2D sc = { { 0, 0 }, { 64, 64 } };
    VkPipelineViewportStateCreateInfo vps = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, &vp, 1, &sc };
    VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, NULL, 0, VK_FALSE, VK_FALSE,
        VK_POLYGON_MODE_FILL, VK_CULL_MODE_NONE, VK_FRONT_FACE_COUNTER_CLOCKWISE, VK_FALSE, 0, 0, 0, 1.0f };
    VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, NULL, 0, VK_SAMPLE_COUNT_4_BIT };
    VkPipelineColorBlendAttachmentState cba = { VK_FALSE, 0, 0, 0, 0, 0, 0, 0xF };
    VkPipelineColorBlendStateCreateInfo cbs = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, NULL, 0, VK_FALSE, VK_LOGIC_OP_COPY, 1, &cba };
    VkGraphicsPipelineCreateInfo gpi = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, NULL, 0, 2, st, &vin, &ia, NULL, &vps, &rs, &ms, NULL, &cbs, NULL, pl, rp, 0 };
    VkPipeline pipe; CK("vkCreateGraphicsPipelines", vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gpi, NULL, &pipe));

    VkCommandBufferBeginInfo bbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    CK("begin", vkBeginCommandBuffer(cb, &bbi));
    VkClearValue cv[2]; memset(cv, 0, sizeof cv); cv[0].color.float32[1] = 1.0f; cv[0].color.float32[3] = 1.0f;
    VkRenderPassBeginInfo rbi = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, NULL, rp, fb, { { 0, 0 }, { 64, 64 } }, 2, cv };
    vkCmdBeginRenderPass(cb, &rbi, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    vkCmdDraw(cb, 3, 1, 0, 0);
    vkCmdEndRenderPass(cb);
    VkBufferImageCopy bic = { 0, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { 0, 0, 0 }, { 64, 64, 1 } };
    vkCmdCopyImageToBuffer(cb, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf, 1, &bic);
    CK("end", vkEndCommandBuffer(cb));
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cb };
    CK("submit", vkQueueSubmit(q, 1, &si, fence));
    CK("wait", vkWaitForFences(dev, 1, &fence, VK_TRUE, 5000000000ull));

    int blue = 0, green = 0, other = 0;
    for (int i = 0; i < 4096; i++) { if (map[i] == 0xFFFF0000) blue++; else if (map[i] == 0xFF00FF00) green++; else other++; }
    printf("pixels: pure blue=%d pure green=%d blended=%d  (8,8)=0x%08x (56,56)=0x%08x\n", blue, green, other, map[8 * 64 + 8], map[56 * 64 + 56]);
    for (int y = 0; y < 64; y += 4) { for (int x = 0; x < 64; x += 2) { uint32_t p = map[y * 64 + x];
        putchar(p == 0xFFFF0000 ? 'B' : p == 0xFF00FF00 ? '.' : '+'); } putchar('\n'); }
    /* a blended edge pixel should be a mix: blue channel and green channel both between the pure values */
    int mixed = 0;
    for (int i = 0; i < 4096; i++) { uint32_t p = map[i]; uint32_t b = (p >> 16) & 0xff, g = (p >> 8) & 0xff; if (b > 0 && b < 255 && g > 0 && g < 255) mixed++; }
    printf("mixed-colour edge pixels: %d\n", mixed);
    int ok = map[8 * 64 + 8] == 0xFFFF0000 && map[56 * 64 + 56] == 0xFF00FF00 && blue > 1800 && blue < 2200 && other >= 40 && other <= 200 && mixed >= 40;
    printf("RESULT: %s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 20;
}
