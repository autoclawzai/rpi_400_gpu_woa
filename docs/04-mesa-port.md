# Phase 4E (in progress): Mesa v3dv for Windows ARM64

Built in CI only (`.github/workflows/build-mesa.yml`, runner `windows-11-arm`, clang-cl, Mesa newest `mesa-X.Y.Z` tag, currently 26.3.1).

## Status (2026-12-15)
- `meson setup` works with `-Dvulkan-drivers=broadcom -Dplatforms=windows` (zlib and DirectX-Headers come as meson subprojects).
- **All source files of v3dv, the v3d QPU compiler, qpu, NIR/Vulkan runtime and the Win32 WSI compile** (clang-cl, ARM64).
- ICD manifest `broadcom_icd.aarch64.json` is generated.
- Only the final link of the Vulkan DLL fails: undefined symbols = the libdrm-like functions and `mmap/munmap` (to be implemented by our shim), plus `vk_drm_syncobj_get_type`, `vk_drm_syncobj_copy_payloads` (Mesa builds these only for Linux) and `v3dv_cmd_buffer_copy_image_tfu`.

## What we added
- `winshim/include/`: stand-in headers (`sys/ioccom.h`, `sys/mman.h`, `sys/ioctl.h`, `sys/sysmacros.h`, `xf86drm.h`, `xf86drmMode.h`, `drm.h`, `poll.h`, `unistd.h`) and `win_compat.h` (force-included: `clock_gettime`, `clock_getres`, `usleep`, `asprintf`, `ssize_t`, `ARM64_FPCR`, `O_CLOEXEC`, `major/minor`).
- `patches/mesa/winpatch.py`: source patches (drm_format_mod in vk_image.h for Windows, ELF build-id replaced by a fixed driver id in `init_uuids`). Fails loudly when an anchor is missing.

## Next
1. `winshim/drm_shim.c` (compiled into the ICD): fake render fd = handle of `\\.\V3DGpu`; map `drmIoctl(DRM_IOCTL_V3D_*)` onto v3d.sys: GET_PARAM (from IDENT regs), CREATE_BO/GET_BO_OFFSET (BO_CREATE gives the GPU VA), MMAP_BO + `mmap` (BO_MAP), SUBMIT_CSD (CSD ioctl), SUBMIT_TFU (extend the driver to take all TFU registers), WAIT_BO (jobs are synchronous so already done), GEM_CLOSE (BO_FREE), syncobj stubs (jobs finish before submit returns).
2. Sync objects: either build `vk_drm_syncobj.c` on Windows on top of the shim, or patch v3dv to a CPU sync type.
3. Driver side: CL submit (graphics) is still missing in v3d.sys (Phase 4C); v3dv uses CLs even for clears/copies, so compute-only Vulkan is not enough for a working v3dv.
4. ICD registry entry + `vulkaninfo` test on the Pi.
