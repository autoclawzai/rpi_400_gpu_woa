# Phase 1B - V3D power/clock and ID read (2026-12-02)

Driver: `driver/v3dprobe` (staged by DWORD `Stage` in `HKLM\...\Enum\ACPI\BCM2850\0\Device Parameters`, restart with `pnputil /restart-device ACPI\BCM2850\0`, no reboot).
RPIQ mailbox is used from the driver as in raspberrypi/windows-drivers `drivers/mailbox/bcm2836/rpiq.h` (open `\DosDevices\RPIQ`, IOCTL_MAILBOX_PROPERTY).

## Findings
| Step | Result |
|------|--------|
| GET_CLOCK_STATE/RATE clock 5 (V3D) | state 0 (off), rate 250 MHz, min 250 MHz, max 500 MHz |
| SET_CLOCK_RATE 500 MHz + SET_CLOCK_STATE on | OK, re-query: state 1, 500 MHz |
| GET_DOMAIN_STATE domain 1 (V3D, raspberrypi-power.h) | 0 (off) |
| SET_DOMAIN_STATE domain 1 on | OK, re-query: 1 |
| Read hub IDENT0..3 at 0xfec00000 + 0x08..0x14 | all `0xdeadbeef` (no hang, no crash) |

`0xdeadbeef` is the BCM2711 bus answer for a gated/unbridged peripheral, so the firmware clock and power domain are not enough.

## Next: Phase 1C
Linux `bcm2835-power` also programs the V3D async bridge (ASB, PM block at 0xfe100000, ASB regs at 0xfe00a000) and the PM_GRAFX reset/power bits before V3D answers. Plan:
1. Get the exact sequence from the Linux `drivers/pmdomain/bcm/bcm2835-power.c` source (not copied from memory).
2. Add stage 3 to `v3dprobe`: map PM and ASB, run that sequence, re-read IDENT0 (expect 0x02443356).
3. Same safety: guard task armed, Ethernet untouched, no reboot.
Also check the second candidate: the hub window may need the 0x4000 length used by Linux (here ACPI gives 0x1000).
