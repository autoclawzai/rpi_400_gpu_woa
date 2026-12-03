/*
 * v3dprobe - phase 1B: bring-up probe for ACPI\BCM2850 (GPU0, VideoCore VI / V3D 4.2).
 *
 * Staged and controlled by DWORD "Stage" in the device's "Device Parameters" key (default 0):
 *   0 = log translated resources + READ-ONLY firmware queries (V3D clock state/rate) via RPIQ mailbox
 *   1 = stage 0 + if the V3D clock is off, set rate (default 500 MHz) and turn it on, re-query
 *   2 = stage 1 + map hub registers (MEM0) and read V3D_HUB_IDENT0..3 - only if clock is on, rate > 0
 *   3 = stage 2 + V3D PM reset release and ASB bridge enable (only if ASB id reads 'brdg') before the read
 * Results: "ResLog" (REG_SZ) in Device Parameters, also KdPrint.
 * The hub registers are never touched below stage 2, and only when the firmware reports clock on.
 */
#include <ntddk.h>
#include <wdf.h>
#include <ntstrsafe.h>
#include <stdarg.h>

#define FILE_DEVICE_RPIQ 2836
#define RPIQ_FUNC_MAILBOX_PROPERTY 2008
#define IOCTL_MAILBOX_PROPERTY \
    CTL_CODE(FILE_DEVICE_RPIQ, RPIQ_FUNC_MAILBOX_PROPERTY, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define TAG_GET_CLOCK_STATE 0x00030001
#define TAG_SET_CLOCK_STATE 0x00038001
#define TAG_GET_CLOCK_RATE  0x00030002
#define TAG_SET_CLOCK_RATE  0x00038002
#define TAG_GET_MAX_RATE    0x00030004
#define TAG_GET_MIN_RATE    0x00030007
#define CLOCK_ID_V3D        5
#define TAG_GET_DOMAIN_STATE 0x00030030
#define TAG_SET_DOMAIN_STATE 0x00038030
#define DOMAIN_V3D          2   /* firmware index = DT binding index + 1 (raspberrypi-power.c); DT V3D=1 */

#pragma pack(push, 1)
typedef struct _MBX2 {          /* tags with two value words */
    ULONG TotalBuffer, RequestResponse, TagID, ResponseLength, Request;
    ULONG A, B, EndTag;
} MBX2;
typedef struct _MBX3 {          /* set-rate: id, rate, skip-turbo */
    ULONG TotalBuffer, RequestResponse, TagID, ResponseLength, Request;
    ULONG A, B, C, EndTag;
} MBX3;
#pragma pack(pop)

/* BCM2711 PM block + V3D async bridge (from Linux bcm2835-power.c); ARM-view addresses */
#define PM_BASE_PA   0xfe100000ULL
#define PM_LEN       0x114
#define ASB_BASE_PA  0xfe00a000ULL
#define ASB_LEN      0x24
#define PM_PASSWORD  0x5a000000UL
#define PM_GRAFX     0x10c
#define PM_V3DRSTN   (1UL << 6)
#define ASB_V3D_S_CTRL 0x08
#define ASB_V3D_M_CTRL 0x0c
#define ASB_AXI_BRDG_ID 0x20
#define ASB_REQ_STOP 1UL
#define ASB_ACK      2UL
#define V3D_HUB_IDENT0 0x08
#define V3D_HUB_IDENT1 0x0c
#define V3D_HUB_IDENT2 0x10
#define V3D_HUB_IDENT3 0x14

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD EvtDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE EvtPrepareHardware;

#define LOGCCH 4096

static VOID Append(PWCHAR buf, PCWSTR fmt, ...)
{
    size_t used = 0; va_list ap;
    RtlStringCchLengthW(buf, LOGCCH, &used);
    va_start(ap, fmt);
    RtlStringCchVPrintfW(buf + used, LOGCCH - used, fmt, ap);
    va_end(ap);
}

static NTSTATUS RpiqCall(FILE_OBJECT *fo, PVOID msg, ULONG len)
{
    KEVENT ev; IO_STATUS_BLOCK iosb = {0};
    DEVICE_OBJECT *devObj = IoGetRelatedDeviceObject(fo);
    IRP *irp; NTSTATUS st;
    KeInitializeEvent(&ev, NotificationEvent, FALSE);
    irp = IoBuildDeviceIoControlRequest(IOCTL_MAILBOX_PROPERTY, devObj, msg, len, msg, len, FALSE, &ev, &iosb);
    if (!irp) return STATUS_INSUFFICIENT_RESOURCES;
    IoGetNextIrpStackLocation(irp)->FileObject = fo;
    iosb.Status = STATUS_NOT_SUPPORTED;
    st = IoCallDriver(devObj, irp);
    if (st == STATUS_PENDING) { KeWaitForSingleObject(&ev, Executive, KernelMode, FALSE, NULL); st = iosb.Status; }
    return st;
}

/* get/set with two words (id, value). returns firmware value in *out. */
static NTSTATUS Mbx2(FILE_OBJECT *fo, ULONG tag, ULONG id, ULONG val, ULONG *out)
{
    MBX2 m; NTSTATUS st;
    RtlZeroMemory(&m, sizeof m);
    m.TotalBuffer = sizeof m; m.TagID = tag; m.ResponseLength = 8; m.A = id; m.B = val;
    st = RpiqCall(fo, &m, sizeof m);
    if (NT_SUCCESS(st)) {
        if (m.RequestResponse != 0x80000000) st = STATUS_UNSUCCESSFUL;
        else *out = m.B;
    }
    return st;
}

static NTSTATUS SetRate(FILE_OBJECT *fo, ULONG id, ULONG hz, ULONG *out)
{
    MBX3 m; NTSTATUS st;
    RtlZeroMemory(&m, sizeof m);
    m.TotalBuffer = sizeof m; m.TagID = TAG_SET_CLOCK_RATE; m.ResponseLength = 8; m.A = id; m.B = hz; m.C = 0;
    st = RpiqCall(fo, &m, sizeof m);
    if (NT_SUCCESS(st)) {
        if (m.RequestResponse != 0x80000000) st = STATUS_UNSUCCESSFUL; else *out = m.B;
    }
    return st;
}

static BOOLEAN AsbEnable(PUCHAR asb, ULONG reg)
{
    ULONG i, v = READ_REGISTER_ULONG((PULONG)(asb + reg));
    WRITE_REGISTER_ULONG((PULONG)(asb + reg), PM_PASSWORD | (v & ~ASB_REQ_STOP));
    for (i = 0; i < 200; i++) {
        if (!(READ_REGISTER_ULONG((PULONG)(asb + reg)) & ASB_ACK)) return TRUE;
        KeStallExecutionProcessor(1);
    }
    return FALSE;
}

/* returns TRUE if the bridge sequence ran; logs everything */
static BOOLEAN V3dAsbPowerOn(PWCHAR log)
{
    PHYSICAL_ADDRESS pm = {0}, ab = {0};
    PUCHAR vpm, vasb; BOOLEAN ok = FALSE;
    pm.QuadPart = PM_BASE_PA; ab.QuadPart = ASB_BASE_PA;
    vpm = (PUCHAR)MmMapIoSpaceEx(pm, PM_LEN, PAGE_READWRITE | PAGE_NOCACHE);
    vasb = (PUCHAR)MmMapIoSpaceEx(ab, ASB_LEN, PAGE_READWRITE | PAGE_NOCACHE);
    if (vpm && vasb) {
        ULONG id = READ_REGISTER_ULONG((PULONG)(vasb + ASB_AXI_BRDG_ID));
        ULONG g0 = READ_REGISTER_ULONG((PULONG)(vpm + PM_GRAFX));
        Append(log, L"asb_id=0x%08lx pm_grafx=0x%08lx; ", id, g0);
        if (id == 0x62726467) { /* "brdg" sanity check, else do not touch anything */
            ULONG g1;
            KeStallExecutionProcessor(1);
            WRITE_REGISTER_ULONG((PULONG)(vpm + PM_GRAFX), PM_PASSWORD | (g0 | PM_V3DRSTN));
            g1 = READ_REGISTER_ULONG((PULONG)(vpm + PM_GRAFX));
            {
                BOOLEAN m = AsbEnable(vasb, ASB_V3D_M_CTRL);
                BOOLEAN sl = AsbEnable(vasb, ASB_V3D_S_CTRL);
                Append(log, L"pm_grafx_after=0x%08lx asb m=%d s=%d; ", g1, m, sl);
                ok = m && sl;
            }
        } else {
            Append(log, L"asb id mismatch, skipped; ");
        }
    } else {
        Append(log, L"PM/ASB map FAILED; ");
    }
    if (vpm) MmUnmapIoSpace(vpm, PM_LEN);
    if (vasb) MmUnmapIoSpace(vasb, ASB_LEN);
    return ok;
}

/* BCM2711: Linux uses the "rpivid_asb" block (bus 0x7ec11000) for the V3D M/S bridge controls */
static BOOLEAN V3dRpividAsbOn(PWCHAR log)
{
    PHYSICAL_ADDRESS ab; PUCHAR v; BOOLEAN ok = FALSE;
    ab.QuadPart = 0xfec11000ULL;
    v = (PUCHAR)MmMapIoSpaceEx(ab, 0x20, PAGE_READWRITE | PAGE_NOCACHE);
    if (!v) { Append(log, L"rpivid_asb map FAILED; "); return FALSE; }
    {
        ULONG s0 = READ_REGISTER_ULONG((PULONG)(v + ASB_V3D_S_CTRL));
        ULONG m0 = READ_REGISTER_ULONG((PULONG)(v + ASB_V3D_M_CTRL));
        Append(log, L"rpivid_asb S=0x%08lx M=0x%08lx; ", s0, m0);
        if (s0 != 0xdeadbeef && m0 != 0xdeadbeef) {
            BOOLEAN m = AsbEnable(v, ASB_V3D_M_CTRL);
            BOOLEAN sl = AsbEnable(v, ASB_V3D_S_CTRL);
            Append(log, L"after S=0x%08lx M=0x%08lx m=%d s=%d; ",
                READ_REGISTER_ULONG((PULONG)(v + ASB_V3D_S_CTRL)), READ_REGISTER_ULONG((PULONG)(v + ASB_V3D_M_CTRL)), m, sl);
            ok = m && sl;
        } else {
            Append(log, L"rpivid_asb unreadable, skipped; ");
        }
    }
    MmUnmapIoSpace(v, 0x20);
    return ok;
}

/* ---- phase 2A: V3D MMU bring-up with a page table, then tear down (no job submitted yet) ---- */
#define V3D_HUB_PA          0xfec00000ULL
#define V3D_HUB_MAP_LEN     0x4000
#define V3D_MMUC_CONTROL    0x1000
#define V3D_MMU_CTL         0x1200
#define V3D_MMU_PT_PA_BASE  0x1204
#define V3D_MMU_ILLEGAL_ADDR 0x1230
#define MMUC_ENABLE 1UL
#define MMUC_FLUSH  2UL
#define MMUC_FLUSHING 4UL
#define MMU_CTL_ENABLE (1UL << 0)
#define MMU_CTL_TLB_CLEAR (1UL << 2)
#define MMU_CTL_TLB_CLEARING (1UL << 7)
#define MMU_CTL_WRITE_VIOLATION_ABORT (1UL << 11)
#define MMU_CTL_PT_INVALID (1UL << 20)
#define MMU_CTL_PT_INVALID_ABORT (1UL << 19)
#define MMU_CTL_CAP_EXCEEDED_ABORT (1UL << 26)
#define MMU_ILLEGAL_ADDR_ENABLE (1UL << 31)
#define PTE_WRITEABLE (1UL << 29)
#define PTE_VALID (1UL << 28)
#define PT_BYTES (4UL * 1024 * 1024)
#define GPU_VA_DATA 0x10000UL
#define DATA_BYTES  0x10000UL

static BOOLEAN WaitClear(PUCHAR base, ULONG reg, ULONG mask)
{
    ULONG i;
    for (i = 0; i < 1000; i++) {
        if (!(READ_REGISTER_ULONG((PULONG)(base + reg)) & mask)) return TRUE;
        KeStallExecutionProcessor(1);
    }
    return FALSE;
}

#define CORE_PA            0xfec04000ULL
#define V3D_CLE_CT0CS      0x100
#define V3D_CLE_CT0CA      0x110
#define V3D_CLE_CT0QBA     0x160
#define V3D_CLE_CT0QEA     0x168
#define V3D_CTL_INT_STS    0x050
#define V3D_MMU_VIO_ID     0x122c
#define V3D_MMU_VIO_ADDR   0x1234
#define CL_NOP             0x01

/* Phase 3A: run a control list of NOPs fetched by the CLE through the MMU. Proves GPU DMA read + MMU + CLE. */
static BOOLEAN V3dRunNopList(PWCHAR log, PUCHAR hub, PVOID data)
{
    PHYSICAL_ADDRESS cpa; PUCHAR core; ULONG i, ca = 0, end = (ULONG)GPU_VA_DATA + 64; BOOLEAN done = FALSE;
    cpa.QuadPart = CORE_PA;
    core = (PUCHAR)MmMapIoSpaceEx(cpa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);
    if (!core) { Append(log, L"cle: core map FAILED; "); return FALSE; }
    RtlFillMemory(data, 64, CL_NOP);
    KeMemoryBarrier();
    Append(log, L"cle: before CS=0x%08lx CA=0x%08lx; ", READ_REGISTER_ULONG((PULONG)(core + V3D_CLE_CT0CS)), READ_REGISTER_ULONG((PULONG)(core + V3D_CLE_CT0CA)));
    WRITE_REGISTER_ULONG((PULONG)(core + V3D_CLE_CT0QBA), (ULONG)GPU_VA_DATA);
    WRITE_REGISTER_ULONG((PULONG)(core + V3D_CLE_CT0QEA), end);       /* queueing the end address starts the list */
    for (i = 0; i < 2000; i++) {                                       /* up to ~20 ms */
        ca = READ_REGISTER_ULONG((PULONG)(core + V3D_CLE_CT0CA));
        if (ca == end) { done = TRUE; break; }
        KeStallExecutionProcessor(10);
    }
    Append(log, L"cle: done=%d after=%lu us CA=0x%08lx CS=0x%08lx core_int=0x%08lx hub_int=0x%08lx mmu_vio_id=0x%08lx mmu_vio_addr=0x%08lx; ",
        done, i * 10, ca, READ_REGISTER_ULONG((PULONG)(core + V3D_CLE_CT0CS)), READ_REGISTER_ULONG((PULONG)(core + V3D_CTL_INT_STS)),
        READ_REGISTER_ULONG((PULONG)(hub + 0x50)), READ_REGISTER_ULONG((PULONG)(hub + V3D_MMU_VIO_ID)), READ_REGISTER_ULONG((PULONG)(hub + V3D_MMU_VIO_ADDR)));
    MmUnmapIoSpace(core, 0x1000);
    return done;
}

/* ---- Phase 3B: TFU job (raster -> LINEARTILE copy, 16x4 R32F). Encodings from Mesa v3d_blit.c (v3d_tfu). ---- */
#define V3D_TFU_CS   0x400
#define V3D_TFU_ICFG 0x408
#define V3D_TFU_IIA  0x40c
#define V3D_TFU_ICA  0x410
#define V3D_TFU_IIS  0x414
#define V3D_TFU_IUA  0x418
#define V3D_TFU_IOA  0x41c
#define V3D_TFU_IOS  0x420
#define V3D_TFU_COEF0 0x424
#define TFU_CS_TFURST (1UL << 31)
#define TFU_CVTCT(cs) (((cs) >> 16) & 0xff)
#define TFU_ICFG_TTYPE_SHIFT 9
#define TFU_ICFG_FORMAT_SHIFT 18
#define TFU_FORMAT_RASTER 0
#define TFU_IOA_FORMAT_SHIFT 3
#define TFU_IOA_FORMAT_LINEARTILE 3
#define TEX_FMT_R32F 29
#define TFU_SRC_VA 0x10000UL
#define TFU_DST_VA 0x11000UL

static BOOLEAN V3dRunTfu(PWCHAR log, PUCHAR hub, PUCHAR data)
{
    PULONG src = (PULONG)data;                       /* GPU VA 0x10000 */
    PULONG dst = (PULONG)(data + (TFU_DST_VA - GPU_VA_DATA));
    ULONG x, y, i, cs0, cs1 = 0, bad = 0; BOOLEAN done = FALSE;
    /* source: 16 x 4 raster, stride 64 bytes. Normal floats near 1.0 so no NaN canonicalisation. */
    for (y = 0; y < 4; y++) for (x = 0; x < 16; x++) src[y * 16 + x] = 0x3f800000UL + (y * 16 + x);
    RtlFillMemory(dst, 256, 0xA5);
    KeMemoryBarrier();
    cs0 = READ_REGISTER_ULONG((PULONG)(hub + V3D_TFU_CS));
    WRITE_REGISTER_ULONG((PULONG)(hub + V3D_TFU_IIA), (ULONG)TFU_SRC_VA);
    WRITE_REGISTER_ULONG((PULONG)(hub + V3D_TFU_IIS), 16);                       /* raster stride in pixels */
    WRITE_REGISTER_ULONG((PULONG)(hub + V3D_TFU_ICA), 0);
    WRITE_REGISTER_ULONG((PULONG)(hub + V3D_TFU_IUA), 0);
    WRITE_REGISTER_ULONG((PULONG)(hub + V3D_TFU_IOA), (ULONG)TFU_DST_VA | (TFU_IOA_FORMAT_LINEARTILE << TFU_IOA_FORMAT_SHIFT));
    WRITE_REGISTER_ULONG((PULONG)(hub + V3D_TFU_IOS), (4UL << 16) | 16UL);       /* height << 16 | width */
    for (i = 0; i < 4; i++) WRITE_REGISTER_ULONG((PULONG)(hub + V3D_TFU_COEF0 + 4 * i), 0);
    /* ICFG last: starts the job */
    WRITE_REGISTER_ULONG((PULONG)(hub + V3D_TFU_ICFG), (TFU_FORMAT_RASTER << TFU_ICFG_FORMAT_SHIFT) | (TEX_FMT_R32F << TFU_ICFG_TTYPE_SHIFT));
    for (i = 0; i < 2000; i++) {
        cs1 = READ_REGISTER_ULONG((PULONG)(hub + V3D_TFU_CS));
        if (TFU_CVTCT(cs1) != TFU_CVTCT(cs0)) { done = TRUE; break; }
        KeStallExecutionProcessor(10);
    }
    KeMemoryBarrier();
    for (y = 0; y < 4; y++) for (x = 0; x < 16; x++) {
        ULONG off = 64 * (x / 4) + (x & 3) * 4 + (y & 3) * 16;      /* LINEARTILE offset, cpp 4 (4x4 utile) */
        if (*(PULONG)((PUCHAR)dst + off) != src[y * 16 + x]) bad++;
    }
    Append(log, L"tfu: done=%d after=%lu us cs0=0x%08lx cs1=0x%08lx mismatches=%lu/64 dst[0..7]=%08lx %08lx %08lx %08lx %08lx %08lx %08lx %08lx hub_int=0x%08lx mmu_vio=0x%08lx/0x%08lx; ",
        done, i * 10, cs0, cs1, bad, dst[0], dst[1], dst[2], dst[3], dst[4], dst[5], dst[6], dst[7],
        READ_REGISTER_ULONG((PULONG)(hub + 0x50)), READ_REGISTER_ULONG((PULONG)(hub + V3D_MMU_VIO_ID)), READ_REGISTER_ULONG((PULONG)(hub + V3D_MMU_VIO_ADDR)));
    if (!done) WRITE_REGISTER_ULONG((PULONG)(hub + V3D_TFU_CS), TFU_CS_TFURST);
    return done;
}

static VOID V3dMmuProbe(PWCHAR log, ULONG stage)
{
    PHYSICAL_ADDRESS lo = {0}, hi, bnd = {0}, hubpa;
    PULONG pt; PVOID scratch, data; PUCHAR hub;
    ULONG i, ctl, ptBytes = 0;
    hi.QuadPart = 0x3c000000;                       /* stay under 1 GB for the first tests */
    hubpa.QuadPart = V3D_HUB_PA;
    {
        /* full table is 4 MB (4 GB VA) but contiguous 4 MB is rarely free: use 1 MB (1 GB VA), else 64 KB (64 MB VA).
           Tests only touch GPU VA 0x10000; never let the GPU use a VA beyond ptBytes/4*4096. */
        PHYSICAL_ADDRESS hiPt; hiPt.QuadPart = 0xfc000000ULL;
        ptBytes = 1024 * 1024;
        pt = (PULONG)MmAllocateContiguousMemorySpecifyCache(ptBytes, lo, hiPt, bnd, MmNonCached);
        if (!pt) { ptBytes = 64 * 1024; pt = (PULONG)MmAllocateContiguousMemorySpecifyCache(ptBytes, lo, hiPt, bnd, MmNonCached); }
    }
    scratch = MmAllocateContiguousMemorySpecifyCache(PAGE_SIZE, lo, hi, bnd, MmNonCached);
    data = MmAllocateContiguousMemorySpecifyCache(DATA_BYTES, lo, hi, bnd, MmNonCached);
    hub = (PUCHAR)MmMapIoSpaceEx(hubpa, V3D_HUB_MAP_LEN, PAGE_READWRITE | PAGE_NOCACHE);
    if (!pt || !scratch || !data || !hub) {
        Append(log, L"mmu: alloc/map FAILED pt=%p scr=%p data=%p hub=%p; ", pt, scratch, data, hub);
        goto out;
    }
    RtlZeroMemory(pt, ptBytes); RtlZeroMemory(scratch, PAGE_SIZE); RtlFillMemory(data, DATA_BYTES, 0xA5);
    {
        ULONG64 dpa = MmGetPhysicalAddress(data).QuadPart;
        ULONG64 ppa = MmGetPhysicalAddress(pt).QuadPart;
        ULONG64 spa = MmGetPhysicalAddress(scratch).QuadPart;
        for (i = 0; i < DATA_BYTES / PAGE_SIZE; i++)
            pt[(GPU_VA_DATA / PAGE_SIZE) + i] = PTE_WRITEABLE | PTE_VALID | (ULONG)((dpa >> 12) + i);
        KeMemoryBarrier();
        Append(log, L"mmu: pt_bytes=0x%lx pt_pa=0x%llx scratch_pa=0x%llx data_pa=0x%llx gpu_va=0x%lx; ", ptBytes, ppa, spa, dpa, GPU_VA_DATA);

        WRITE_REGISTER_ULONG((PULONG)(hub + V3D_MMU_PT_PA_BASE), (ULONG)(ppa >> 12));
        WRITE_REGISTER_ULONG((PULONG)(hub + V3D_MMU_CTL), MMU_CTL_ENABLE | MMU_CTL_PT_INVALID | MMU_CTL_PT_INVALID_ABORT |
                                                          MMU_CTL_WRITE_VIOLATION_ABORT | MMU_CTL_CAP_EXCEEDED_ABORT);
        WRITE_REGISTER_ULONG((PULONG)(hub + V3D_MMU_ILLEGAL_ADDR), (ULONG)(spa >> 12) | MMU_ILLEGAL_ADDR_ENABLE);
        WRITE_REGISTER_ULONG((PULONG)(hub + V3D_MMUC_CONTROL), MMUC_ENABLE);
        /* flush all (v3d_mmu_flush_all) */
        WaitClear(hub, V3D_MMU_CTL, MMU_CTL_TLB_CLEARING);
        ctl = READ_REGISTER_ULONG((PULONG)(hub + V3D_MMU_CTL));
        WRITE_REGISTER_ULONG((PULONG)(hub + V3D_MMU_CTL), ctl | MMU_CTL_TLB_CLEAR);
        WRITE_REGISTER_ULONG((PULONG)(hub + V3D_MMUC_CONTROL), MMUC_FLUSH | MMUC_ENABLE);
        {
            BOOLEAN a = WaitClear(hub, V3D_MMU_CTL, MMU_CTL_TLB_CLEARING);
            BOOLEAN b = WaitClear(hub, V3D_MMUC_CONTROL, MMUC_FLUSHING);
            Append(log, L"mmu: flush tlb_ok=%d mmuc_ok=%d ctl=0x%08lx pt_base=0x%08lx illegal=0x%08lx; ", a, b,
                READ_REGISTER_ULONG((PULONG)(hub + V3D_MMU_CTL)),
                READ_REGISTER_ULONG((PULONG)(hub + V3D_MMU_PT_PA_BASE)),
                READ_REGISTER_ULONG((PULONG)(hub + V3D_MMU_ILLEGAL_ADDR)));
        }
        Append(log, L"hub_int_sts=0x%08lx; ", READ_REGISTER_ULONG((PULONG)(hub + 0x50)));
        if (stage >= 8) {
            BOOLEAN ok = V3dRunNopList(log, hub, data);
            if (ok && stage >= 9) ok = V3dRunTfu(log, hub, (PUCHAR)data);
            if (!ok) {
                /* hard stop: request bridge stop + put V3D in reset (Linux power-off order). Next restart re-runs bring-up. */
                PHYSICAL_ADDRESS pm = {0}, ab = {0}; PUCHAR vpm, vab;
                pm.QuadPart = PM_BASE_PA; ab.QuadPart = 0xfec11000ULL;
                vpm = (PUCHAR)MmMapIoSpaceEx(pm, PM_LEN, PAGE_READWRITE | PAGE_NOCACHE);
                vab = (PUCHAR)MmMapIoSpaceEx(ab, 0x20, PAGE_READWRITE | PAGE_NOCACHE);
                if (vpm && vab) {
                    ULONG v;
                    v = READ_REGISTER_ULONG((PULONG)(vab + ASB_V3D_S_CTRL)); WRITE_REGISTER_ULONG((PULONG)(vab + ASB_V3D_S_CTRL), PM_PASSWORD | (v | ASB_REQ_STOP));
                    v = READ_REGISTER_ULONG((PULONG)(vab + ASB_V3D_M_CTRL)); WRITE_REGISTER_ULONG((PULONG)(vab + ASB_V3D_M_CTRL), PM_PASSWORD | (v | ASB_REQ_STOP));
                    KeStallExecutionProcessor(10);
                    v = READ_REGISTER_ULONG((PULONG)(vpm + PM_GRAFX)); WRITE_REGISTER_ULONG((PULONG)(vpm + PM_GRAFX), PM_PASSWORD | (v & ~PM_V3DRSTN));
                    Append(log, L"cle: FAILED -> V3D bridge stopped + held in reset; ");
                }
                if (vpm) MmUnmapIoSpace(vpm, PM_LEN);
                if (vab) MmUnmapIoSpace(vab, 0x20);
                goto out;
            }
        }
        /* teardown: leave the GPU as we found it */
        WRITE_REGISTER_ULONG((PULONG)(hub + V3D_MMU_CTL), 0);
        WRITE_REGISTER_ULONG((PULONG)(hub + V3D_MMUC_CONTROL), 0);
        Append(log, L"mmu: torn down; ");
    }
out:
    if (hub) MmUnmapIoSpace(hub, V3D_HUB_MAP_LEN);
    if (pt) MmFreeContiguousMemory(pt);
    if (scratch) MmFreeContiguousMemory(scratch);
    if (data) MmFreeContiguousMemory(data);
}

static FILE_OBJECT *OpenRpiq(void)
{
    UNICODE_STRING name = RTL_CONSTANT_STRING(L"\\DosDevices\\RPIQ");
    OBJECT_ATTRIBUTES oa; HANDLE h = NULL; IO_STATUS_BLOCK iosb; FILE_OBJECT *fo = NULL;
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE, NULL, NULL);
    if (!NT_SUCCESS(ZwCreateFile(&h, GENERIC_READ | GENERIC_WRITE, &oa, &iosb, NULL, FILE_ATTRIBUTE_NORMAL,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN, FILE_NON_DIRECTORY_FILE, NULL, 0)))
        return NULL;
    if (!NT_SUCCESS(ObReferenceObjectByHandle(h, GENERIC_READ | GENERIC_WRITE, *IoFileObjectType, KernelMode, (PVOID *)&fo, NULL)))
        fo = NULL;
    ZwClose(h);
    return fo;
}

