/*
 * vkcompute.c - minimal Vulkan compute smoke test that talks straight to the v3dv ICD (no loader).
 * Steps: load ICD -> instance -> physical device -> device -> buffer -> compute pipeline -> dispatch -> fence -> verify.
 * Build (clang-cl, ARM64):  clang-cl /MT /O1 /I<mesa>\include vkcompute.c /Fe:vkcompute.exe
 * Run: vkcompute.exe [path\to\vulkan_broadcom.dll]   (set V3D_SHIM_LOG=<file> for shim diagnostics)
 */
#define VK_NO_PROTOTYPES
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <vulkan/vulkan.h>
#include "fill_spv.h"

#define STEP(name, r) do { VkResult _r = (r); printf("%-34s -> %d%s\n", name, (int)_r, _r ? "  <== FAILED" : ""); fflush(stdout); if (_r) return 10; } while (0)

static PFN_vkVoidFunction (VKAPI_PTR *icd_gipa)(VkInstance, const char *);
static PFN_vkVoidFunction (VKAPI_PTR *dev_gdpa)(VkDevice, const char *);
#define IFN(inst, n) PFN_##n n = (PFN_##n)icd_gipa(inst, #n); if (!n) { printf("missing %s\n", #n); return 11; }
#define DFN(dev, n) PFN_##n n = (PFN_##n)dev_gdpa(dev, #n); if (!n) { printf("missing %s\n", #n); return 12; }

