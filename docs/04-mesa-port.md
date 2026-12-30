# Phase 4E (in progress): Mesa v3dv for Windows ARM64

Built in CI only (`.github/workflows/build-mesa.yml`, runner `windows-11-arm`, clang-cl, Mesa newest `mesa-X.Y.Z` tag, currently 26.3.1).

## Status (2026-12-28)
- **M2 reached:** `vulkan_broadcom.dll` (11 MB, ARM64, static CRT) builds in CI (release `mesa-latest`: dll, ICD json, `.map`, built with `-Db_ndebug=true`), loads on the Pi, and `vkEnumeratePhysicalDevices` returns **"V3D 4.2.14.0"** (vendor 0x14e4, device 0xbe485fd3, Vulkan 1.3.363) through the drm shim and v3d.sys.
- Test harness on the Pi: `C:\ProgramData\pcmcp\gpu\vkicd-test.ps1` / `vkrun.ps1` (loads the ICD directly, no loader; log via env `V3D_SHIM_LOG`).

## Problems found and fixed on the way (for future ports)
1. clang-cl: `PUBLIC` expands to nothing -> no exports -> `/OPT:REF` removed everything (10 KB DLL). Fix: `/EXPORT:` the three `vk_icd*` entry points in link_args.
2. Dynamic CRT/zlib DLLs missing on the Pi: `-Db_vscrt=mt -Dzlib:default_library=static`.
3. Static UCRT's invalid-parameter handler is `__fastfail`: shim installs a handler (returns errno) + VEH logging.
4. v3d control device has `GetFileType()==UNKNOWN`, which `_open_osfhandle` rejects: shim hands out a real CRT fd (NUL) and keeps an fd->HANDLE table; Mesa's two `open()` calls are redirected to `v3d_shim_open`.
5. Fake DRM device exposes both primary and render node.
6. `device_has_expected_features()` needs `SUPPORTS_CPU_QUEUE` (SUBMIT_CPU itself still ENOSYS).
7. `util_sync_provider_drm()` is a NULL stub without `HAVE_LIBDRM` (trap at first use): header patched, `u_sync_provider.c` compiled via the shim.
8. Win32 WSI needs a DXGI factory + DirectComposition device (not available with the basic display adapter): v3dv uses the software WSI (`.sw_device = true`).
9. Link-map (`/MAP`) + fp-chain logging in the VEH made crashes symbolizable (`tools` scripts on the Pi: sym2/bl/imports).

## M3 (2026-12-30): Vulkan compute works end to end
`tests/vk/vkcompute.c` (built to `vkcompute.exe` in build-mesa, shipped in `mesa-pkg.zip`) loads the ICD directly and runs: instance, device, buffer, memory map, SPIR-V shader (from `fill.comp`), descriptor set, compute pipeline (v3d compiler runs on Windows), command buffer, `vkCmdDispatch`, `vkQueueSubmit` (-> `SUBMIT_CSD` -> v3d.sys CSD, ~12 us), fence wait. Result: 64/64 correct values. Run on the Pi with `tools/pi/vkcompute-run.ps1`.
Last two bugs: (a) v3dv's `merge_syncobjs()` uses sync_file export/import and `SYNC_IOC_MERGE`, emulated in the shim as already-signaled placeholder fds (all jobs are synchronous); (b) diagnostics (`V3D_SHIM_LOG`) log vk_errorf file:line/message, failing ioctls, CSD results.

## Open items
- Ethernet-guard (`C:\rpiwin\ethguard.ps1`, not ours) leaks ~1 GB/h of commit memory in its PowerShell loop; fills the pagefile after ~6 h (killed + restarted once).

