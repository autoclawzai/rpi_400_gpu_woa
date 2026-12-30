/* vkprobe.c - bisects the vulkaninfo crash: calls the *2 query entry points (what vulkaninfo uses) one step at a time via the loader.
 * Each step prints its name BEFORE the call, so the last line printed before a crash names the culprit.
 * Usage: vkprobe.exe [path\to\vulkan-1.dll] */
#define VK_NO_PROTOTYPES
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <vulkan/vulkan.h>
#define STEP(s) do { printf("step: %s\n", s); fflush(stdout); } while (0)
static void *gp; static PFN_vkGetInstanceProcAddr gipa;
int main(int argc, char **argv)
{
    HMODULE h = LoadLibraryA(argc > 1 ? argv[1] : "vulkan-1.dll");
    if (!h) { printf("no loader\n"); return 1; }
    gipa = (PFN_vkGetInstanceProcAddr)GetProcAddress(h, "vkGetInstanceProcAddr");
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "vkprobe", 1, "none", 1, VK_API_VERSION_1_3 };
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app };
    VkInstance inst; STEP("vkCreateInstance");
    if (((PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance"))(&ici, NULL, &inst)) return 2;
#define I(n) PFN_##n n = (PFN_##n)gipa(inst, #n)
    I(vkEnumeratePhysicalDevices); I(vkGetPhysicalDeviceProperties2); I(vkGetPhysicalDeviceFeatures2); I(vkGetPhysicalDeviceMemoryProperties2);
    I(vkGetPhysicalDeviceQueueFamilyProperties2); I(vkGetPhysicalDeviceFormatProperties2); I(vkGetPhysicalDeviceImageFormatProperties2);
    I(vkGetPhysicalDeviceSparseImageFormatProperties2); I(vkEnumerateDeviceExtensionProperties); I(vkEnumerateDeviceLayerProperties);
    I(vkGetPhysicalDeviceExternalBufferProperties); I(vkGetPhysicalDeviceExternalFenceProperties); I(vkGetPhysicalDeviceExternalSemaphoreProperties);
    I(vkGetPhysicalDeviceToolProperties); I(vkEnumeratePhysicalDeviceGroups);
    uint32_t n = 1; VkPhysicalDevice pd; STEP("EnumeratePhysicalDevices"); vkEnumeratePhysicalDevices(inst, &n, &pd);

    STEP("EnumeratePhysicalDeviceGroups"); { uint32_t g = 0; vkEnumeratePhysicalDeviceGroups(inst, &g, NULL); printf("  groups %u\n", g); }
    STEP("EnumerateDeviceLayerProperties"); { uint32_t l = 0; vkEnumerateDeviceLayerProperties(pd, &l, NULL); printf("  layers %u\n", l); }
    STEP("EnumerateDeviceExtensionProperties"); { uint32_t e = 0; vkEnumerateDeviceExtensionProperties(pd, NULL, &e, NULL); printf("  ext %u\n", e); }

    STEP("Properties2 (plain)"); { VkPhysicalDeviceProperties2 p = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 }; vkGetPhysicalDeviceProperties2(pd, &p); }
    STEP("Properties2 + Vulkan11/12/13 props");
    { VkPhysicalDeviceVulkan11Properties a = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES };
      VkPhysicalDeviceVulkan12Properties b = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES };
      VkPhysicalDeviceVulkan13Properties c = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_PROPERTIES };
      a.pNext = &b; b.pNext = &c; VkPhysicalDeviceProperties2 p = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &a }; vkGetPhysicalDeviceProperties2(pd, &p); }
    { VkStructureType t[] = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_POINT_CLIPPING_PROPERTIES, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_PROPERTIES,
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_3_PROPERTIES,
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROTECTED_MEMORY_PROPERTIES,
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FLOAT_CONTROLS_PROPERTIES,
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_PROPERTIES, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_STENCIL_RESOLVE_PROPERTIES,
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_PROPERTIES, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_PROPERTIES,
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_INLINE_UNIFORM_BLOCK_PROPERTIES, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_4_PROPERTIES,
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TEXEL_BUFFER_ALIGNMENT_PROPERTIES, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_INTEGER_DOT_PRODUCT_PROPERTIES,
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_LINE_RASTERIZATION_PROPERTIES_EXT, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROVOKING_VERTEX_PROPERTIES_EXT,
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_PROPERTIES_EXT, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_PROPERTIES_EXT,
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PCI_BUS_INFO_PROPERTIES_EXT, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRM_PROPERTIES_EXT,
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_ROBUSTNESS_PROPERTIES_EXT, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_PROPERTIES_EXT,
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_PROPERTIES_EXT, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLE_LOCATIONS_PROPERTIES_EXT,
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CONSERVATIVE_RASTERIZATION_PROPERTIES_EXT, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BLEND_OPERATION_ADVANCED_PROPERTIES_EXT,
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DISCARD_RECTANGLE_PROPERTIES_EXT, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PUSH_DESCRIPTOR_PROPERTIES_KHR,
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEVICE_GENERATED_COMMANDS_PROPERTIES_NV, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_PROPERTIES_EXT };
      for (unsigned i = 0; i < sizeof t / sizeof *t; i++) {
        char nm[64]; snprintf(nm, sizeof nm, "Properties2 + chain struct #%u (type %d)", i, (int)t[i]); STEP(nm);
        struct { VkStructureType s; void *p; char pad[512]; } st; memset(&st, 0, sizeof st); st.s = t[i];
        VkPhysicalDeviceProperties2 p = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &st }; vkGetPhysicalDeviceProperties2(pd, &p);
      } }
    STEP("Features2 (plain)"); { VkPhysicalDeviceFeatures2 f = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 }; vkGetPhysicalDeviceFeatures2(pd, &f); }
    STEP("Features2 + Vulkan11/12/13 features");
    { VkPhysicalDeviceVulkan11Features a = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES };
      VkPhysicalDeviceVulkan12Features b = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
      VkPhysicalDeviceVulkan13Features c = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
      a.pNext = &b; b.pNext = &c; VkPhysicalDeviceFeatures2 f = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &a }; vkGetPhysicalDeviceFeatures2(pd, &f); }
    STEP("MemoryProperties2 (+budget)"); { VkPhysicalDeviceMemoryBudgetPropertiesEXT bd = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT };
      VkPhysicalDeviceMemoryProperties2 m = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2, &bd }; vkGetPhysicalDeviceMemoryProperties2(pd, &m); }
    STEP("QueueFamilyProperties2"); { uint32_t q = 0; vkGetPhysicalDeviceQueueFamilyProperties2(pd, &q, NULL);
      VkQueueFamilyProperties2 *qp = calloc(q, sizeof *qp); for (uint32_t i = 0; i < q; i++) qp[i].sType = VK_STRUCTURE_TYPE_QUEUE_FAMILY_PROPERTIES_2;
      vkGetPhysicalDeviceQueueFamilyProperties2(pd, &q, qp); }
    STEP("ToolProperties"); { uint32_t t = 0; if (vkGetPhysicalDeviceToolProperties) vkGetPhysicalDeviceToolProperties(pd, &t, NULL); printf("  tools %u\n", t); }
    STEP("FormatProperties2 all formats (+FormatProperties3)");
    { for (int f = 1; f <= 184; f++) { VkFormatProperties3 f3 = { VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3 }; VkFormatProperties2 fp = { VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2, &f3 };
        if ((f % 20) == 0) { printf("  fmt %d\n", f); fflush(stdout); } vkGetPhysicalDeviceFormatProperties2(pd, (VkFormat)f, &fp); } }
    STEP("ImageFormatProperties2 RGBA8 2D optimal");
    { VkPhysicalDeviceImageFormatInfo2 ii = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2, NULL, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
        VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, 0 };
      VkImageFormatProperties2 o = { VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2 }; vkGetPhysicalDeviceImageFormatProperties2(pd, &ii, &o); }
    STEP("SparseImageFormatProperties2"); { VkPhysicalDeviceSparseImageFormatInfo2 si = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SPARSE_IMAGE_FORMAT_INFO_2, NULL, VK_FORMAT_R8G8B8A8_UNORM,
        VK_IMAGE_TYPE_2D, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_TILING_OPTIMAL }; uint32_t c = 0; vkGetPhysicalDeviceSparseImageFormatProperties2(pd, &si, &c, NULL); }
    STEP("ExternalBuffer/Fence/Semaphore properties");
    { VkPhysicalDeviceExternalBufferInfo bi = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO, NULL, 0, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT };
      VkExternalBufferProperties bo = { VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES }; vkGetPhysicalDeviceExternalBufferProperties(pd, &bi, &bo);
      VkPhysicalDeviceExternalFenceInfo fi = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_FENCE_INFO, NULL, VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_WIN32_BIT };
      VkExternalFenceProperties fo = { VK_STRUCTURE_TYPE_EXTERNAL_FENCE_PROPERTIES }; vkGetPhysicalDeviceExternalFenceProperties(pd, &fi, &fo);
      VkPhysicalDeviceExternalSemaphoreInfo se = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO, NULL, VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_BIT };
      VkExternalSemaphoreProperties so = { VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES }; vkGetPhysicalDeviceExternalSemaphoreProperties(pd, &se, &so); }
    printf("RESULT: PASS (no crash)\n"); return 0;
}
