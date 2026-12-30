/*
 * vkenum.c - Vulkan LOADER test (vulkan-1.dll finds the v3dv ICD through the registry / VK_DRIVER_FILES).
 * Prints instance version, layers/extensions, every physical device with properties, limits, memory heaps and queue families,
 * then creates a logical device and runs one fill + readback through the loader dispatch.
 * Usage: vkenum.exe        (vulkan-1.dll next to the exe or in the DLL search path)
 */
#define VK_NO_PROTOTYPES
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdlib.h>
#include <vulkan/vulkan.h>

#define CK(name, r) do { VkResult _r = (r); printf("%-34s -> %d%s\n", name, (int)_r, _r ? "  <== FAILED" : ""); fflush(stdout); if (_r) return 10; } while (0)

int main(void)
{
    HMODULE h = LoadLibraryA("vulkan-1.dll");
    if (!h) { printf("LoadLibrary(vulkan-1.dll) failed: %lu\n", GetLastError()); return 1; }
    PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)GetProcAddress(h, "vkGetInstanceProcAddr");
    if (!gipa) { printf("no vkGetInstanceProcAddr\n"); return 2; }
    char path[MAX_PATH]; GetModuleFileNameA(h, path, MAX_PATH); printf("loader: %s\n", path);
    { char e[512]; DWORD n = GetEnvironmentVariableA("VK_DRIVER_FILES", e, sizeof e); if (n && n < sizeof e) printf("VK_DRIVER_FILES=%s\n", e); }

    PFN_vkEnumerateInstanceVersion eiv = (PFN_vkEnumerateInstanceVersion)gipa(NULL, "vkEnumerateInstanceVersion");
    uint32_t iv = VK_API_VERSION_1_0; if (eiv) eiv(&iv);
    printf("instance version: %u.%u.%u\n", VK_VERSION_MAJOR(iv), VK_VERSION_MINOR(iv), VK_VERSION_PATCH(iv));
    PFN_vkEnumerateInstanceExtensionProperties eie = (PFN_vkEnumerateInstanceExtensionProperties)gipa(NULL, "vkEnumerateInstanceExtensionProperties");
    uint32_t ne = 0; eie(NULL, &ne, NULL); printf("instance extensions: %u\n", ne);

    PFN_vkCreateInstance ci = (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "vkenum", 1, "none", 1, VK_API_VERSION_1_1 };
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app };
    VkInstance inst; CK("vkCreateInstance", ci(&ici, NULL, &inst));
#define I(n) PFN_##n n = (PFN_##n)gipa(inst, #n); if (!n) { printf("missing %s\n", #n); return 11; }
    I(vkEnumeratePhysicalDevices); I(vkGetPhysicalDeviceProperties); I(vkGetPhysicalDeviceMemoryProperties);
    I(vkGetPhysicalDeviceQueueFamilyProperties); I(vkEnumerateDeviceExtensionProperties); I(vkCreateDevice); I(vkGetDeviceProcAddr);
    I(vkGetPhysicalDeviceFeatures); I(vkDestroyInstance);
    uint32_t nd = 0; CK("vkEnumeratePhysicalDevices (count)", vkEnumeratePhysicalDevices(inst, &nd, NULL));
    printf("physical devices: %u\n", nd);
    if (nd == 0) { printf("RESULT: FAIL (loader found no ICD/device)\n"); return 20; }
    VkPhysicalDevice *pds = calloc(nd, sizeof *pds);
    CK("vkEnumeratePhysicalDevices", vkEnumeratePhysicalDevices(inst, &nd, pds));
    for (uint32_t d = 0; d < nd; d++) {
        VkPhysicalDeviceProperties p; vkGetPhysicalDeviceProperties(pds[d], &p);
        printf("\n[%u] %s\n    type %d  vendor 0x%04x  device 0x%08x  api %u.%u.%u  driver 0x%08x\n", d, p.deviceName, (int)p.deviceType, p.vendorID, p.deviceID,
               VK_VERSION_MAJOR(p.apiVersion), VK_VERSION_MINOR(p.apiVersion), VK_VERSION_PATCH(p.apiVersion), p.driverVersion);
        printf("    maxImageDimension2D %u  maxBoundDescriptorSets %u  maxComputeWorkGroupInvocations %u  maxColorAttachments %u\n",
               p.limits.maxImageDimension2D, p.limits.maxBoundDescriptorSets, p.limits.maxComputeWorkGroupInvocations, p.limits.maxColorAttachments);
        VkPhysicalDeviceMemoryProperties mp; vkGetPhysicalDeviceMemoryProperties(pds[d], &mp);
        for (uint32_t i = 0; i < mp.memoryHeapCount; i++) printf("    heap %u: %llu MB flags 0x%x\n", i, (unsigned long long)(mp.memoryHeaps[i].size >> 20), mp.memoryHeaps[i].flags);
        for (uint32_t i = 0; i < mp.memoryTypeCount; i++) printf("    type %u: heap %u flags 0x%x\n", i, mp.memoryTypes[i].heapIndex, mp.memoryTypes[i].propertyFlags);
        uint32_t nq = 0; vkGetPhysicalDeviceQueueFamilyProperties(pds[d], &nq, NULL);
        VkQueueFamilyProperties *qf = calloc(nq, sizeof *qf); vkGetPhysicalDeviceQueueFamilyProperties(pds[d], &nq, qf);
        for (uint32_t i = 0; i < nq; i++) printf("    queue family %u: flags 0x%x count %u\n", i, qf[i].queueFlags, qf[i].queueCount);
        uint32_t nx = 0; vkEnumerateDeviceExtensionProperties(pds[d], NULL, &nx, NULL);
        printf("    device extensions: %u\n", nx);
        free(qf);
    }

    /* logical device through the loader + one fill */
    float prio = 1.0f;
    VkDeviceQueueCreateInfo dq = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, 0, 1, &prio };
    VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, NULL, 0, 1, &dq };
    VkDevice dev; printf("\n"); CK("vkCreateDevice", vkCreateDevice(pds[0], &dci, NULL, &dev));
