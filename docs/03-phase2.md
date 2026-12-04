# Phase 2A - V3D identity decode + MMU bring-up (2026-12-03)

## Identity (decoded against Linux v3d_regs.h)
- Core IDENT0 `0x04443356`: "V3D", VER = 4.
- Core IDENT1 `0x81001422`: VPM_SIZE 8, NSEM 0, NTMU 1 (per slice), QUPS 4 (per slice), NSLC 2, REV 2 => **V3D 4.2, 2 slices x 4 QPUs = 8 QPUs**.
- Hub IDENT0 `0x42554856` ("VHUB"), IDENT1 `0x000e1124`: TVER 4, REV 2, NCORES 1, NHOSTS 1, TFU yes, TSY yes, MSO yes, L3C no.
- Hub IDENT2 `0x100`: WITH_MMU = 1. IDENT3 `0xe00`: IPREV 0x0e.
- Hub register window is 0x4000 long (MMU at hub+0x1200); ACPI only gives 0x1000, so the driver maps 0x4000 itself. Core0 is at 0xfec04000.

## MMU bring-up (driver stage 7, no job submitted)
Sequence copied from Linux `v3d_mmu_set_page_table` / `v3d_mmu_flush_all`:
1. page table in contiguous memory, PTE = bit29 writeable | bit28 valid | (phys >> 12); VA 0x10000..0x1ffff mapped to a 64 KB buffer filled with 0xA5.
2. MMU_PT_PA_BASE = pt_pa >> 12; MMU_CTL = ENABLE | PT_INVALID | PT_INVALID_ABORT | WRITE_VIOLATION_ABORT | CAP_EXCEEDED_ABORT; MMU_ILLEGAL_ADDR = scratch >> 12 | ENABLE(bit31); MMUC_CONTROL = ENABLE.
3. flush: wait TLB_CLEARING clear, MMU_CTL |= TLB_CLEAR, MMUC_CONTROL = FLUSH|ENABLE, wait TLB_CLEARING and MMUC FLUSHING clear.
4. tear down (MMU_CTL = 0, MMUC = 0) and free memory.

Result on the Pi: pt_pa 0xf98de000 (1 MB table), scratch 0x3b3fd000, data 0x3b3c0000; flush finished (tlb_ok=1, mmuc_ok=1); readbacks `MMU_CTL=0x04080801`, `PT_PA_BASE=0x000f98de`, `ILLEGAL_ADDR=0x8003b3fd`; hub INT_STS = 0 (no MMU violation). No hang, no reboot, Ethernet up.

Notes
- A contiguous 4 MB table was not available (RAM fragmented), so the test uses 1 MB (covers 1 GB VA; 64 KB fallback). The final driver must allocate the table at boot (early, from a reserved pool) or use a 4 MB allocation made when memory is still unfragmented.
- Not yet verified: the GPU actually reading/writing through the MMU (needs a job; phase 3), interrupts, and which bus addresses the GPU can reach above 1 GB.

Next: phase 3 = first command submit (clear a tile buffer, or a TFU copy that reads the 0xA5 buffer through the MMU) with an interrupt-driven completion.

# Phase 3A - first GPU job: NOP control list through the MMU (2026-12-03)
Driver stage 8. After the MMU is up, 64 bytes of NOP (0x01) are written to the data buffer (GPU VA 0x10000), then `CT0QBA = 0x10000`, `CT0QEA = 0x10040` (queueing the end address starts the CLE, registers from Linux v3d_regs.h: CT0CS 0x100, CT0CA 0x110, CT0QBA 0x160, CT0QEA 0x168 in core0).

Result on the Pi:
- before: CS = 0, CA = 0.
- after 10 us: **CA = 0x00010040** (= end address), CS = 0, core INT_STS = 0, hub INT_STS = 0, MMU VIO_ID/VIO_ADDR = 0 (no violation).
- So the CLE fetched the list through the page table and walked it to the end: GPU bus master read path and MMU translation work. No hang, no reboot, Ethernet up. Failure path (bridge stop + V3D held in reset) is implemented but was not needed.

