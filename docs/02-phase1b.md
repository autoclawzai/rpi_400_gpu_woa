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

## Phase 1C result (stage 3/4/5, same day)
- Stage 3: PM block + ASB mapped (0xfe100000 / 0xfe00a000). ASB_AXI_BRDG_ID = 0x62726467 ("brdg"), so the addresses are right.
  PM_GRAFX 0x1000 -> V3DRSTN (bit 6) set -> 0x1040. ASB master and slave bridges enabled, ACK cleared (m=1 s=1).
- Stage 4: hub[0..0x3c] and core0 (0xfec04000)[0..0xc] are all `0xdeadbeef`.
- Stage 5 control: HVS block at 0xfe400000 reads real values (`9a0dddff 00002000 64647276 01bf0000`), so the bus and mapping work. Only V3D is gated.
- No hang, no crash, no reboot, Ethernet up throughout. Guard confirmed.

## Open hypotheses (ordered)
1. The firmware domain id for V3D differs from the Linux `raspberrypi-power.h` assumption, or the firmware only exposes V3D after a different tag (check the other domain ids and their state with GET_DOMAIN_STATE).
2. Missing PM_GRAFX bits (PM_ISPOW/PM_POWUP/PM_ISFUNC ramp from `bcm2835_power_power_on` for the GRAFX domain), so the V3D power island itself is off.
3. UEFI/firmware config (pftf RPi4 / config.txt) leaves V3D gated; compare with how Linux on the same SD stack boots (`vcgencmd`-equivalent state: GET_CLOCK_STATE after Linux boot).
Next experiment: stage 6 = dump domain states 0..13, PM_GRAFX/PM_IMAGE/PM_PROC, then try the generic GRAFX power-on ramp.

## Phase 1D (2026-12-02): firmware domain index fix
- Linux `raspberrypi-power.c`: firmware domain index = DT binding index + 1, so V3D is firmware domain 2 (earlier tests used 1 = USB; it stayed on, harmless, a reboot restores it).
- Domain 2: state 0 -> set on -> reads 1 (success is judged by the changed value, the firmware returns no error for unknown tags).
- States at stage 0 (fw idx 1..14): 1=1 2=0 3=0 4=1 5=0 6=1 7=1 8..14=0.
- V3D hub and core0 still read `0xdeadbeef` after domain 2 on + clock on + PM V3DRSTN + ASB master/slave enabled. HVS control reads fine.
- Remaining gap: the generic GRAFX power island sequence (`bcm2835_power_power_on`: inrush ramp, ISPOW, memory repair, ISFUNC). The exact bit values must come from the kernel source (fetch of bcm2835-power.c failed this session; retry, do not guess register bits).
- Alternative without guessing: capture PM_GRAFX/PM_IMAGE/CM_V3D state on a Linux boot of the same Pi (needs a reboot, so only if mandatory).
