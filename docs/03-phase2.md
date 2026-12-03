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
