# rpi_400_gpu_woa

VideoCore VI (V3D 4.2) GPU bring-up for Windows 11 ARM64 on the Raspberry Pi 400 (WoR).

- `docs/` - baseline, plan, timeline, commands (everything is documented)
- `driver/` - KMDF drivers (`v3dprobe` = phase 1A, resources only)
- `tools/pi/` - scripts run on the Pi over MCP (`baseline.ps1`, `gpu-guard.ps1`, `install-test.ps1`)
- `.github/workflows/build-driver.yml` - CI: build ARM64, test-sign, release `gpu-latest`

Safety rules: no reboot unless mandatory, never touch network adapters, guard task reverts a test driver after any crash.

## Phases
0 repo+safety, 1 bring-up (resources, mailbox power, ID regs), 2 memory+MMU, 3 first command submit,
4 Vulkan (v3dv port), 5 present, 6 GL/D3D layers, 7 WDDM (long term).