int main(int argc, char **argv)
{
    const char *dll = argc > 1 ? argv[1] : "vulkan_broadcom.dll";
    HMODULE h = LoadLibraryA(dll);
    if (!h) { printf("LoadLibrary(%s) failed: %lu\n", dll, GetLastError()); return 1; }
    icd_gipa = (void *)GetProcAddress(h, "vk_icdGetInstanceProcAddr");
    uint32_t (*neg)(uint32_t *) = (void *)GetProcAddress(h, "vk_icdNegotiateLoaderICDInterfaceVersion");
    uint32_t ver = 5; if (neg) neg(&ver);
    printf("ICD interface version %u\n", ver);

    IFN(NULL, vkCreateInstance);
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "vkcompute", 1, "none", 1, VK_API_VERSION_1_1 };
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app };
    VkInstance inst;
    STEP("vkCreateInstance", vkCreateInstance(&ici, NULL, &inst));

    IFN(inst, vkEnumeratePhysicalDevices); IFN(inst, vkGetPhysicalDeviceProperties); IFN(inst, vkGetPhysicalDeviceMemoryProperties);
    IFN(inst, vkGetPhysicalDeviceQueueFamilyProperties); IFN(inst, vkCreateDevice); IFN(inst, vkGetDeviceProcAddr);
    uint32_t n = 1; VkPhysicalDevice pd;
    VkResult r = vkEnumeratePhysicalDevices(inst, &n, &pd);
    STEP("vkEnumeratePhysicalDevices", r == VK_INCOMPLETE ? VK_SUCCESS : r);
    VkPhysicalDeviceProperties pp; vkGetPhysicalDeviceProperties(pd, &pp);
    printf("device: %s  api %u.%u.%u\n", pp.deviceName, VK_VERSION_MAJOR(pp.apiVersion), VK_VERSION_MINOR(pp.apiVersion), VK_VERSION_PATCH(pp.apiVersion));
    VkPhysicalDeviceMemoryProperties mp; vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    uint32_t mt = 0xffffffff;
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
        if ((mp.memoryTypes[i].propertyFlags & (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) == (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) { mt = i; break; }
    printf("memory types %u, using %u (heap size %llu MB)\n", mp.memoryTypeCount, mt, (unsigned long long)(mp.memoryHeaps[0].size >> 20));
    uint32_t qn = 1; VkQueueFamilyProperties qf; vkGetPhysicalDeviceQueueFamilyProperties(pd, &qn, &qf);
    printf("queue family 0: flags 0x%x count %u\n", qf.queueFlags, qf.queueCount);

    float prio = 1.0f;
    VkDeviceQueueCreateInfo dq = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, 0, 1, &prio };
    VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, NULL, 0, 1, &dq };
    VkDevice dev;
    STEP("vkCreateDevice", vkCreateDevice(pd, &dci, NULL, &dev));
    dev_gdpa = (void *)vkGetDeviceProcAddr(dev, "vkGetDeviceProcAddr");
    DFN(dev, vkGetDeviceQueue); DFN(dev, vkCreateBuffer); DFN(dev, vkGetBufferMemoryRequirements); DFN(dev, vkAllocateMemory);
    DFN(dev, vkBindBufferMemory); DFN(dev, vkMapMemory); DFN(dev, vkCreateShaderModule); DFN(dev, vkCreateDescriptorSetLayout);
    DFN(dev, vkCreatePipelineLayout); DFN(dev, vkCreateComputePipelines); DFN(dev, vkCreateDescriptorPool); DFN(dev, vkAllocateDescriptorSets);
    DFN(dev, vkUpdateDescriptorSets); DFN(dev, vkCreateCommandPool); DFN(dev, vkAllocateCommandBuffers); DFN(dev, vkBeginCommandBuffer);
    DFN(dev, vkCmdBindPipeline); DFN(dev, vkCmdBindDescriptorSets); DFN(dev, vkCmdDispatch); DFN(dev, vkEndCommandBuffer);
    DFN(dev, vkCreateFence); DFN(dev, vkQueueSubmit); DFN(dev, vkWaitForFences); DFN(dev, vkDeviceWaitIdle);
    VkQueue q; vkGetDeviceQueue(dev, 0, 0, &q);

    enum { N = 64 };
    VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, N * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_SHARING_MODE_EXCLUSIVE };
    VkBuffer buf; STEP("vkCreateBuffer", vkCreateBuffer(dev, &bci, NULL, &buf));
    VkMemoryRequirements mr; vkGetBufferMemoryRequirements(dev, buf, &mr);
    printf("buffer reqs: size %llu align %llu typeBits 0x%x\n", (unsigned long long)mr.size, (unsigned long long)mr.alignment, mr.memoryTypeBits);
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, mr.size, mt };
    VkDeviceMemory mem; STEP("vkAllocateMemory", vkAllocateMemory(dev, &mai, NULL, &mem));
    STEP("vkBindBufferMemory", vkBindBufferMemory(dev, buf, mem, 0));
    uint32_t *p; STEP("vkMapMemory", vkMapMemory(dev, mem, 0, VK_WHOLE_SIZE, 0, (void **)&p));
    for (int i = 0; i < N; i++) p[i] = 0xdeadbeef;

    VkShaderModuleCreateInfo smi = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof fill_spv, fill_spv };
    VkShaderModule sm; STEP("vkCreateShaderModule", vkCreateShaderModule(dev, &smi, NULL, &sm));
    VkDescriptorSetLayoutBinding b0 = { 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT };
    VkDescriptorSetLayoutCreateInfo dli = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 1, &b0 };
    VkDescriptorSetLayout dsl; STEP("vkCreateDescriptorSetLayout", vkCreateDescriptorSetLayout(dev, &dli, NULL, &dsl));
    VkPipelineLayoutCreateInfo pli = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &dsl };
    VkPipelineLayout pl; STEP("vkCreatePipelineLayout", vkCreatePipelineLayout(dev, &pli, NULL, &pl));
    VkComputePipelineCreateInfo cpi = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
    cpi.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO; cpi.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT; cpi.stage.module = sm; cpi.stage.pName = "main";
    cpi.layout = pl; cpi.basePipelineIndex = -1;
    VkPipeline pipe; STEP("vkCreateComputePipelines (compile)", vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &cpi, NULL, &pipe));

    VkDescriptorPoolSize ps = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 };
    VkDescriptorPoolCreateInfo dpi = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0, 1, 1, &ps };
    VkDescriptorPool dp; STEP("vkCreateDescriptorPool", vkCreateDescriptorPool(dev, &dpi, NULL, &dp));
    VkDescriptorSetAllocateInfo dai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, dp, 1, &dsl };
    VkDescriptorSet ds; STEP("vkAllocateDescriptorSets", vkAllocateDescriptorSets(dev, &dai, &ds));
    VkDescriptorBufferInfo dbi = { buf, 0, VK_WHOLE_SIZE };
    VkWriteDescriptorSet wds = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, ds, 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &dbi };
    vkUpdateDescriptorSets(dev, 1, &wds, 0, NULL);

    VkCommandPoolCreateInfo cpci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0, 0 };
    VkCommandPool cp; STEP("vkCreateCommandPool", vkCreateCommandPool(dev, &cpci, NULL, &cp));
    VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, cp, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
    VkCommandBuffer cb; STEP("vkAllocateCommandBuffers", vkAllocateCommandBuffers(dev, &cbai, &cb));
    VkCommandBufferBeginInfo cbbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    STEP("vkBeginCommandBuffer", vkBeginCommandBuffer(cb, &cbbi));
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &ds, 0, NULL);
    vkCmdDispatch(cb, N / 16, 1, 1);
    STEP("vkEndCommandBuffer", vkEndCommandBuffer(cb));

    VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkFence fence; STEP("vkCreateFence", vkCreateFence(dev, &fci, NULL, &fence));
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cb };
    STEP("vkQueueSubmit (CSD)", vkQueueSubmit(q, 1, &si, fence));
    { VkResult wr = vkWaitForFences(dev, 1, &fence, VK_TRUE, 5000000000ull);
      printf("%-34s -> %d%s\n", "vkWaitForFences", (int)wr, wr ? "  <== FAILED (dumping buffer anyway)" : ""); fflush(stdout);
      if (wr) { for (int i = 0; i < 4; i++) printf("  buf[%d]=0x%08x\n", i, p[i]); } }

    int bad = 0;
    for (int i = 0; i < N; i++) { uint32_t want = (uint32_t)i * 3u + 0xCAFE0000u; if (p[i] != want) { if (bad < 8) printf("  mismatch [%d] got 0x%08x want 0x%08x\n", i, p[i], want); bad++; } }
    printf("RESULT: %s (%d/%d mismatches)  first=0x%08x last=0x%08x\n", bad ? "FAIL" : "PASS", bad, N, p[0], p[N - 1]);
    return bad ? 2 : 0;
}