static VOID Query(FILE_OBJECT *fo, PWCHAR log, PCWSTR tag, ULONG *state, ULONG *rate)
{
    ULONG mn = 0, mx = 0; NTSTATUS s1, s2, s3, s4;
    *state = 0; *rate = 0;
    s1 = Mbx2(fo, TAG_GET_CLOCK_STATE, CLOCK_ID_V3D, 0, state);
    s2 = Mbx2(fo, TAG_GET_CLOCK_RATE, CLOCK_ID_V3D, 0, rate);
    s3 = Mbx2(fo, TAG_GET_MIN_RATE, CLOCK_ID_V3D, 0, &mn);
    s4 = Mbx2(fo, TAG_GET_MAX_RATE, CLOCK_ID_V3D, 0, &mx);
    Append(log, L"%ws[v3d clk state=0x%lx(%x) rate=%lu(%x) min=%lu max=%lu(%x)]; ", tag, *state, s1, *rate, s2, mn, mx, s3 | s4);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG cfg;
    WDF_DRIVER_CONFIG_INIT(&cfg, EvtDeviceAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}

NTSTATUS EvtDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT DeviceInit)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDFDEVICE dev;
    UNREFERENCED_PARAMETER(Driver);
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = EvtPrepareHardware;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnp);
    return WdfDeviceCreate(&DeviceInit, WDF_NO_OBJECT_ATTRIBUTES, &dev);
}

