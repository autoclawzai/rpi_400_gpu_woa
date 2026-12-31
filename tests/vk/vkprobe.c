/* vkprobe.c - bisects the vulkaninfo crash: calls the *2 query entry points (what vulkaninfo uses) one step at a time via the loader.
 * Each step prints its name BEFORE the call, so the last line printed before a crash names the culprit.
 * Usage: vkprobe.exe [path\to\vulkan-1.dll] */
#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR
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
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "vkprobe", 1, "none", 1, VK_MAKE_API_VERSION(0, 1, 4, 372) };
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

    if (argc > 2) { /* destroy-variant mode: A=create+destroy, B=QueueWaitIdle+destroy, C=DeviceWaitIdle+destroy, D=destroy twice-wait ... */
        char m = argv[2][0]; PFN_vkCreateDevice cd = (PFN_vkCreateDevice)gipa(inst, "vkCreateDevice"); float pr = 1;
        VkDeviceQueueCreateInfo q = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, 0, 1, &pr };
        VkDeviceCreateInfo di = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, NULL, 0, 1, &q }; VkDevice dev; printf("mode %c: create r=%d\n", m, (int)cd(pd, &di, NULL, &dev)); fflush(stdout);
        PFN_vkGetDeviceProcAddr gdp = (PFN_vkGetDeviceProcAddr)gipa(inst, "vkGetDeviceProcAddr");
        PFN_vkGetDeviceQueue gq = (PFN_vkGetDeviceQueue)gdp(dev, "vkGetDeviceQueue"); VkQueue qu; gq(dev, 0, 0, &qu);
        if (m == 'B') { STEP("QueueWaitIdle"); ((PFN_vkQueueWaitIdle)gdp(dev, "vkQueueWaitIdle"))(qu); }
        if (m == 'C') { STEP("DeviceWaitIdle"); ((PFN_vkDeviceWaitIdle)gdp(dev, "vkDeviceWaitIdle"))(dev); }
        STEP("vkDestroyDevice"); ((PFN_vkDestroyDevice)gdp(dev, "vkDestroyDevice"))(dev, NULL); STEP("destroy OK"); printf("RESULT: PASS mode %c\n", m); return 0;
    }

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

    /* ---- feature ext structs one by one ---- */
    { VkStructureType t[] = { 1000044003,1000059000,1000063000,1000083000,1000094000,1000120000,1000241000,1000253000,1000258000,1000261000,1000267000,1000275000,1000276000,
        1000286000,1000287002,1000224000,1000225000,1000226000,1000297000,1000335000,1000339000,1000340000,1000352000,1000381000,1000391000,1000411000,1000418000,1000425000,
        1000433000,1000444000,1000455000,1000458000,1000466000,1000268000,1000326000,1000270000,1000271000,1000185000,1000245000,1000321000 };
      for (unsigned i = 0; i < sizeof t / sizeof *t; i++) {
        char nm[64]; snprintf(nm, sizeof nm, "Features2 + chain struct #%u (type %d)", i, (int)t[i]); STEP(nm);
        struct { VkStructureType s; void *p; char pad[512]; } st; memset(&st, 0, sizeof st); st.s = t[i];
        VkPhysicalDeviceFeatures2 f = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &st }; vkGetPhysicalDeviceFeatures2(pd, &f);
      } }

    STEP("list instance extensions + create instance with ALL (like vulkaninfo)");
    { PFN_vkEnumerateInstanceExtensionProperties eie = (PFN_vkEnumerateInstanceExtensionProperties)gipa(NULL, "vkEnumerateInstanceExtensionProperties");
      uint32_t c = 0; eie(NULL, &c, NULL); VkExtensionProperties *xp = calloc(c, sizeof *xp); eie(NULL, &c, xp);
      const char **names = calloc(c, sizeof *names); for (uint32_t i = 0; i < c; i++) { names[i] = xp[i].extensionName; printf("  inst ext: %s\n", xp[i].extensionName); }
      VkInstanceCreateInfo i3 = ici; i3.enabledExtensionCount = c; i3.ppEnabledExtensionNames = names; VkInstance in3; STEP("create instance ALL exts");
      VkResult rr = ((PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance"))(&i3, NULL, &in3); printf("  r=%d\n", (int)rr);
      if (!rr) { PFN_vkEnumeratePhysicalDevices e3 = (PFN_vkEnumeratePhysicalDevices)gipa(in3, "vkEnumeratePhysicalDevices"); uint32_t k = 1; VkPhysicalDevice p3; STEP("enum devices on ALL-ext instance"); printf("  r=%d\n", (int)e3(in3, &k, &p3));
        PFN_vkGetPhysicalDeviceProperties2 gp2 = (PFN_vkGetPhysicalDeviceProperties2)gipa(in3, "vkGetPhysicalDeviceProperties2"); STEP("Properties2 on ALL-ext instance");
        VkPhysicalDeviceProperties2 pp = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 }; gp2(p3, &pp); printf("  ok %s\n", pp.properties.deviceName); } }
    /* ---- WSI: second instance with surface extensions ---- */
    { const char *ex[] = { "VK_KHR_surface", "VK_KHR_win32_surface", "VK_KHR_get_surface_capabilities2", "VK_EXT_surface_maintenance1", "VK_KHR_get_physical_device_properties2" };
      for (int cnt = 2; cnt <= 3; cnt++) {
        VkInstanceCreateInfo i2 = ici; i2.enabledExtensionCount = cnt; i2.ppEnabledExtensionNames = ex; VkInstance in2; char nm[96]; snprintf(nm, sizeof nm, "WSI: vkCreateInstance with %d surface exts", cnt); STEP(nm);
        { VkResult rr = ((PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance"))(&i2, NULL, &in2); if (rr) { printf("  create failed r=%d\n", (int)rr); continue; } }
        PFN_vkEnumeratePhysicalDevices e2 = (PFN_vkEnumeratePhysicalDevices)gipa(in2, "vkEnumeratePhysicalDevices"); uint32_t k = 1; VkPhysicalDevice p2; e2(in2, &k, &p2);
        PFN_vkCreateWin32SurfaceKHR cs = (PFN_vkCreateWin32SurfaceKHR)gipa(in2, "vkCreateWin32SurfaceKHR");
        PFN_vkGetPhysicalDeviceSurfaceSupportKHR sup = (PFN_vkGetPhysicalDeviceSurfaceSupportKHR)gipa(in2, "vkGetPhysicalDeviceSurfaceSupportKHR");
        PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR cap = (PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR)gipa(in2, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR");
        PFN_vkGetPhysicalDeviceSurfaceFormatsKHR fm = (PFN_vkGetPhysicalDeviceSurfaceFormatsKHR)gipa(in2, "vkGetPhysicalDeviceSurfaceFormatsKHR");
        PFN_vkGetPhysicalDeviceSurfacePresentModesKHR pm = (PFN_vkGetPhysicalDeviceSurfacePresentModesKHR)gipa(in2, "vkGetPhysicalDeviceSurfacePresentModesKHR");
        PFN_vkGetPhysicalDeviceWin32PresentationSupportKHR wps = (PFN_vkGetPhysicalDeviceWin32PresentationSupportKHR)gipa(in2, "vkGetPhysicalDeviceWin32PresentationSupportKHR");
        STEP("WSI: Win32PresentationSupport"); if (wps) printf("  = %u\n", wps(p2, 0));
        HWND w = CreateWindowA("STATIC", "probe", WS_OVERLAPPEDWINDOW, 0, 0, 64, 64, NULL, NULL, GetModuleHandle(NULL), NULL);
        VkWin32SurfaceCreateInfoKHR sc = { VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR, NULL, 0, GetModuleHandle(NULL), w }; VkSurfaceKHR sf = 0;
        STEP("WSI: vkCreateWin32SurfaceKHR"); printf("  r=%d\n", cs ? (int)cs(in2, &sc, NULL, &sf) : -99);
        STEP("WSI: SurfaceSupportKHR"); { VkBool32 b = 0; printf("  r=%d b=%u\n", (int)sup(p2, 0, sf, &b), b); }
        STEP("WSI: SurfaceCapabilitiesKHR"); { VkSurfaceCapabilitiesKHR c; printf("  r=%d\n", (int)cap(p2, sf, &c)); }
        STEP("WSI: SurfaceFormatsKHR"); { uint32_t c = 0; printf("  r=%d n=%u\n", (int)fm(p2, sf, &c, NULL), c); }
        STEP("WSI: SurfacePresentModesKHR"); { uint32_t c = 0; printf("  r=%d n=%u\n", (int)pm(p2, sf, &c, NULL), c); }
        PFN_vkGetPhysicalDeviceSurfaceCapabilities2KHR cap2 = (PFN_vkGetPhysicalDeviceSurfaceCapabilities2KHR)gipa(in2, "vkGetPhysicalDeviceSurfaceCapabilities2KHR");
        if (cap2) { STEP("WSI: SurfaceCapabilities2KHR"); VkPhysicalDeviceSurfaceInfo2KHR si = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SURFACE_INFO_2_KHR, NULL, sf };
          VkSurfaceCapabilities2KHR c2 = { VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_2_KHR }; printf("  r=%d\n", (int)cap2(p2, &si, &c2)); }
      } }
    /* ---- device creation ---- */
    STEP("vkCreateDevice with swapchain ext");
    { PFN_vkCreateDevice cd = (PFN_vkCreateDevice)gipa(inst, "vkCreateDevice"); float pr = 1; VkDeviceQueueCreateInfo q = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, 0, 1, &pr };
      const char *dx[] = { "VK_KHR_swapchain" }; VkDeviceCreateInfo di = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, NULL, 0, 1, &q, 0, NULL, 1, dx }; VkDevice dev; printf("  r=%d\n", (int)cd(pd, &di, NULL, &dev));
      PFN_vkGetDeviceProcAddr gdp = (PFN_vkGetDeviceProcAddr)gipa(inst, "vkGetDeviceProcAddr");
      PFN_vkGetDeviceQueue gq = (PFN_vkGetDeviceQueue)gdp(dev, "vkGetDeviceQueue"); VkQueue qu; gq(dev, 0, 0, &qu);
      PFN_vkDeviceWaitIdle wi = (PFN_vkDeviceWaitIdle)gdp(dev, "vkDeviceWaitIdle"); PFN_vkQueueWaitIdle qwi = (PFN_vkQueueWaitIdle)gdp(dev, "vkQueueWaitIdle");
      STEP("vkQueueWaitIdle"); printf("  r=%d\n", (int)qwi(qu)); STEP("vkDeviceWaitIdle"); printf("  r=%d\n", (int)wi(dev));
      STEP("vkDestroyDevice"); ((PFN_vkDestroyDevice)gdp(dev, "vkDestroyDevice"))(dev, NULL); STEP("vkDestroyDevice done"); }
    STEP("vkDestroyInstance (all-ext + plain)"); ((PFN_vkDestroyInstance)gipa(inst, "vkDestroyInstance"))(inst, NULL); STEP("vkDestroyInstance done");
    printf("RESULT: PASS (no crash)\n"); return 0;
}