#define D(n) PFN_##n n = (PFN_##n)vkGetDeviceProcAddr(dev, #n); if (!n) { printf("missing %s\n", #n); return 12; }
    D(vkGetDeviceQueue); D(vkCreateBuffer); D(vkGetBufferMemoryRequirements); D(vkAllocateMemory); D(vkBindBufferMemory); D(vkMapMemory);
    D(vkCreateCommandPool); D(vkAllocateCommandBuffers); D(vkBeginCommandBuffer); D(vkEndCommandBuffer); D(vkCmdFillBuffer);
    D(vkQueueSubmit); D(vkQueueWaitIdle);
    VkPhysicalDeviceMemoryProperties mp; vkGetPhysicalDeviceMemoryProperties(pds[0], &mp);
    VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, 4096, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE };
    VkBuffer buf; CK("vkCreateBuffer", vkCreateBuffer(dev, &bi, NULL, &buf));
    VkMemoryRequirements mr; vkGetBufferMemoryRequirements(dev, buf, &mr);
    uint32_t mt = 0;
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++) if ((mr.memoryTypeBits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & 6) == 6) { mt = i; break; }
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, mr.size, mt };
    VkDeviceMemory mem; CK("vkAllocateMemory", vkAllocateMemory(dev, &mai, NULL, &mem));
    CK("vkBindBufferMemory", vkBindBufferMemory(dev, buf, mem, 0));
    uint32_t *m; CK("vkMapMemory", vkMapMemory(dev, mem, 0, VK_WHOLE_SIZE, 0, (void **)&m));
    memset(m, 0, 4096);
    VkQueue q; vkGetDeviceQueue(dev, 0, 0, &q);
    VkCommandPoolCreateInfo cpi = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0, 0 };
    VkCommandPool pool; CK("vkCreateCommandPool", vkCreateCommandPool(dev, &cpi, NULL, &pool));
    VkCommandBufferAllocateInfo cai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
    VkCommandBuffer cb; CK("vkAllocateCommandBuffers", vkAllocateCommandBuffers(dev, &cai, &cb));
    VkCommandBufferBeginInfo bbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    CK("vkBeginCommandBuffer", vkBeginCommandBuffer(cb, &bbi));
    vkCmdFillBuffer(cb, buf, 0, 4096, 0xA5A5F00Du);
    CK("vkEndCommandBuffer", vkEndCommandBuffer(cb));
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cb };
    CK("vkQueueSubmit", vkQueueSubmit(q, 1, &si, VK_NULL_HANDLE));
    CK("vkQueueWaitIdle", vkQueueWaitIdle(q));
    int bad = 0; for (int i = 0; i < 1024; i++) if (m[i] != 0xA5A5F00Du) bad++;
    printf("fill through loader: %s (%d/1024 bad)\n", bad ? "FAIL" : "PASS", bad);
    printf("RESULT: %s\n", bad ? "FAIL" : "PASS");
    return bad ? 20 : 0;
}