Not yet proven: a GPU *write* to system memory (needed to confirm the bus address mapping both ways), and which RAM ranges the GPU can reach (test so far is under 1 GB for the data buffer, page table at 0xf98de000).

Next: phase 3B = a job that writes memory. Options: (a) TFU conversion with a tiny image (needs ICFG/IIA/IOS bit layouts from the Mesa v3d packet definitions), (b) a render CL that clears and stores a tile (binner+render lists, tile alloc memory). (a) is smaller; fetch exact encodings first, do not guess.

# Phase 3B - TFU job writes memory (2026-12-03) - PASSED
Driver stage 9. Encodings taken from Mesa `src/gallium/drivers/v3d/v3d_blit.c` (v3d_tfu), cloned in the sandbox from a GitHub mirror (anholt/mesa, Igalia/mesa; gitlab is blocked); the web fetch tool could not return the TFU bit layouts.

Job: copy a 16x4 R32F image, raster (stride 64 B) -> LINEARTILE (4 utiles of 4x4 px, 64 B each).
- Registers (hub): IIA = 0x10000 (GPU VA), IIS = 16 (pixels), ICA/IUA = 0, IOA = 0x11000 | (3 << 3) (LINEARTILE), IOS = (4 << 16) | 16, COEF0-3 = 0, ICFG last = (RASTER 0 << 18) | (R32F 29 << 9) which starts the job.
- Completion: TFU_CS.CVTCT (bits 23:16) changed 0x00 -> 0x01 (cs 0x00002000 -> 0x00012000) within 10 us.
- Check: CPU compares the destination with the expected LINEARTILE layout, offset = 64*(x/4) + (x&3)*4 + (y&3)*16: **0 mismatches out of 64**. dst[0..7] = 3f800000 3f800001 3f800002 3f800003 3f800010 3f800011 3f800012 3f800013. No MMU violation, no interrupt status, no hang, no reboot, Ethernet up.

What this proves: the GPU reads and writes system memory through our page table, the MMU, the bus addresses (data buffer < 1 GB, page table at 0xf98de000) and the TFU all work on Windows.

Still open for phase 3C/4: interrupts (everything so far is polled), a GPU reset path that has been exercised, a persistent (non-probe) driver that keeps the MMU/page table up, buffer allocation for many objects (4 MB contiguous page table problem), and the shader path (CSD/CLE) for real rendering.

## Phase 3C (2026-12-04) - persistent driver `driver/v3d` (v2.0.7.0)
- Boot-safe design: PrepareHardware only maps registers; hardware is touched only by IOCTLs on `\\.\V3DGpu` (`tools/pi/v3dctl.ps1`: Init, Selftest, Fault, Reset, Fini, Status).
- Init: clock 500 MHz + domain 2 + PM V3DRSTN + rpivid ASB, IDs checked, **4 MB page table failed, 1 MB used** (contiguous memory fragmented after boot; allocating at boot is still open), MMU on, 2 ACPI IRQs connected.
- Selftest (NOP list + TFU copy): data 0/64 mismatches, repeated 3x.
- **Real GPU reset tested**: ASB stop (S then M), V3DRSTN low/high, ASB enable, MMU/IRQ reprogram. TFU CVTCT counter went back to 0 after reset (proves reset) and the TFU job passes again after it.
- **Interrupts NOT delivered**: V3D raises hub INT_STS.TFUC (0x2, unmasked) but our ISR never runs on either ACPI IRQ (GSIV 42 / 74, shown as vec 2048 / 2817). The DSDT values look like SPI numbers without +32 (real V3D is probably SPI 74 = INTID 106). Tried adding GSIV 105/106 via FDO `EvtDeviceFilterAddResourceRequirements`: the device still got only 2 interrupts. `HalGetInterruptVector` does not exist on ARM64. Completion is detected by polling INT_STS for now.
- Fault test: unmapped VA 0x800000 does not fault because MMU ILLEGAL_ADDR redirects invalid accesses to the scratch page (expected with MMU_ILLEGAL_ENABLE); to test faults later, disable that redirect.
- Open: interrupt routing (options: fix DSDT/ACPI override, GIC access, or keep polling + timer), 4 MB table at boot, shader/CSD path.

