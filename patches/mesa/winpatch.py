#!/usr/bin/env python3
"""Source patches for building Mesa v3dv on Windows ARM64 (applied in CI after the clone). Fails loudly when an anchor is missing."""
import re, sys, pathlib
root = pathlib.Path(sys.argv[1])
def patch(rel, fn):
    p = root / rel
    s = p.read_text(encoding='utf-8', errors='surrogateescape')
    n = fn(s)
    if n == s:
        print(f"WARNING: no change in {rel}")
    p.write_text(n, encoding='utf-8', errors='surrogateescape')
    print(f"patched {rel}")

def must_sub(s, old, new, count=1):
    if old not in s:
        raise SystemExit(f"anchor not found: {old[:60]!r}")
    return s.replace(old, new, count)

# 1. drm_format_mod is needed by v3dv_image.c, but vk_image.h only declares it for Linux/BSD
patch('src/vulkan/runtime/vk_image.h', lambda s: must_sub(
    s, "#if DETECT_OS_LINUX || DETECT_OS_BSD\n   /* VK_EXT_drm_format_modifier", "#if 1 /* windows port */\n   /* VK_EXT_drm_format_modifier"))

# 2. build-id (ELF notes) does not exist on Windows: use a fixed driver id
def dev(s):
    a = s.index("const struct build_id_note *note =\n      build_id_find_nhdr_for_addr(init_uuids);")
    b = s.index("copy_build_id_to_sha1(device->driver_build_sha1, note);") + len("copy_build_id_to_sha1(device->driver_build_sha1, note);")
    s = s[:a] + ("static const uint8_t winport_build_id[20] = {'w','o','r','-','v','3','d','v','-','2','0','2','6','1','2','1','5',0,0,1};\n"
                 "   unsigned build_id_len = sizeof(winport_build_id);\n"
                 "   memcpy(device->driver_build_sha1, winport_build_id, 20);") + s[b:]
    s = s.replace("build_id_data(note)", "winport_build_id")
    return s
patch('src/broadcom/vulkan/v3dv_device.c', dev)

# 3. DRM shim: compile vk_drm_syncobj.c on Windows (sits on top of drmIoctl) and add our shim to the v3dv sources
import shutil
shutil.copy(pathlib.Path(__file__).resolve().parents[2] / 'winshim' / 'drm_shim.c', root / 'src/broadcom/vulkan/drm_shim.c')
patch('src/vulkan/runtime/meson.build', lambda s: must_sub(s, "if dep_libdrm.found()\n  vulkan_lite_runtime_files += files('vk_drm_syncobj.c')", "if true # windows port\n  vulkan_lite_runtime_files += files('vk_drm_syncobj.c')"))
patch('src/broadcom/vulkan/meson.build', lambda s: must_sub(s, "  'v3dv_wsi.c',\n)", "  'v3dv_wsi.c',\n  'drm_shim.c',\n)"))

# 4. clang-cl does not emit an external definition for this C99 'inline' function that the header also declares
patch('src/broadcom/vulkan/v3dv_meta_copy.c', lambda s: must_sub(s, "inline bool\nv3dv_cmd_buffer_copy_image_tfu(", "bool\nv3dv_cmd_buffer_copy_image_tfu("))

# clang-cl: PUBLIC expands to nothing, so nothing is exported and /OPT:REF drops the whole driver. Export the ICD entry points explicitly.
patch('src/broadcom/vulkan/meson.build', lambda s: must_sub(s, "link_args : [vulkan_icd_link_args,", "link_args : ['/EXPORT:vk_icdGetInstanceProcAddr', '/EXPORT:vk_icdNegotiateLoaderICDInterfaceVersion', '/EXPORT:vk_icdGetPhysicalDeviceProcAddr', '/MAP:vulkan_broadcom.map', vulkan_icd_link_args,"))

# CRT _open() on the \\.\V3DGpu device path fails with EACCES; use CreateFile + _open_osfhandle from the shim instead.
patch('src/broadcom/vulkan/v3dv_device.c', lambda s: must_sub(s, "*fd = open(path, O_RDWR | O_CLOEXEC);", "*fd = v3d_shim_open(path, O_RDWR | O_CLOEXEC);", count=2))

# util_sync_provider_drm() is a NULL-returning stub without HAVE_LIBDRM; enable the real one (compiled via drm_shim.c).
patch('src/util/u_sync_provider.h', lambda s: must_sub(s, "#if HAVE_LIBDRM\nstruct util_sync_provider * util_sync_provider_drm(int drm_fd);", "#if 1 /* windows port */\nstruct util_sync_provider * util_sync_provider_drm(int drm_fd);"))

# Diagnostics: log every vk_error()/vk_errorf() (file:line, code) through the shim log (V3D_SHIM_LOG).
import re as _re
def _vkerr(s):
    m = _re.search(r'(VkResult\s*\n__vk_errorf\((?P<args>[^)]*)\)\s*\{)', s)
    if not m:
        raise SystemExit("anchor not found: __vk_errorf definition")
    args = m.group('args')
    for n in ('error', 'file', 'line'):
        if not _re.search(r'\b' + n + r'\b', args):
            raise SystemExit(f"__vk_errorf has no param {n}: {args}")
    fm = _re.search(r'(\w+)\s*,\s*\.\.\.\s*$', args.strip())
    msg = ""
    if fm:
        fmt = fm.group(1)
        msg = "\n   { va_list _ap; char _b[400]; va_start(_ap, %s); vsnprintf(_b, sizeof _b, %s, _ap); va_end(_ap); v3d_shim_vkmsg(_b); }" % (fmt, fmt)
    s = s.replace(m.group(1), "#include <stdarg.h>\n#include <stdio.h>\nvoid v3d_shim_vkerr(const char *file, int line, int err);\nvoid v3d_shim_vkmsg(const char *m);\n" + m.group(1) + "\n   v3d_shim_vkerr(file, line, (int)error);" + msg, 1)
    return s
