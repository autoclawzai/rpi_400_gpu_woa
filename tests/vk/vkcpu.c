/*
 * vkcpu.c - CPU-queue jobs (DRM SUBMIT_CPU emulation in the shim) on the v3dv ICD / v3d.sys (Phase 4C).
 *  T1 timestamp queries: vkCmdResetQueryPool + 2x vkCmdWriteTimestamp, vkGetQueryPoolResults(64|WAIT), vkCmdCopyQueryPoolResults
 *  T2 vkCmdDispatchIndirect {4,1,1}: 64 elements written by the fill shader
 *  T3 vkCmdDispatchIndirect {2,1,1}: only the first 32 elements are written (workgroup counts rewritten from the buffer)
 * Usage: vkcpu.exe [path\to\vulkan_broadcom.dll]     env V3D_SHIM_LOG=<file>
 */
#define VK_NO_PROTOTYPES
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <vulkan/vulkan.h>
#include "fill_spv.h"

static PFN_vkVoidFunction (VKAPI_PTR *icd_gipa)(VkInstance, const char *);
static PFN_vkVoidFunction (VKAPI_PTR *dev_gdpa)(VkDevice, const char *);
#define CK(name, r) do { VkResult _r = (r); if (_r) { printf("%-36s -> %d  <== FAILED\n", name, (int)_r); fflush(stdout); return 10; } } while (0)
#define IFN(n) PFN_##n n = (PFN_##n)icd_gipa(inst, #n); if (!n) { printf("missing %s\n", #n); return 11; }
#define DFN(n) PFN_##n n = (PFN_##n)dev_gdpa(dev, #n); if (!n) { printf("missing %s\n", #n); return 12; }

static VkPhysicalDeviceMemoryProperties mp;
static uint32_t find_mt(uint32_t bits, VkMemoryPropertyFlags want)
{
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++) if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) return i;
    return 0;
}
static VkDevice dev;
static PFN_vkCreateBuffer pCB; static PFN_vkGetBufferMemoryRequirements pGBR; static PFN_vkAllocateMemory pAM; static PFN_vkBindBufferMemory pBB; static PFN_vkMapMemory pMM;
static int mkbuf(VkDeviceSize size, VkBufferUsageFlags u, void **map, VkBuffer *b)
{
    VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, size, u, VK_SHARING_MODE_EXCLUSIVE };
    if (pCB(dev, &bi, NULL, b)) return 1;
    VkMemoryRequirements mr; pGBR(dev, *b, &mr);
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, mr.size, find_mt(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) };
    VkDeviceMemory m; if (pAM(dev, &mai, NULL, &m)) return 2;
    if (pBB(dev, *b, m, 0)) return 3;
    return pMM(dev, m, 0, VK_WHOLE_SIZE, 0, map) ? 4 : 0;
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
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "vkcpu", 1, "none", 1, VK_API_VERSION_1_1 };
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app };
    CK("vkCreateInstance", vkCreateInstance(&ici, NULL, &inst));
    IFN(vkEnumeratePhysicalDevices); IFN(vkGetPhysicalDeviceMemoryProperties); IFN(vkCreateDevice); IFN(vkGetDeviceProcAddr);
    IFN(vkGetPhysicalDeviceQueueFamilyProperties);
    uint32_t n = 1; VkPhysicalDevice pd;
    VkResult r = vkEnumeratePhysicalDevices(inst, &n, &pd); CK("enumerate", r == VK_INCOMPLETE ? VK_SUCCESS : r);
    vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    uint32_t qn = 1; VkQueueFamilyProperties qf; vkGetPhysicalDeviceQueueFamilyProperties(pd, &qn, &qf);
    printf("queue family 0: flags 0x%x timestampValidBits %u\n", qf.queueFlags, qf.timestampValidBits);
    float prio = 1.0f;
    VkDeviceQueueCreateInfo dq = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, 0, 1, &prio };
    VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, NULL, 0, 1, &dq };
    CK("vkCreateDevice", vkCreateDevice(pd, &dci, NULL, &dev));
    dev_gdpa = (void *)vkGetDeviceProcAddr(dev, "vkGetDeviceProcAddr");
    DFN(vkGetDeviceQueue); DFN(vkCreateBuffer); DFN(vkGetBufferMemoryRequirements); DFN(vkAllocateMemory); DFN(vkBindBufferMemory);
    DFN(vkMapMemory); DFN(vkCreateCommandPool); DFN(vkAllocateCommandBuffers); DFN(vkBeginCommandBuffer); DFN(vkEndCommandBuffer);
    DFN(vkQueueSubmit); DFN(vkCreateFence); DFN(vkWaitForFences); DFN(vkResetFences); DFN(vkResetCommandBuffer);
    DFN(vkCreateQueryPool); DFN(vkCmdResetQueryPool); DFN(vkCmdWriteTimestamp); DFN(vkGetQueryPoolResults); DFN(vkCmdCopyQueryPoolResults);
    DFN(vkCmdFillBuffer); DFN(vkCreateShaderModule); DFN(vkCreateDescriptorSetLayout); DFN(vkCreatePipelineLayout);
    DFN(vkCreateComputePipelines); DFN(vkCreateDescriptorPool); DFN(vkAllocateDescriptorSets); DFN(vkUpdateDescriptorSets);
    DFN(vkCmdBindPipeline); DFN(vkCmdBindDescriptorSets); DFN(vkCmdDispatchIndirect);
    pCB = vkCreateBuffer; pGBR = vkGetBufferMemoryRequirements; pAM = vkAllocateMemory; pBB = vkBindBufferMemory; pMM = vkMapMemory;
    VkQueue q; vkGetDeviceQueue(dev, 0, 0, &q);
    VkCommandPoolCreateInfo cpi = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, 0 };
    VkCommandPool pool; CK("pool", vkCreateCommandPool(dev, &cpi, NULL, &pool));
    VkCommandBufferAllocateInfo cai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
    VkCommandBuffer cb; CK("cmdbuf", vkAllocateCommandBuffers(dev, &cai, &cb));
    VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkFence fence; CK("fence", vkCreateFence(dev, &fci, NULL, &fence));
    VkCommandBufferBeginInfo bbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cb };
