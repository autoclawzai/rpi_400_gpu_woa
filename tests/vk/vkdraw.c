/*
 * vkdraw.c - vertex buffer + texture sampling + depth test on the v3dv ICD / v3d.sys (Phase 4C).
 * 64x64 RGBA8 + D32 depth. 2x2 nearest texture (red green / blue white) uploaded with vkCmdCopyBufferToImage.
 *  draw A: fullscreen triangle z=0.5 sampling the texture across the screen
 *  draw B: fullscreen triangle z=0.8 (behind A) uv=(0,0): must be rejected completely by the depth test
 *  draw C: small triangle z=0.2 (in front) uv=(0,0.99) = blue texel
 * Expected: (8,8) red, (56,8) green, (8,56) blue, (56,56) white, (40,40) blue (draw C).
 * Usage: vkdraw.exe [path\to\vulkan_broadcom.dll]
 */
#define VK_NO_PROTOTYPES
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <vulkan/vulkan.h>
#include "draw_spv.h"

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

static VkDevice g_dev;
static PFN_vkCreateBuffer pCreateBuffer; static PFN_vkGetBufferMemoryRequirements pGetBMR; static PFN_vkAllocateMemory pAlloc;
static PFN_vkBindBufferMemory pBindB; static PFN_vkMapMemory pMap;
static int mkbuf(VkDeviceSize size, VkBufferUsageFlags usage, void **map, VkBuffer *b)
{
    VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, size, usage, VK_SHARING_MODE_EXCLUSIVE };
    if (pCreateBuffer(g_dev, &bi, NULL, b)) return 1;
    VkMemoryRequirements mr; pGetBMR(g_dev, *b, &mr);
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, mr.size, find_mt(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) };
    VkDeviceMemory m; if (pAlloc(g_dev, &mai, NULL, &m)) return 2;
    if (pBindB(g_dev, *b, m, 0)) return 3;
    if (pMap(g_dev, m, 0, VK_WHOLE_SIZE, 0, map)) return 4;
    return 0;
}
static int mkimg(PFN_vkCreateImage ci, PFN_vkGetImageMemoryRequirements gr, PFN_vkBindImageMemory bi, VkFormat fmt, uint32_t w, uint32_t h, VkImageUsageFlags u, VkImage *img)
{
    VkImageCreateInfo ii = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0, VK_IMAGE_TYPE_2D, fmt, { w, h, 1 }, 1, 1, VK_SAMPLE_COUNT_1_BIT,
        VK_IMAGE_TILING_OPTIMAL, u, VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED };
    if (ci(g_dev, &ii, NULL, img)) return 1;
    VkMemoryRequirements mr; gr(g_dev, *img, &mr);
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, mr.size, find_mt(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) };
    VkDeviceMemory m; if (pAlloc(g_dev, &mai, NULL, &m)) return 2;
    return bi(g_dev, *img, m, 0) ? 3 : 0;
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
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "vkdraw", 1, "none", 1, VK_API_VERSION_1_1 };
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
    g_dev = dev;
    dev_gdpa = (void *)vkGetDeviceProcAddr(dev, "vkGetDeviceProcAddr");
    DFN(vkGetDeviceQueue); DFN(vkCreateBuffer); DFN(vkGetBufferMemoryRequirements); DFN(vkAllocateMemory); DFN(vkBindBufferMemory);
    DFN(vkMapMemory); DFN(vkCreateCommandPool); DFN(vkAllocateCommandBuffers); DFN(vkBeginCommandBuffer); DFN(vkEndCommandBuffer);
    DFN(vkQueueSubmit); DFN(vkCreateFence); DFN(vkWaitForFences); DFN(vkCreateImage); DFN(vkGetImageMemoryRequirements);
    DFN(vkBindImageMemory); DFN(vkCmdCopyImageToBuffer); DFN(vkCmdCopyBufferToImage); DFN(vkCreateImageView); DFN(vkCreateRenderPass);
    DFN(vkCreateFramebuffer); DFN(vkCmdBeginRenderPass); DFN(vkCmdEndRenderPass); DFN(vkCreateShaderModule); DFN(vkCreatePipelineLayout);
    DFN(vkCreateGraphicsPipelines); DFN(vkCmdBindPipeline); DFN(vkCmdDraw); DFN(vkCmdPipelineBarrier); DFN(vkCreateSampler);
    DFN(vkCreateDescriptorSetLayout); DFN(vkCreateDescriptorPool); DFN(vkAllocateDescriptorSets); DFN(vkUpdateDescriptorSets);
    DFN(vkCmdBindDescriptorSets); DFN(vkCmdBindVertexBuffers);
    pCreateBuffer = vkCreateBuffer; pGetBMR = vkGetBufferMemoryRequirements; pAlloc = vkAllocateMemory; pBindB = vkBindBufferMemory; pMap = vkMapMemory;

    VkQueue q; vkGetDeviceQueue(dev, 0, 0, &q);
    VkCommandPoolCreateInfo cpi = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0, 0 };
    VkCommandPool pool; CK("vkCreateCommandPool", vkCreateCommandPool(dev, &cpi, NULL, &pool));
    VkCommandBufferAllocateInfo cai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
    VkCommandBuffer cb; CK("vkAllocateCommandBuffers", vkAllocateCommandBuffers(dev, &cai, &cb));
    VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkFence fence; CK("vkCreateFence", vkCreateFence(dev, &fci, NULL, &fence));

    /* host buffers: readback, texel staging, vertices */
    VkBuffer rb, sb, vb; uint32_t *rmap; uint32_t *smap; float *vmap;
    CK("readback buffer", mkbuf(16384, VK_BUFFER_USAGE_TRANSFER_DST_BIT, (void **)&rmap, &rb));
    CK("staging buffer", mkbuf(4096, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, (void **)&smap, &sb));
    CK("vertex buffer", mkbuf(4096, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, (void **)&vmap, &vb));
    memset(rmap, 0, 16384);
    smap[0] = 0xFF0000FF; smap[1] = 0xFF00FF00; smap[2] = 0xFFFF0000; smap[3] = 0xFFFFFFFF;    /* red green / blue white */
    static const float V[9][5] = {
        { -1, -1, 0.5f, 0, 0 }, { 3, -1, 0.5f, 2, 0 }, { -1, 3, 0.5f, 0, 2 },                  /* A */
        { -1, -1, 0.8f, 0, 0 }, { 3, -1, 0.8f, 0, 0 }, { -1, 3, 0.8f, 0, 0 },                  /* B */
        { 0.2f, 0.2f, 0.2f, 0, 0.99f }, { 0.9f, 0.2f, 0.2f, 0, 0.99f }, { 0.2f, 0.9f, 0.2f, 0, 0.99f } };   /* C */
    memcpy(vmap, V, sizeof V);

    /* images: color target, depth, texture */
    VkImage cimg, dimg, timg;
    CK("color image", mkimg(vkCreateImage, vkGetImageMemoryRequirements, vkBindImageMemory, VK_FORMAT_R8G8B8A8_UNORM, 64, 64, VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, &cimg));
    CK("depth image", mkimg(vkCreateImage, vkGetImageMemoryRequirements, vkBindImageMemory, VK_FORMAT_D32_SFLOAT, 64, 64, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, &dimg));
    CK("texture image", mkimg(vkCreateImage, vkGetImageMemoryRequirements, vkBindImageMemory, VK_FORMAT_R8G8B8A8_UNORM, 2, 2, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, &timg));
    VkImageSubresourceRange csr = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }, dsr = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1 };
    VkImageView cv_, dv_, tv_;
    VkImageViewCreateInfo vi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, cimg, VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, { 0, 0, 0, 0 }, csr };
    CK("color view", vkCreateImageView(dev, &vi, NULL, &cv_));
    vi.image = dimg; vi.format = VK_FORMAT_D32_SFLOAT; vi.subresourceRange = dsr;
    CK("depth view", vkCreateImageView(dev, &vi, NULL, &dv_));
    vi.image = timg; vi.format = VK_FORMAT_R8G8B8A8_UNORM; vi.subresourceRange = csr;
    CK("texture view", vkCreateImageView(dev, &vi, NULL, &tv_));

    /* render pass: color(clear->transfer src) + depth(clear) */
    VkAttachmentDescription ad[2] = {
        { 0, VK_FORMAT_R8G8B8A8_UNORM, VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE, VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL },
        { 0, VK_FORMAT_D32_SFLOAT, VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL } };
    VkAttachmentReference car = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL }, dar = { 1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sp = { 0, VK_PIPELINE_BIND_POINT_GRAPHICS, 0, NULL, 1, &car, NULL, &dar };
    VkRenderPassCreateInfo rpi = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, NULL, 0, 2, ad, 1, &sp };
    VkRenderPass rp; CK("vkCreateRenderPass", vkCreateRenderPass(dev, &rpi, NULL, &rp));
    VkImageView atts[2] = { cv_, dv_ };
    VkFramebufferCreateInfo fbi = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, NULL, 0, rp, 2, atts, 64, 64, 1 };
    VkFramebuffer fb; CK("vkCreateFramebuffer", vkCreateFramebuffer(dev, &fbi, NULL, &fb));

    /* sampler + descriptors */
    VkSamplerCreateInfo smi = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, NULL, 0, VK_FILTER_NEAREST, VK_FILTER_NEAREST, VK_SAMPLER_MIPMAP_MODE_NEAREST,
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, 0, VK_FALSE, 1, VK_FALSE, VK_COMPARE_OP_ALWAYS, 0, 0, VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK, VK_FALSE };
    VkSampler smp; CK("vkCreateSampler", vkCreateSampler(dev, &smi, NULL, &smp));
    VkDescriptorSetLayoutBinding dlb = { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL };
    VkDescriptorSetLayoutCreateInfo dli = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 1, &dlb };
    VkDescriptorSetLayout dsl; CK("vkCreateDescriptorSetLayout", vkCreateDescriptorSetLayout(dev, &dli, NULL, &dsl));
    VkDescriptorPoolSize dps = { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1 };
    VkDescriptorPoolCreateInfo dpi = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0, 1, 1, &dps };
    VkDescriptorPool dp; CK("vkCreateDescriptorPool", vkCreateDescriptorPool(dev, &dpi, NULL, &dp));
    VkDescriptorSetAllocateInfo dai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, dp, 1, &dsl };
    VkDescriptorSet ds; CK("vkAllocateDescriptorSets", vkAllocateDescriptorSets(dev, &dai, &ds));
    VkDescriptorImageInfo dii = { smp, tv_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    VkWriteDescriptorSet wds = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, ds, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &dii };
    vkUpdateDescriptorSets(dev, 1, &wds, 0, NULL);

    /* pipeline */
    VkShaderModuleCreateInfo smv = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof draw_vert_spv, draw_vert_spv };
    VkShaderModuleCreateInfo smf = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof draw_frag_spv, draw_frag_spv };
    VkShaderModule vs, fs;
    CK("vkCreateShaderModule vert", vkCreateShaderModule(dev, &smv, NULL, &vs));
    CK("vkCreateShaderModule frag", vkCreateShaderModule(dev, &smf, NULL, &fs));
    VkPipelineLayoutCreateInfo pli = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &dsl };
    VkPipelineLayout pl; CK("vkCreatePipelineLayout", vkCreatePipelineLayout(dev, &pli, NULL, &pl));
    VkPipelineShaderStageCreateInfo st[2] = {
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main" },
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main" } };
    VkVertexInputBindingDescription vbd = { 0, 20, VK_VERTEX_INPUT_RATE_VERTEX };
    VkVertexInputAttributeDescription vad[2] = { { 0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0 }, { 1, 0, VK_FORMAT_R32G32_SFLOAT, 12 } };
    VkPipelineVertexInputStateCreateInfo vin = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, NULL, 0, 1, &vbd, 2, vad };
    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
    VkViewport vp = { 0, 0, 64, 64, 0, 1 }; VkRect2D sc = { { 0, 0 }, { 64, 64 } };
    VkPipelineViewportStateCreateInfo vps = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, &vp, 1, &sc };
    VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, NULL, 0, VK_FALSE, VK_FALSE,
        VK_POLYGON_MODE_FILL, VK_CULL_MODE_NONE, VK_FRONT_FACE_COUNTER_CLOCKWISE, VK_FALSE, 0, 0, 0, 1.0f };
    VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, NULL, 0, VK_SAMPLE_COUNT_1_BIT };
    VkPipelineDepthStencilStateCreateInfo dss = { VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, NULL, 0, VK_TRUE, VK_TRUE, VK_COMPARE_OP_LESS };
    VkPipelineColorBlendAttachmentState cba = { VK_FALSE, 0, 0, 0, 0, 0, 0, 0xF };
    VkPipelineColorBlendStateCreateInfo cbs = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, NULL, 0, VK_FALSE, VK_LOGIC_OP_COPY, 1, &cba };
    VkGraphicsPipelineCreateInfo gpi = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, NULL, 0, 2, st, &vin, &ia, NULL, &vps, &rs, &ms, &dss, &cbs, NULL, pl, rp, 0 };
    VkPipeline pipe; CK("vkCreateGraphicsPipelines", vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gpi, NULL, &pipe));

    /* record */
    VkCommandBufferBeginInfo bbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    CK("begin", vkBeginCommandBuffer(cb, &bbi));
    VkImageMemoryBarrier b1 = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, 0, timg, csr };
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b1);
    VkBufferImageCopy tcp = { 0, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { 0, 0, 0 }, { 2, 2, 1 } };
    vkCmdCopyBufferToImage(cb, sb, timg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &tcp);
    VkImageMemoryBarrier b2 = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0, 0, timg, csr };
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, NULL, 0, NULL, 1, &b2);
    VkClearValue cvs[2]; memset(cvs, 0, sizeof cvs);
    cvs[0].color.float32[3] = 1.0f; cvs[1].depthStencil.depth = 1.0f;     /* black, depth 1 */
    VkRenderPassBeginInfo rbi = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, NULL, rp, fb, { { 0, 0 }, { 64, 64 } }, 2, cvs };
    vkCmdBeginRenderPass(cb, &rbi, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pl, 0, 1, &ds, 0, NULL);
    VkDeviceSize off = 0; vkCmdBindVertexBuffers(cb, 0, 1, &vb, &off);
    vkCmdDraw(cb, 3, 1, 0, 0);
    vkCmdDraw(cb, 3, 1, 3, 0);
    vkCmdDraw(cb, 3, 1, 6, 0);
    vkCmdEndRenderPass(cb);
    VkBufferImageCopy bic = { 0, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { 0, 0, 0 }, { 64, 64, 1 } };
    vkCmdCopyImageToBuffer(cb, cimg, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb, 1, &bic);
    CK("end", vkEndCommandBuffer(cb));
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cb };
    CK("submit", vkQueueSubmit(q, 1, &si, fence));
    CK("wait", vkWaitForFences(dev, 1, &fence, VK_TRUE, 5000000000ull));

    struct { int x, y; uint32_t want; const char *name; } chk[] = {
        { 8, 8, 0xFF0000FF, "top-left red" }, { 56, 8, 0xFF00FF00, "top-right green (depth rejects B)" },
        { 8, 56, 0xFFFF0000, "bottom-left blue" }, { 56, 56, 0xFFFFFFFF, "bottom-right white" }, { 40, 40, 0xFFFF0000, "draw C blue (in front)" } };
    int fails = 0;
    for (int i = 0; i < 5; i++) {
        uint32_t got = rmap[chk[i].y * 64 + chk[i].x];
        printf("(%2d,%2d) %-34s want 0x%08x got 0x%08x %s\n", chk[i].x, chk[i].y, chk[i].name, chk[i].want, got, got == chk[i].want ? "ok" : "BAD");
        fails += got != chk[i].want;
    }
    for (int y = 0; y < 64; y += 8) { for (int x = 0; x < 64; x += 4) { uint32_t p = rmap[y * 64 + x];
        putchar(p == 0xFF0000FF ? 'R' : p == 0xFF00FF00 ? 'G' : p == 0xFFFF0000 ? 'B' : p == 0xFFFFFFFF ? 'W' : p == 0xFF000000 ? '.' : '?'); } putchar('\n'); }
    printf("RESULT: %s (%d bad)\n", fails ? "FAIL" : "PASS", fails);
    return fails ? 20 : 0;
}