## Phase 4A (2026-12-04) - buffer objects from user mode (driver v2.1.1.0)
New IOCTLs (binary, admin only): BO_CREATE (0x810), BO_MAP (0x811), BO_FREE (0x812), TFU (0x813, polled). `tools/pi/v3dbo-test.ps1` drives them from PowerShell.
- BO = non-contiguous pages (`MmAllocatePagesForMdlEx`, below 1 GB, non-cached) mapped into the GPU page table at a bump/bitmap VA (from 1 MB up, 1 GB VA total with the 1 MB table) and into the caller's user space (`MmMapLockedPagesSpecifyCache`, NX). Free refuses while mapped in another process (never free pages that are still user-mapped).
- Result: create/map/write from user mode/free all work, GPU reads user-written data through the MMU and writes back, no crash/hang. Ethernet stayed up, no reboot.
- Bug found: METHOD_BUFFERED input and output share one buffer, zeroing the output erased the input (fixed: copy input first).
- TFU on bigger images (64x16 R32F raster -> LINEARTILE): the 16x4 case is right, but at 64x16 only 896 of 1024 dwords land (overlaps) and the utile order is not simple row-major, so my IOS/layout assumption for multi-row images is wrong. With a 4 KB dst buffer the job also raised MMU WRV (0x20) because it writes past 4 KB. Open: fix IOS/IOA encoding from Mesa `v3d_tfu`/v3dv `tfu` code. Not needed for the first Vulkan compute path.
- Next (Phase 4B): compute shader (CSD) dispatch on BO memory, which is the core of v3dv/Vulkan.

## Phase 4B (2026-12-04) - first QPU compute shader (driver v2.2.0.0) - Milestone M1 reached
- New IOCTL `CSD` (0x814, polled): takes the 7 `drm_v3d_submit_csd.cfg` words, flushes L2T + slice caches, writes CFG1..6 then CFG0 (queues the dispatch), polls core INT_STS.CSDDONE, then TMU write-combiner flush + L2T clean.
- cfg used: wgs 1x1x1 (cfg0..2 = 1<<16), cfg3 = 0x101 (wg_size 1, 1 wg/supergroup, 1 batch/sg), cfg4 = 0, cfg5 = shaderVA | PNAN | SINGLE_SEG (3), cfg6 = uniforms VA.
- Shader assembled with Mesa's own `qpu_pack.c` (built in the sandbox with gcc, util headers fetched by sparse-checkout; tool in /tmp/qpu/asm.c, source in docs below). 8 instructions: `ldunif` (r5=dst addr); `or rf0,r5,r5 ; ldunif` (r5=value); `or tmud,r5,r5`; `or tmua,rf0,rf0`; `tmuwt`; `thrsw`; `nop`; `nop`.
  words: 3c403186bb800000 3c402180b682d000 3c00318bb682d000 3c00318cb6836000 3c003186bb815000 3c203186bb800000 3c003186bb800000 3c003186bb800000
- Result: CSD_STATUS completed count 0 -> 1, core INT_STS = CSDDONE (0x80), 12 us, and the BO read from user mode holds the value the shader stored (0x1CAFE00D); the next dword untouched. No hang, no reset needed, Ethernet up, no reboot.
- Script: `tools/pi/v3dcsd-test.ps1`.
- Next (Phase 4C): graphics path (binning + render control lists), or first build the Mesa v3d compiler in CI so shaders no longer have to be hand-assembled.
