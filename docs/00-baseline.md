# Baseline (2026-12-02) - Pi 400, Win11 ARM64 22621

Read-only snapshot taken with `tools/pi/baseline.ps1` over the MCP PowerShell tool. Nothing was changed, no reboot.

## State
- Host `GO`, ARM64, Windows 11 22621, UEFI firmware v1.53 (pftf/RPi4), Pi 400 with 4 GB RAM.
- Ethernet up at 1 Gbps. Rule: never touch network adapters.
- Display: UEFI framebuffer through the inbox basic display driver only.
- `ACPI\BCM2850\0` (GPU0) and `ACPI\BCM2835\0` (VCIQ) are present but have no driver (`CM_PROB_FAILED_INSTALL`).
- `ACPI\BCM2849\0` (RPIQ, the firmware mailbox driver `rpiq.inf`) is working. We use it for power and clock requests.
- `bcdedit` does not list `testsigning` for the current entry. Verify before the first driver install (phase 0 gate).

## GPU0 node in the DSDT (offset 3579 of the 9332-byte DSDT)
`_HID/_CID = BCM2850`, `_CRS` (RBUF) holds, in order:

| # | Type | Value in DSDT |
|---|------|---------------|
| 1 | Memory32Fixed RW | len 0x1000 |
| 2 | Extended IRQ | 0x2A (42) |
| 3 | Memory32Fixed RW | len 0x6000 |
| 4 | Memory32Fixed RW | len 0x100 |
| 5 | Extended IRQ | 0x4A (74) |
| 6 | Memory32Fixed RW | len 0x600 |
| 7 | Memory32Fixed RW | len 0x100 |
| 8-9 | I2C serial bus connections (`\_SB.GDV0.I2C2`) | |

The base addresses are 0 in the static table. The real values are not known yet. The phase 1 driver logs the translated resources it receives in `EvtDevicePrepareHardware`, so we read them from the driver instead of guessing.
Linux `bcm2711.dtsi` has V3D at bus address 0x7ec00000 (ARM view 0xfec00000) for comparison.

## Raw files on the Pi
`C:\ProgramData\pcmcp\gpu\baseline.txt` and `...\acpi\*.bin` (DSDT.bin and others).

## Phase 1A result (2026-12-02) - v3dprobe bound to BCM2850, status OK
Translated resources received by the driver (ARM view addresses):

| # | Resource | Value |
|---|----------|-------|
| 0 | MEM | 0xfec00000 len 0x1000 (V3D hub, matches Linux 0x7ec00000 bus address) |
| 1 | IRQ | vector 2048, level 8 |
| 2 | MEM | 0xfe400000 len 0x6000 |
| 3 | MEM | 0xfe807000 len 0x100 |
| 4 | IRQ | vector 2817, level 11 |
| 5 | MEM | 0xfe902000 len 0x600 |
| 6 | MEM | 0xfe808000 len 0x100 |
| 7,8 | Serial bus (I2C) connections | |

No register was read or written. Ethernet stayed up, no reboot. Guard state confirmed ok.
Next (phase 1B): map MEM0 only after the V3D power domain and clock are on through the RPIQ mailbox, then read IDENT0..3.