#define SUBMIT(tag) do { CK(tag " end", vkEndCommandBuffer(cb)); CK(tag " submit", vkQueueSubmit(q, 1, &si, fence)); \
        CK(tag " wait", vkWaitForFences(dev, 1, &fence, VK_TRUE, 8000000000ull)); vkResetFences(dev, 1, &fence); vkResetCommandBuffer(cb, 0); } while (0)
    int fails = 0;

    /* ---- T1 timestamp queries ---- */
    {
        VkQueryPoolCreateInfo qi = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, NULL, 0, VK_QUERY_TYPE_TIMESTAMP, 2 };
        VkQueryPool qp; CK("vkCreateQueryPool", vkCreateQueryPool(dev, &qi, NULL, &qp));
        VkBuffer fb, rb; uint32_t *fmap; uint64_t *rmap;
        CK("fill buf", mkbuf(65536, VK_BUFFER_USAGE_TRANSFER_DST_BIT, (void **)&fmap, &fb));
        CK("res buf", mkbuf(4096, VK_BUFFER_USAGE_TRANSFER_DST_BIT, (void **)&rmap, &rb));
        memset(rmap, 0xEE, 64);
        CK("T1 begin", vkBeginCommandBuffer(cb, &bbi));
        vkCmdResetQueryPool(cb, qp, 0, 2);
        vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, qp, 0);
        vkCmdFillBuffer(cb, fb, 0, 65536, 0x12345678);
        vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, qp, 1);
        vkCmdCopyQueryPoolResults(cb, qp, 0, 2, rb, 0, 16, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
        SUBMIT("T1");
        uint64_t res[4] = { 0 };
        VkResult gr = vkGetQueryPoolResults(dev, qp, 0, 2, sizeof res, res, 16, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
        printf("T1 vkGetQueryPoolResults=%d  t0=%llu avail=%llu t1=%llu avail=%llu\n", (int)gr, (unsigned long long)res[0], (unsigned long long)res[1], (unsigned long long)res[2], (unsigned long long)res[3]);
        printf("T1 CopyQueryPoolResults  t0=%llu avail=%llu t1=%llu avail=%llu\n", (unsigned long long)rmap[0], (unsigned long long)rmap[1], (unsigned long long)rmap[2], (unsigned long long)rmap[3]);
        int ok = gr == VK_SUCCESS && res[0] > 0 && res[2] >= res[0] && res[1] == 1 && res[3] == 1 &&
                 rmap[1] == 1 && rmap[3] == 1 && rmap[0] > 0 && rmap[2] >= rmap[0] && fmap[0] == 0x12345678 && fmap[16383] == 0x12345678;
        printf("T1 timestamp queries: %s\n", ok ? "PASS" : "FAIL"); fflush(stdout); fails += !ok;
    }

    /* ---- T2/T3 indirect dispatch ---- */
    {
        VkBuffer ob, ib; uint32_t *omap, *imap;
        CK("out buf", mkbuf(64 * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, (void **)&omap, &ob));
        CK("ind buf", mkbuf(256, VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT, (void **)&imap, &ib));
        VkShaderModuleCreateInfo smi = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof fill_spv, fill_spv };
        VkShaderModule sm; CK("shader", vkCreateShaderModule(dev, &smi, NULL, &sm));
        VkDescriptorSetLayoutBinding b0 = { 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT };
        VkDescriptorSetLayoutCreateInfo dli = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 1, &b0 };
        VkDescriptorSetLayout dsl; CK("dsl", vkCreateDescriptorSetLayout(dev, &dli, NULL, &dsl));
        VkPipelineLayoutCreateInfo pli = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &dsl };
        VkPipelineLayout pl; CK("pl", vkCreatePipelineLayout(dev, &pli, NULL, &pl));
        VkComputePipelineCreateInfo cp = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
        cp.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO; cp.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT; cp.stage.module = sm; cp.stage.pName = "main";
        cp.layout = pl; cp.basePipelineIndex = -1;
        VkPipeline pipe; CK("pipeline", vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &cp, NULL, &pipe));
        VkDescriptorPoolSize ps = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 };
        VkDescriptorPoolCreateInfo dpi = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0, 1, 1, &ps };
        VkDescriptorPool dp; CK("dpool", vkCreateDescriptorPool(dev, &dpi, NULL, &dp));
        VkDescriptorSetAllocateInfo dai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, dp, 1, &dsl };
        VkDescriptorSet ds; CK("dset", vkAllocateDescriptorSets(dev, &dai, &ds));
        VkDescriptorBufferInfo dbi = { ob, 0, VK_WHOLE_SIZE };
        VkWriteDescriptorSet wds = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, ds, 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &dbi };
        vkUpdateDescriptorSets(dev, 1, &wds, 0, NULL);

        static const uint32_t groups[2] = { 4, 2 };
        for (int t = 0; t < 2; t++) {
            for (int i = 0; i < 64; i++) omap[i] = 0xdeadbeef;
            imap[0] = groups[t]; imap[1] = 1; imap[2] = 1;
            CK("ind begin", vkBeginCommandBuffer(cb, &bbi));
            vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
            vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &ds, 0, NULL);
            vkCmdDispatchIndirect(cb, ib, 0);
            SUBMIT("indirect dispatch");
            uint32_t done = groups[t] * 16; int bad = 0;
            for (uint32_t i = 0; i < 64; i++) {
                uint32_t want = i < done ? i * 3u + 0xCAFE0000u : 0xdeadbeef;
                if (omap[i] != want) { if (bad < 4) printf("  mismatch [%u] got 0x%08x want 0x%08x\n", i, omap[i], want); bad++; }
            }
            printf("T%d DispatchIndirect {%u,1,1}: %s (%d/64 bad)\n", t + 2, groups[t], bad ? "FAIL" : "PASS", bad); fflush(stdout);
            fails += bad != 0;
        }
    }
    printf("RESULT: %s (%d failed)\n", fails ? "FAIL" : "PASS", fails);
    return fails ? 20 : 0;
}