## What we added
- `winshim/include/`: stand-in headers (`sys/ioccom.h`, `sys/mman.h`, `sys/ioctl.h`, `sys/sysmacros.h`, `xf86drm.h`, `xf86drmMode.h`, `drm.h`, `poll.h`, `unistd.h`) and `win_compat.h` (force-included: `clock_gettime`, `clock_getres`, `usleep`, `asprintf`, `ssize_t`, `ARM64_FPCR`, `O_CLOEXEC`, `major/minor`).
- `patches/mesa/winpatch.py`: source patches (drm_format_mod in vk_image.h for Windows, ELF build-id replaced by a fixed driver id in `init_uuids`). Fails loudly when an anchor is missing.

## Next (updated)
0. Done: vkCreateDevice + compute dispatch through v3dv (M3). Now: SUBMIT_CL in v3d.sys (4C) so clears/copies/graphics work, then loader registration + vulkaninfo.
1. `winshim/drm_shim.c` (compiled into the ICD): fake render fd = handle of `\\.\V3DGpu`; map `drmIoctl(DRM_IOCTL_V3D_*)` onto v3d.sys: GET_PARAM (from IDENT regs), CREATE_BO/GET_BO_OFFSET (BO_CREATE gives the GPU VA), MMAP_BO + `mmap` (BO_MAP), SUBMIT_CSD (CSD ioctl), SUBMIT_TFU (extend the driver to take all TFU registers), WAIT_BO (jobs are synchronous so already done), GEM_CLOSE (BO_FREE), syncobj stubs (jobs finish before submit returns).
2. Sync objects: either build `vk_drm_syncobj.c` on Windows on top of the shim, or patch v3dv to a CPU sync type.
3. Driver side: CL submit (graphics) is still missing in v3d.sys (Phase 4C); v3dv uses CLs even for clears/copies, so compute-only Vulkan is not enough for a working v3dv.
4. ICD registry entry + `vulkaninfo` test on the Pi.


## M4 (2026-12-30): graphics CL path
SUBMIT_CL (IOCTL 0x817) runs bin on CT0 (FLDONE) and render on CT1 (FRDONE), overflow BOs on OUTOMEM, reset on hang. tests/vk/vkgfx.c: fill, copy, image clear, render-pass clear all PASS on the Pi 400. Remaining for 4C: SUBMIT_CPU in user mode, TFU large-image layout, pipeline draw (triangle) test, depth/MSAA/texture tests.

## M5 (2026-12-30): first triangle
vktri.exe: vkCreateGraphicsPipelines + vkCmdDraw run on the VideoCore VI through v3d.sys SUBMIT_CL; readback matches the expected top-left half triangle exactly. Next for 4C: depth buffer, MSAA, texture sampling/descriptor sets, vertex buffers, SUBMIT_CPU (queries/indirect), TFU large-image layout.

## M6 (2026-12-30): textured, depth-tested draws
vkdraw.exe PASS. Remaining for 4C: MSAA (4x), SUBMIT_CPU (queries, indirect dispatch) in user mode, TFU large-image layout (mipmap generation / image-to-image copies of big images), multi-submit/stress.

## M7 (2026-12-30): TFU path through Mesa
Image copies/blits go through TFU (raster->UIF, UIF->UIF) and are bit-exact up to 512x128. TFU layout item closed. Remaining for 4C: MSAA (4x), SUBMIT_CPU emulation (timestamp/occlusion queries, indirect dispatch), multi-submit stress.

## M8 (2026-12-30): CPU queue
SUBMIT_CPU is no longer ENOSYS. Implemented ext ids: MULTI_SYNC, CPU_TIMESTAMP_QUERY, CPU_RESET_TIMESTAMP_QUERY, CPU_COPY_TIMESTAMP_QUERY, CPU_INDIRECT_CSD; the performance-query ids return ENOSYS. Only MSAA (4x) is left for 4C, then 4E (loader, vulkaninfo, installer).

## M9 (2026-12-30): MSAA, Phase 4C done
Graphics path complete: clears, copies, blits, textured+depth draws, 4x MSAA resolve, CPU queue. Next: Phase 4E remainder (Vulkan loader, ICD registry, vulkaninfo, installer), then 4D hardening (IRQs, watchdog, hub bit 0x20 meaning, per-process cleanup).