patch('src/vulkan/runtime/vk_log.c', _vkerr)

# Diagnostics: instrument WSI failure paths.
def _wsi_diag(s):
    s = _re.sub(r'return\s+VK_ERROR_INITIALIZATION_FAILED\s*;', 'return (v3d_shim_vkerr(__FILE__, __LINE__, -3), VK_ERROR_INITIALIZATION_FAILED);', s)
    s = _re.sub(r'(if \(result != VK_SUCCESS\)\s*\n\s*)goto fail;', r'\1{ v3d_shim_vkerr(__FILE__, __LINE__, (int)result); goto fail; }', s)
    return s
for _f in ('wsi_common.c', 'wsi_common_win32.c', 'wsi_common_display.c', 'wsi_common_headless.c'):
    if (root / 'src/vulkan/wsi' / _f).exists():
        patch('src/vulkan/wsi/' + _f, _wsi_diag)

# Windows WSI: DXGI/DirectComposition factory is unavailable on the Pi's basic display adapter; use the software (GDI) WSI path.
def _sw_wsi(s):
    n, c = _re.subn(r'(\.sw_device\s*=\s*)false', r'\1true', s)
    if not c:
        raise SystemExit("anchor not found: .sw_device = false in v3dv_wsi.c")
    return n
patch('src/broadcom/vulkan/v3dv_wsi.c', _sw_wsi)

# Diagnostics: log the driver_submit result code.
def _qsub(s):
    n, c = _re.subn(r'((\w+)\s*=\s*queue->driver_submit\(queue, submit\);)', r'\1\n   v3d_shim_vkmsg_i("queue->driver_submit result", (int)\2);', s, count=1)
    if not c:
        raise SystemExit("anchor not found: queue->driver_submit")
    return "void v3d_shim_vkmsg_i(const char *m, int v);\n" + n
patch('src/vulkan/runtime/vk_queue.c', _qsub)

# Windows: v3dv_DestroyDevice destroys utrace.process_mutex (DeleteCriticalSection) BEFORE DeviceWaitIdle, whose submit path
# still locks it -> EnterCriticalSection on a deleted CS faults (works by luck on Linux). Move utrace fini after the queues are finished.
def _destroy_dev(s):
    s = must_sub(s, "   v3dv_utrace_context_fini(device);\n   device->vk.dispatch_table.DeviceWaitIdle(_device);",
                    "   device->vk.dispatch_table.DeviceWaitIdle(_device);")
    s = must_sub(s, "   vk_free2(&device->vk.alloc, pAllocator, device->queues);\n",
                    "   vk_free2(&device->vk.alloc, pAllocator, device->queues);\n   v3dv_utrace_context_fini(device);\n")
    return s
patch('src/broadcom/vulkan/v3dv_device.c', _destroy_dev)

# Windows: u_queue's atexit handler runs inside the DLL's process-detach (CRT onexit table) and walks a queue_list that still holds
# freed util_queue structs -> access violation at exit (vulkaninfo exit code 0xC0000005). Windows kills worker threads at process exit anyway.
patch('src/util/u_queue.c', lambda s: must_sub(
    s, "atexit_handler(void)\n{\n   struct util_queue *iter;\n", "atexit_handler(void)\n{\n   struct util_queue *iter;\n\n#ifdef _WIN32\n   return; /* windows port: nothing to wait for at process exit */\n#endif\n"))

# Phase 5: v3dv never lists VK_KHR_win32_surface (upstream has no Windows support). WSI common already implements it (wsi_common_win32).
patch('src/broadcom/vulkan/v3dv_device.c', lambda s: must_sub(
    s, "#ifndef VK_USE_PLATFORM_WIN32_KHR\n   .EXT_headless_surface                = true,\n#endif",
       "#ifdef VK_USE_PLATFORM_WIN32_KHR\n   .KHR_win32_surface                   = true,\n#endif\n#ifndef VK_USE_PLATFORM_WIN32_KHR\n   .EXT_headless_surface                = true,\n#endif"))

# Phase 5: WSI images are normally dumb buffers on the DRM display device (does not exist on Windows). Use a plain BO instead, like the simulator does.
patch('src/broadcom/vulkan/v3dv_device.c', lambda s: must_sub(
    s, "#if USE_V3D_SIMULATOR\n      return device_alloc(device, mem, size);\n#else\n   VkResult result;\n   struct v3dv_physical_device *pdevice = device->pdevice;\n   assert(pdevice->display_fd != -1);",
       "#if USE_V3D_SIMULATOR || defined(_WIN32)\n      return device_alloc(device, mem, size);\n#else\n   VkResult result;\n   struct v3dv_physical_device *pdevice = device->pdevice;\n   assert(pdevice->display_fd != -1);"))
