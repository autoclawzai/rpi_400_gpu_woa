# Timeline
- 2026-12-02 Phase 0: repo layout, guard script, baseline.ps1 run on Pi (read-only), GPU0 ACPI resources decoded (docs/00-baseline.md).
- 2026-12-02 Phase 1A: driver/v3dprobe (logs resources only) + CI workflow + install-test.ps1.
- 2026-12-02 Phase 1A done on the Pi: v3dprobe bound to BCM2850, resources logged (see docs/00-baseline.md). CI gpu-latest works.
- 2026-12-02 Phase 1B: V3D clock+firmware power domain on via RPIQ, but hub IDENT regs read 0xdeadbeef (ASB/PM sequence missing) -> phase 1C. See docs/02-phase1b.md.
- 2026-12-02 Phase 1C: PM+ASB bridge enabled OK but V3D still reads 0xdeadbeef while HVS control reads fine. Next: domain/PM_GRAFX power ramp (docs/02-phase1b.md).
- 2026-12-03 Phase 1B PASSED: V3D core ident reads 0x04443356 (V3D 4.x) after rpivid_asb (0xfec11000) bridge enable. Next: phase 2 (memory + MMU).
- 2026-12-03 Phase 2A done: V3D 4.2 (8 QPUs, MMU) decoded; MMU enable + flush + readback OK (docs/03-phase2.md). Next: phase 3 first job.
- 2026-12-03 Phase 3A done: CLE executed a NOP control list via MMU (CA reached end, no violations). Next: 3B job that writes memory.
- 2026-12-03 Phase 3B PASSED: TFU job copied a 16x4 image raster->LINEARTILE through the MMU, 0 mismatches (docs/03-phase2.md). Next: persistent driver + interrupts + reset.