NTSTATUS EvtPrepareHardware(WDFDEVICE Device, WDFCMRESLIST Raw, WDFCMRESLIST Translated)
{
    PWCHAR log = (PWCHAR)ExAllocatePool2(POOL_FLAG_PAGED, LOGCCH * sizeof(WCHAR), 'dp3v');
    ULONG n = WdfCmResourceListGetCount(Translated), i;
    ULONG stage = 0, state = 0, rate = 0, tmp = 0;
    PHYSICAL_ADDRESS hub = {0}; ULONG hubLen = 0;
    WDFKEY key = NULL; UNICODE_STRING name, val;
    FILE_OBJECT *fo;
    UNREFERENCED_PARAMETER(Raw);
    if (!log) return STATUS_SUCCESS;

    if (NT_SUCCESS(WdfDeviceOpenRegistryKey(Device, PLUGPLAY_REGKEY_DEVICE, KEY_READ | KEY_SET_VALUE, WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        RtlInitUnicodeString(&name, L"Stage");
        if (!NT_SUCCESS(WdfRegistryQueryULong(key, &name, &stage))) stage = 0;
    }
    Append(log, L"stage=%lu; ", stage);

    for (i = 0; i < n; i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR d = WdfCmResourceListGetDescriptor(Translated, i);
        if (d->Type == CmResourceTypeMemory) {
            if (i == 0) { hub = d->u.Memory.Start; hubLen = d->u.Memory.Length; }
            Append(log, L"MEM%lu 0x%llx/0x%lx; ", i, d->u.Memory.Start.QuadPart, d->u.Memory.Length);
        } else if (d->Type == CmResourceTypeInterrupt) {
            Append(log, L"IRQ%lu %lu; ", i, d->u.Interrupt.Vector);
        }
    }

    fo = OpenRpiq();
    if (!fo) {
        Append(log, L"RPIQ open FAILED; ");
    } else {
        Query(fo, log, L"q0", &state, &rate);
        {
            ULONG dom = 0xff; NTSTATUS d0 = Mbx2(fo, TAG_GET_DOMAIN_STATE, DOMAIN_V3D, 0, &dom);
            Append(log, L"dom0[v3d state=0x%lx(%x)]; ", dom, d0);
            {
                ULONG di, ds;
                Append(log, L"domains(fw idx):");
                for (di = 1; di <= 14; di++) {
                    ds = 0xfe; Mbx2(fo, TAG_GET_DOMAIN_STATE, di, 0xfe, &ds);
                    Append(log, L" %lu=%lx", di, ds);
                }
                Append(log, L"; ");
            }
            if (stage >= 1 && !(dom & 1)) {
                NTSTATUS d1 = Mbx2(fo, TAG_SET_DOMAIN_STATE, DOMAIN_V3D, 1, &dom);
                NTSTATUS d2 = Mbx2(fo, TAG_GET_DOMAIN_STATE, DOMAIN_V3D, 0, &dom);
                Append(log, L"dom set(%x) -> state=0x%lx(%x); ", d1, dom, d2);
            }
        }
        if (stage >= 1 && !(state & 1)) {
            NTSTATUS sr = SetRate(fo, CLOCK_ID_V3D, 500000000, &tmp);
            NTSTATUS ss = Mbx2(fo, TAG_SET_CLOCK_STATE, CLOCK_ID_V3D, 1, &tmp);
            Append(log, L"set rate(%x) state(%x); ", sr, ss);
            Query(fo, log, L"q1", &state, &rate);
        }
        if (stage >= 2) {
            if (stage >= 3 && (state & 1) && rate > 0) {
                BOOLEAN r = V3dAsbPowerOn(log);
                Append(log, L"asb_on=%d; ", r);
                if (stage >= 6) { r = V3dRpividAsbOn(log); Append(log, L"rpivid_asb_on=%d; ", r); }
                if (stage >= 7 && r) V3dMmuProbe(log, stage);
            }
            if ((state & 1) && rate > 0 && hub.QuadPart && hubLen >= 0x20) {
                PUCHAR va = (PUCHAR)MmMapIoSpaceEx(hub, hubLen, PAGE_READWRITE | PAGE_NOCACHE);
                if (va) {
                    ULONG i0 = READ_REGISTER_ULONG((PULONG)(va + V3D_HUB_IDENT0));
                    ULONG i1 = READ_REGISTER_ULONG((PULONG)(va + V3D_HUB_IDENT1));
                    ULONG i2 = READ_REGISTER_ULONG((PULONG)(va + V3D_HUB_IDENT2));
                    ULONG i3 = READ_REGISTER_ULONG((PULONG)(va + V3D_HUB_IDENT3));
                    Append(log, L"IDENT0=0x%08lx IDENT1=0x%08lx IDENT2=0x%08lx IDENT3=0x%08lx; ", i0, i1, i2, i3);
                    if (stage >= 4) {
                        ULONG k;
                        Append(log, L"hub[0..0x3c]=");
                        for (k = 0; k < 16; k++) Append(log, L"%08lx ", READ_REGISTER_ULONG((PULONG)(va + k * 4)));
                        Append(log, L"; ");
                    }
                    MmUnmapIoSpace(va, hubLen);
                    if (stage >= 5) {
                        PHYSICAL_ADDRESS h0; PUCHAR vh;
                        h0.QuadPart = 0xfe400000ULL;
                        vh = (PUCHAR)MmMapIoSpaceEx(h0, 0x100, PAGE_READWRITE | PAGE_NOCACHE);
                        if (vh) {
                            Append(log, L"hvs_ctrl[0..0xc]=%08lx %08lx %08lx %08lx; ",
                                READ_REGISTER_ULONG((PULONG)(vh + 0)), READ_REGISTER_ULONG((PULONG)(vh + 4)),
                                READ_REGISTER_ULONG((PULONG)(vh + 8)), READ_REGISTER_ULONG((PULONG)(vh + 12)));
                            MmUnmapIoSpace(vh, 0x100);
                        }
                    }
                    if (stage >= 4) {
                        PHYSICAL_ADDRESS c0; PUCHAR vc;
                        c0.QuadPart = 0xfec04000ULL;
                        vc = (PUCHAR)MmMapIoSpaceEx(c0, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);
                        if (vc) {
                            Append(log, L"core0[0..0xc]=%08lx %08lx %08lx %08lx; ",
                                READ_REGISTER_ULONG((PULONG)(vc + 0)), READ_REGISTER_ULONG((PULONG)(vc + 4)),
                                READ_REGISTER_ULONG((PULONG)(vc + 8)), READ_REGISTER_ULONG((PULONG)(vc + 12)));
                            MmUnmapIoSpace(vc, 0x1000);
                        }
                    }
                } else Append(log, L"map FAILED; ");
            } else {
                Append(log, L"stage2 SKIPPED (clock not on); ");
            }
        }
        ObDereferenceObject(fo);
    }

    KdPrint(("v3dprobe: %ws\n", log));
    if (key) {
        RtlInitUnicodeString(&name, L"ResLog");
        RtlInitUnicodeString(&val, log);
        WdfRegistryAssignUnicodeString(key, &name, &val);
        WdfRegistryClose(key);
    }
    ExFreePoolWithTag(log, 'dp3v');
    return STATUS_SUCCESS;
}
