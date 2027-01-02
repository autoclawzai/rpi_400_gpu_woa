/*
 * v3d - persistent KMDF driver for the Raspberry Pi 400 VideoCore VI (V3D 4.2) on ACPI\BCM2850.
 *
 * Phase 3C: hardware is NOT touched when the driver loads (boot-safe). Everything is driven by IOCTLs
 * on \\.\V3DGpu (admin only), see tools/pi/v3dctl.ps1:
 *   INIT      power (RPIQ clock + firmware domain 2, PM V3DRSTN, rpivid ASB), check IDs, MMU + page table,
 *             connect interrupts and unmask them
 *   SELFTEST  CLE NOP list (polled) + TFU raster->LINEARTILE copy completed by INTERRUPT, data verified
 *   FAULT     TFU job reading an unmapped VA: expect MMU page-table-invalid interrupt, TFU stalls, TFURST
 *   RESET     real reset: ASB stop, V3DRSTN low/high, ASB start, MMU/IRQ reprogram
 *   FINI      mask interrupts, MMU off, disconnect, free memory
 * Every IOCTL returns a text log (WCHAR) in the output buffer.
 *
 * Register/encoding sources: Linux drivers/gpu/drm/v3d (raspberrypi/linux), Mesa v3d_blit.c, bcm2835-power.c.
 */
#include <ntddk.h>
#include <wdf.h>
#include <ntstrsafe.h>
#include <stdarg.h>

/* ---------- IOCTLs ---------- */
#define V3D_DEV 0x8000
#define IOCTL_V3D_INIT     CTL_CODE(V3D_DEV, 0x800, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_V3D_SELFTEST CTL_CODE(V3D_DEV, 0x801, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_V3D_RESET    CTL_CODE(V3D_DEV, 0x802, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_V3D_FINI     CTL_CODE(V3D_DEV, 0x803, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_V3D_STATUS   CTL_CODE(V3D_DEV, 0x804, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_V3D_BO_CREATE CTL_CODE(V3D_DEV, 0x810, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_V3D_BO_MAP    CTL_CODE(V3D_DEV, 0x811, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_V3D_BO_FREE   CTL_CODE(V3D_DEV, 0x812, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_V3D_TFU       CTL_CODE(V3D_DEV, 0x813, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_V3D_CSD       CTL_CODE(V3D_DEV, 0x814, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_V3D_READREG   CTL_CODE(V3D_DEV, 0x815, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_V3D_TFU_RAW   CTL_CODE(V3D_DEV, 0x816, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_V3D_CL       CTL_CODE(V3D_DEV, 0x817, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_V3D_FAULT    CTL_CODE(V3D_DEV, 0x805, METHOD_BUFFERED, FILE_ANY_ACCESS)

/* ---------- RPIQ mailbox ---------- */
#define FILE_DEVICE_RPIQ 2836
#define IOCTL_MAILBOX_PROPERTY CTL_CODE(FILE_DEVICE_RPIQ, 2008, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define TAG_GET_CLOCK_STATE  0x00030001
#define TAG_SET_CLOCK_STATE  0x00038001
#define TAG_GET_CLOCK_RATE   0x00030002
#define TAG_SET_CLOCK_RATE   0x00038002
#define TAG_GET_DOMAIN_STATE 0x00030030
#define TAG_SET_DOMAIN_STATE 0x00038030
#define CLOCK_ID_V3D 5
#define DOMAIN_V3D   2          /* firmware index = DT index (1) + 1 */

#pragma pack(push, 1)
typedef struct _MBX2 { ULONG TotalBuffer, RequestResponse, TagID, ResponseLength, Request, A, B, EndTag; } MBX2;
typedef struct _MBX3 { ULONG TotalBuffer, RequestResponse, TagID, ResponseLength, Request, A, B, C, EndTag; } MBX3;
#pragma pack(pop)

/* ---------- registers ---------- */
#define HUB_PA   0xfec00000ULL
#define HUB_LEN  0x4000
#define CORE_PA  0xfec04000ULL
#define CORE_LEN 0x1000
#define PM_PA    0xfe100000ULL
#define PM_LEN   0x114
#define RASB_PA  0xfec11000ULL     /* BCM2711 rpivid_asb block: V3D bridge controls */
#define RASB_LEN 0x20

#define PM_PASSWORD 0x5a000000UL
#define PM_GRAFX    0x10c
#define PM_V3DRSTN  (1UL << 6)
#define ASB_S_CTRL  0x08
#define ASB_M_CTRL  0x0c
#define ASB_REQ_STOP 1UL
#define ASB_ACK      2UL

#define HUB_IDENT0 0x08
#define HUB_INT_STS 0x50
#define HUB_INT_CLR 0x58
#define HUB_INT_MSK_SET 0x60
#define HUB_INT_MSK_CLR 0x64
#define HUB_INT_MMU_WRV (1UL << 5)
#define HUB_INT_MMU_PTI (1UL << 4)
#define HUB_INT_MMU_CAP (1UL << 3)
#define HUB_INT_TFUC    (1UL << 1)
#define HUB_IRQS (HUB_INT_MMU_WRV | HUB_INT_MMU_PTI | HUB_INT_MMU_CAP | HUB_INT_TFUC)

#define CORE_IDENT0 0x00
#define CTL_INT_STS 0x50
#define CTL_INT_CLR 0x58
#define CTL_INT_MSK_SET 0x60
#define CTL_INT_MSK_CLR 0x64
#define INT_OUTOMEM (1UL << 2)
#define INT_FLDONE  (1UL << 1)
#define INT_FRDONE  (1UL << 0)
#define INT_CSDDONE (1UL << 7)
#define INT_GMPV    (1UL << 5)
#define CORE_IRQS (INT_OUTOMEM | INT_FLDONE | INT_FRDONE | INT_CSDDONE | INT_GMPV)

#define CLE_CT0CS  0x100
#define CLE_CT0CA  0x110
#define CLE_CT0QBA 0x160
#define CLE_CT0QEA 0x168
#define CLE_CT1CS  0x104
#define CLE_CT1CA  0x114
#define CLE_CT1QBA 0x164
#define CLE_CT1QEA 0x16c
#define CLE_CT0QMA 0x170
#define CLE_CT0QMS 0x174
#define CLE_CT0QTS 0x180
#define CLE_QTS_ENABLE (1UL << 1)
#define PTB_BPOA 0x308
#define PTB_BPOS 0x30c
#define OVERFLOW_BYTES (256UL * 1024)
#define MAXOVF 16
#define CL_NOP 0x01

#define MMUC_CONTROL 0x1000
#define MMU_CTL 0x1200
#define MMU_PT_PA_BASE 0x1204
#define MMU_VIO_ID 0x122c
#define MMU_ILLEGAL_ADDR 0x1230
#define MMU_VIO_ADDR 0x1234
#define MMUC_ENABLE 1UL
#define MMUC_FLUSH 2UL
#define MMUC_FLUSHING 4UL
#define MMU_CTL_ENABLE (1UL << 0)
#define MMU_CTL_TLB_CLEAR (1UL << 2)
#define MMU_CTL_TLB_CLEARING (1UL << 7)
#define MMU_CTL_WRV_ABORT (1UL << 11)
#define MMU_CTL_PT_INVALID_ABORT (1UL << 19)
#define MMU_CTL_PT_INVALID (1UL << 20)
#define MMU_CTL_CAP_EXCEEDED_ABORT (1UL << 26)
#define MMU_ILLEGAL_ENABLE (1UL << 31)
#define PTE_WRITEABLE (1UL << 29)
#define PTE_VALID (1UL << 28)

#define CSD_STATUS 0x900
#define CSD_CFG(n) (0x904 + 4 * (n))
#define CTL_SLCACTL 0x24
#define CTL_L2TCACTL 0x30
#define L2TCACTL_TMUWCF (1UL << 8)
#define L2TCACTL_L2TFLS 1UL
#define L2TCACTL_FLM_CLEAN (2UL << 1)
#define TFU_CS 0x400
#define TFU_ICFG 0x408
#define TFU_IIA 0x40c
#define TFU_ICA 0x410
#define TFU_IIS 0x414
#define TFU_IUA 0x418
#define TFU_IOA 0x41c
#define TFU_IOS 0x420
#define TFU_COEF0 0x424
#define TFU_CS_TFURST (1UL << 31)
#define TFU_CVTCT(cs) (((cs) >> 16) & 0xff)
#define TFU_ICFG_IOC 1UL
#define TFU_ICFG_TTYPE_SHIFT 9
#define TFU_ICFG_FORMAT_SHIFT 18
#define TFU_IOA_FORMAT_SHIFT 3
#define TFU_IOA_LINEARTILE 3
#define TEX_FMT_R32F 29

#define GPU_VA_DATA 0x10000UL
#define DATA_BYTES  0x10000UL
#define TFU_SRC_VA  0x10000UL
#define TFU_DST_VA  0x11000UL
#define BAD_VA      0x00800000UL        /* never mapped */

#define RD(b, o)    READ_REGISTER_ULONG((PULONG)((b) + (o)))
#define WR(b, o, v) WRITE_REGISTER_ULONG((PULONG)((b) + (o)), (v))

#define LOGCCH 4096
#define MAXBO 256
#define VA_FIRST_PAGE 0x100     /* 1 MB; below it: fixed selftest region */
typedef struct _V3D_BO { BOOLEAN used; PMDL mdl; ULONG va, pages; PVOID uva; PEPROCESS owner; WDFFILEOBJECT fo; } V3D_BO;
#define MAX_TOTAL_PAGES (768UL * 1024 * 1024 / 4096)   /* cap on pinned BO memory (4 GB device) */
#pragma pack(push, 4)
typedef struct _BO_CREATE_IN { ULONG size; } BO_CREATE_IN;
typedef struct _BO_CREATE_OUT { ULONG status, handle, gpuVa, size; } BO_CREATE_OUT;
typedef struct _BO_MAP_OUT { ULONG status; ULONG64 userVa; } BO_MAP_OUT;
typedef struct _BO_H_IN { ULONG handle; } BO_H_IN;
typedef struct _TFU_IN { ULONG srcVa, dstVa, width, height, timeoutMs; } TFU_IN;
typedef struct _CSD_IN { ULONG cfg[7]; ULONG timeoutMs; } CSD_IN;
typedef struct _CSD_OUT { ULONG status, csdStatus0, csdStatus1, coreSts, usec; } CSD_OUT;
typedef struct _REG_IN { ULONG space, offset; } REG_IN;      /* space 0 = hub, 1 = core0 */
typedef struct _REG_OUT { ULONG status, value; } REG_OUT;
typedef struct _TFU_RAW_IN { ULONG icfg, iia, iis, ica, iua, ioa, ios, coef[4], timeoutMs; } TFU_RAW_IN;
typedef struct _CL_IN { ULONG bclStart, bclEnd, rclStart, rclEnd, qma, qms, qts, timeoutMs; } CL_IN;
typedef struct _CL_OUT { ULONG status, hubSts, coreSts, usec, ooms, ct0cs, ct1cs, vioId, vioAddr, mmuCtl, ct0ca, ct1ca; ULONG snap[56]; } CL_OUT;
typedef struct _TFU_OUT { ULONG status, cvtct0, cvtct1, hubSts, usec; } TFU_OUT;
#pragma pack(pop)
#define MAXIRQ 4
/* The DSDT lists GSIV 42 and 74 (looks like SPI numbers without +32). V3D is SPI 73/74 => GIC INTID 105/106. We add them as extra interrupt requirements. */
#define EXTRA_GSIV_A 105
#define EXTRA_GSIV_B 106

typedef struct _V3D_CTX {
    WDFDEVICE Device;
    PUCHAR hub, core, pm, rasb;
    CM_PARTIAL_RESOURCE_DESCRIPTOR irqDesc[MAXIRQ];
    ULONG nIrq;
    PKINTERRUPT irqObj[MAXIRQ];
    KDPC dpc;
    KEVENT evt;
    volatile LONG hubSts, coreSts, isrCount, isrEntry[MAXIRQ];
    volatile LONG irqLive;
    BOOLEAN up;
    PULONG pt; ULONG ptBytes; PVOID scratch; PVOID data;
    PWCHAR log;
    V3D_BO bo[MAXBO]; PULONG vaMap; ULONG vaPages; ULONG totalPages;
    KEVENT lock;          /* synchronization event used as a mutex between IOCTLs and EvtFileCleanup (NOT a fast mutex: that blocks the special kernel APCs that complete synchronous IRPs to RPIQ -> deadlock) */
} V3D_CTX, *PV3D_CTX;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(V3D_CTX, GetCtx)

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD EvtDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE EvtPrepareHardware;
EVT_WDF_DEVICE_FILTER_RESOURCE_REQUIREMENTS EvtFilterAddReq;
EVT_WDF_DEVICE_RELEASE_HARDWARE EvtReleaseHardware;
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL EvtIoDeviceControl;
EVT_WDF_FILE_CLEANUP EvtFileCleanup;
KSERVICE_ROUTINE V3dIsr;
KDEFERRED_ROUTINE V3dDpc;

static VOID Log(PV3D_CTX c, PCWSTR fmt, ...)
{
    size_t used = 0; va_list ap;
    RtlStringCchLengthW(c->log, LOGCCH, &used);
    va_start(ap, fmt);
    RtlStringCchVPrintfW(c->log + used, LOGCCH - used, fmt, ap);
    va_end(ap);
}

/* ---------- interrupts ---------- */
BOOLEAN V3dIsr(PKINTERRUPT Interrupt, PVOID Context)
{
    PV3D_CTX c = (PV3D_CTX)Context; ULONG h, k;
    { ULONG q; for (q = 0; q < MAXIRQ; q++) if (Interrupt == c->irqObj[q]) { InterlockedIncrement(&c->isrEntry[q]); break; } }
    if (!c->irqLive) return FALSE;
    h = RD(c->hub, HUB_INT_STS) & HUB_IRQS;
    k = RD(c->core, CTL_INT_STS) & CORE_IRQS;
    if (!h && !k) return FALSE;
    if (h) WR(c->hub, HUB_INT_CLR, h);
    if (k) WR(c->core, CTL_INT_CLR, k);
    InterlockedOr(&c->hubSts, (LONG)h);
    InterlockedOr(&c->coreSts, (LONG)k);
    InterlockedIncrement(&c->isrCount);
    KeInsertQueueDpc(&c->dpc, NULL, NULL);
    return TRUE;
}

VOID V3dDpc(PKDPC Dpc, PVOID Context, PVOID A1, PVOID A2)
{
    PV3D_CTX c = (PV3D_CTX)Context;
    UNREFERENCED_PARAMETER(Dpc); UNREFERENCED_PARAMETER(A1); UNREFERENCED_PARAMETER(A2);
    KeSetEvent(&c->evt, IO_NO_INCREMENT, FALSE);
}

static NTSTATUS ConnectIrqs(PV3D_CTX c)
{
    ULONG i;
    for (i = 0; i < c->nIrq; i++) {
        IO_CONNECT_INTERRUPT_PARAMETERS p; NTSTATUS st;
        PCM_PARTIAL_RESOURCE_DESCRIPTOR d = &c->irqDesc[i];
        if (c->irqObj[i]) continue;
        RtlZeroMemory(&p, sizeof p);
        p.Version = CONNECT_FULLY_SPECIFIED_GROUP;
        p.FullySpecified.PhysicalDeviceObject = WdfDeviceWdmGetPhysicalDevice(c->Device);
        p.FullySpecified.InterruptObject = &c->irqObj[i];
        p.FullySpecified.ServiceRoutine = V3dIsr;
        p.FullySpecified.ServiceContext = c;
        p.FullySpecified.SpinLock = NULL;
        p.FullySpecified.SynchronizeIrql = (KIRQL)d->u.Interrupt.Level;
        p.FullySpecified.FloatingSave = FALSE;
        p.FullySpecified.ShareVector = (d->ShareDisposition == CmResourceShareShared);
        p.FullySpecified.Vector = d->u.Interrupt.Vector;
        p.FullySpecified.Irql = (KIRQL)d->u.Interrupt.Level;
        p.FullySpecified.InterruptMode = (d->Flags & CM_RESOURCE_INTERRUPT_LATCHED) ? Latched : LevelSensitive;
        p.FullySpecified.ProcessorEnableMask = d->u.Interrupt.Affinity;
        p.FullySpecified.Group = 0;
        st = IoConnectInterruptEx(&p);
        if (!NT_SUCCESS(st)) { Log(c, L"IoConnectInterruptEx[%lu] failed 0x%08lx; ", i, st); c->irqObj[i] = NULL; return st; }
    }
    return STATUS_SUCCESS;
}

static VOID DisconnectIrqs(PV3D_CTX c)
{
    ULONG i;
    c->irqLive = 0;
    for (i = 0; i < c->nIrq; i++) {
        if (c->irqObj[i]) {
            IO_DISCONNECT_INTERRUPT_PARAMETERS p;
            RtlZeroMemory(&p, sizeof p);
            p.Version = CONNECT_FULLY_SPECIFIED_GROUP;
            p.ConnectionContext.InterruptObject = c->irqObj[i];
            IoDisconnectInterruptEx(&p);
            c->irqObj[i] = NULL;
        }
    }
    KeFlushQueuedDpcs();
}

static VOID IrqProgram(PV3D_CTX c)
{
    WR(c->hub, HUB_INT_MSK_CLR, 0xffffffff);
    WR(c->hub, HUB_INT_CLR, 0xffffffff);
    WR(c->core, CTL_INT_MSK_CLR, 0xffffffff);
    WR(c->core, CTL_INT_CLR, 0xffffffff);
    c->hubSts = 0; c->coreSts = 0; c->isrCount = 0;
    KeClearEvent(&c->evt);
    c->irqLive = 1;
    WR(c->hub, HUB_INT_MSK_SET, HUB_IRQS);
    WR(c->core, CTL_INT_MSK_SET, CORE_IRQS);
}

static VOID IrqMaskAll(PV3D_CTX c)
{
    c->irqLive = 0;
    if (c->hub) { WR(c->hub, HUB_INT_MSK_CLR, 0xffffffff); WR(c->hub, HUB_INT_CLR, 0xffffffff); }
    if (c->core) { WR(c->core, CTL_INT_MSK_CLR, 0xffffffff); WR(c->core, CTL_INT_CLR, 0xffffffff); }
}

/* ---------- RPIQ ---------- */
static NTSTATUS RpiqCall(FILE_OBJECT *fo, PVOID msg, ULONG len)
{
    KEVENT ev; IO_STATUS_BLOCK iosb = {0};
    DEVICE_OBJECT *dev = IoGetRelatedDeviceObject(fo); IRP *irp; NTSTATUS st;
    KeInitializeEvent(&ev, NotificationEvent, FALSE);
    irp = IoBuildDeviceIoControlRequest(IOCTL_MAILBOX_PROPERTY, dev, msg, len, msg, len, FALSE, &ev, &iosb);
    if (!irp) return STATUS_INSUFFICIENT_RESOURCES;
    IoGetNextIrpStackLocation(irp)->FileObject = fo;
    iosb.Status = STATUS_NOT_SUPPORTED;
    st = IoCallDriver(dev, irp);
    if (st == STATUS_PENDING) { KeWaitForSingleObject(&ev, Executive, KernelMode, FALSE, NULL); st = iosb.Status; }
    return st;
}
static NTSTATUS Mbx2(FILE_OBJECT *fo, ULONG tag, ULONG id, ULONG val, ULONG *out)
{
    MBX2 m; NTSTATUS st; RtlZeroMemory(&m, sizeof m);
    m.TotalBuffer = sizeof m; m.TagID = tag; m.ResponseLength = 8; m.A = id; m.B = val;
    st = RpiqCall(fo, &m, sizeof m);
    if (NT_SUCCESS(st)) { if (m.RequestResponse != 0x80000000) st = STATUS_UNSUCCESSFUL; else *out = m.B; }
    return st;
}
static NTSTATUS MbxSetRate(FILE_OBJECT *fo, ULONG id, ULONG hz, ULONG *out)
{
    MBX3 m; NTSTATUS st; RtlZeroMemory(&m, sizeof m);
    m.TotalBuffer = sizeof m; m.TagID = TAG_SET_CLOCK_RATE; m.ResponseLength = 8; m.A = id; m.B = hz;
    st = RpiqCall(fo, &m, sizeof m);
    if (NT_SUCCESS(st)) { if (m.RequestResponse != 0x80000000) st = STATUS_UNSUCCESSFUL; else *out = m.B; }
    return st;
}
static FILE_OBJECT *OpenRpiq(void)
{
    UNICODE_STRING name = RTL_CONSTANT_STRING(L"\\DosDevices\\RPIQ");
    OBJECT_ATTRIBUTES oa; HANDLE h = NULL; IO_STATUS_BLOCK iosb; FILE_OBJECT *fo = NULL;
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE, NULL, NULL);
    if (!NT_SUCCESS(ZwCreateFile(&h, GENERIC_READ | GENERIC_WRITE, &oa, &iosb, NULL, FILE_ATTRIBUTE_NORMAL,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN, FILE_NON_DIRECTORY_FILE, NULL, 0))) return NULL;
    if (!NT_SUCCESS(ObReferenceObjectByHandle(h, GENERIC_READ | GENERIC_WRITE, *IoFileObjectType, KernelMode, (PVOID *)&fo, NULL))) fo = NULL;
    ZwClose(h);
    return fo;
}

/* ---------- power / bridge ---------- */
static BOOLEAN AsbEnable(PUCHAR b, ULONG reg)
{
    ULONG i, v = RD(b, reg);
    WR(b, reg, PM_PASSWORD | (v & ~ASB_REQ_STOP));
    for (i = 0; i < 200; i++) { if (!(RD(b, reg) & ASB_ACK)) return TRUE; KeStallExecutionProcessor(1); }
    return FALSE;
}
static BOOLEAN AsbDisable(PUCHAR b, ULONG reg)
{
    ULONG i, v = RD(b, reg);
    WR(b, reg, PM_PASSWORD | (v | ASB_REQ_STOP));
    for (i = 0; i < 200; i++) { if (RD(b, reg) & ASB_ACK) return TRUE; KeStallExecutionProcessor(1); }
    return FALSE;
}

/* firmware clock + domain, PM reset release, bridges, ID check */
static BOOLEAN V3dPowerOn(PV3D_CTX c)
{
    FILE_OBJECT *fo = OpenRpiq(); ULONG st = 0, rate = 0, dom = 0, tmp = 0, v;
    if (!fo) { Log(c, L"RPIQ open failed; "); return FALSE; }
    Mbx2(fo, TAG_GET_CLOCK_STATE, CLOCK_ID_V3D, 0, &st);
    if (!(st & 1)) { MbxSetRate(fo, CLOCK_ID_V3D, 500000000, &tmp); Mbx2(fo, TAG_SET_CLOCK_STATE, CLOCK_ID_V3D, 1, &tmp); }
    Mbx2(fo, TAG_GET_CLOCK_STATE, CLOCK_ID_V3D, 0, &st);
    Mbx2(fo, TAG_GET_CLOCK_RATE, CLOCK_ID_V3D, 0, &rate);
    Mbx2(fo, TAG_GET_DOMAIN_STATE, DOMAIN_V3D, 0, &dom);
    if (!(dom & 1)) { Mbx2(fo, TAG_SET_DOMAIN_STATE, DOMAIN_V3D, 1, &tmp); Mbx2(fo, TAG_GET_DOMAIN_STATE, DOMAIN_V3D, 0, &dom); }
    ObDereferenceObject(fo);
    Log(c, L"clk=%lx@%lu dom=%lx; ", st, rate, dom);
    if (!(st & 1) || !(dom & 1)) return FALSE;

    KeStallExecutionProcessor(1);
    v = RD(c->pm, PM_GRAFX);
    WR(c->pm, PM_GRAFX, PM_PASSWORD | (v | PM_V3DRSTN));
    if (!AsbEnable(c->rasb, ASB_M_CTRL) || !AsbEnable(c->rasb, ASB_S_CTRL)) { Log(c, L"asb enable timeout; "); return FALSE; }
    {
        ULONG i0 = RD(c->core, CORE_IDENT0), h0 = RD(c->hub, HUB_IDENT0);
        Log(c, L"core_id=%08lx hub_id=%08lx; ", i0, h0);
        if (i0 != 0x04443356 || h0 != 0x42554856) return FALSE;
    }
    return TRUE;
}

/* ---------- MMU ---------- */
static VOID MmuProgram(PV3D_CTX c)
{
    ULONG64 ppa = MmGetPhysicalAddress(c->pt).QuadPart, spa = MmGetPhysicalAddress(c->scratch).QuadPart;
    ULONG ctl, i;
    WR(c->hub, MMU_PT_PA_BASE, (ULONG)(ppa >> 12));
    WR(c->hub, MMU_CTL, MMU_CTL_ENABLE | MMU_CTL_PT_INVALID | MMU_CTL_PT_INVALID_ABORT | MMU_CTL_WRV_ABORT | MMU_CTL_CAP_EXCEEDED_ABORT);
    WR(c->hub, MMU_ILLEGAL_ADDR, (ULONG)(spa >> 12) | MMU_ILLEGAL_ENABLE);
    WR(c->hub, MMUC_CONTROL, MMUC_ENABLE);
    for (i = 0; i < 1000 && (RD(c->hub, MMU_CTL) & MMU_CTL_TLB_CLEARING); i++) KeStallExecutionProcessor(1);
    ctl = RD(c->hub, MMU_CTL);
    WR(c->hub, MMU_CTL, ctl | MMU_CTL_TLB_CLEAR);
    WR(c->hub, MMUC_CONTROL, MMUC_FLUSH | MMUC_ENABLE);
    for (i = 0; i < 1000 && ((RD(c->hub, MMU_CTL) & MMU_CTL_TLB_CLEARING) || (RD(c->hub, MMUC_CONTROL) & MMUC_FLUSHING)); i++) KeStallExecutionProcessor(1);
}

static BOOLEAN AllocMemory(PV3D_CTX c)
{
    PHYSICAL_ADDRESS lo = {0}, hi, hiPt, bnd = {0};
    ULONG i; ULONG64 dpa;
    hi.QuadPart = 0x3c000000; hiPt.QuadPart = 0xfc000000ULL;
    if (c->pt) return TRUE;
    c->ptBytes = 4 * 1024 * 1024;
    c->pt = (PULONG)MmAllocateContiguousMemorySpecifyCache(c->ptBytes, lo, hiPt, bnd, MmNonCached);
    if (!c->pt) { c->ptBytes = 1024 * 1024; c->pt = (PULONG)MmAllocateContiguousMemorySpecifyCache(c->ptBytes, lo, hiPt, bnd, MmNonCached); }
    if (!c->pt) { c->ptBytes = 64 * 1024; c->pt = (PULONG)MmAllocateContiguousMemorySpecifyCache(c->ptBytes, lo, hiPt, bnd, MmNonCached); }
    c->scratch = MmAllocateContiguousMemorySpecifyCache(PAGE_SIZE, lo, hi, bnd, MmNonCached);
    c->data = MmAllocateContiguousMemorySpecifyCache(DATA_BYTES, lo, hi, bnd, MmNonCached);
    if (!c->pt || !c->scratch || !c->data) return FALSE;
    c->vaPages = c->ptBytes / sizeof(ULONG);
    c->vaMap = (PULONG)ExAllocatePool2(POOL_FLAG_NON_PAGED, (c->vaPages + 31) / 8, 'd3vV');
    if (!c->vaMap) return FALSE;
    RtlZeroMemory(c->pt, c->ptBytes); RtlZeroMemory(c->scratch, PAGE_SIZE); RtlFillMemory(c->data, DATA_BYTES, 0xA5);
    dpa = MmGetPhysicalAddress(c->data).QuadPart;
    for (i = 0; i < DATA_BYTES / PAGE_SIZE; i++) c->pt[(GPU_VA_DATA / PAGE_SIZE) + i] = PTE_WRITEABLE | PTE_VALID | (ULONG)((dpa >> 12) + i);
    { ULONG sp = (ULONG)(MmGetPhysicalAddress(c->scratch).QuadPart >> 12);      /* experiment: unmapped low VA -> writable scratch page */
      for (i = 0; i < VA_FIRST_PAGE; i++) if (!c->pt[i]) c->pt[i] = PTE_WRITEABLE | PTE_VALID | sp; }
    KeMemoryBarrier();
    Log(c, L"pt=%luKB@0x%llx data@0x%llx; ", c->ptBytes / 1024, MmGetPhysicalAddress(c->pt).QuadPart, dpa);
    return TRUE;
}

static VOID FreeMemory(PV3D_CTX c)
{
    if (c->vaMap) { ExFreePool(c->vaMap); c->vaMap = NULL; }
    if (c->pt) MmFreeContiguousMemory(c->pt);
    if (c->scratch) MmFreeContiguousMemory(c->scratch);
    if (c->data) MmFreeContiguousMemory(c->data);
    c->pt = NULL; c->scratch = NULL; c->data = NULL; c->ptBytes = 0;
}

/* ---------- operations ---------- */
static NTSTATUS DoInit(PV3D_CTX c)
{
    if (c->up) { Log(c, L"already up; "); return STATUS_SUCCESS; }
    if (!c->hub || !c->core || !c->pm || !c->rasb) { Log(c, L"registers not mapped; "); return STATUS_DEVICE_NOT_READY; }
    if (!V3dPowerOn(c)) return STATUS_DEVICE_NOT_READY;
    if (!AllocMemory(c)) { Log(c, L"alloc failed; "); FreeMemory(c); return STATUS_INSUFFICIENT_RESOURCES; }
    MmuProgram(c);
    if (!NT_SUCCESS(ConnectIrqs(c))) { DisconnectIrqs(c); return STATUS_UNSUCCESSFUL; }
    IrqProgram(c);
    c->up = TRUE;
    Log(c, L"mmu_ctl=%08lx irq_connected=%lu; INIT OK; ", RD(c->hub, MMU_CTL), c->nIrq);
    return STATUS_SUCCESS;
}

static VOID BoFreeAll(PV3D_CTX c);
static VOID DoFini(PV3D_CTX c)
{
    BoFreeAll(c);
    IrqMaskAll(c);
    DisconnectIrqs(c);
    if (c->hub && c->up) { WR(c->hub, MMU_CTL, 0); WR(c->hub, MMUC_CONTROL, 0); }
    FreeMemory(c);
    c->up = FALSE;
    Log(c, L"FINI OK; ");
}

static NTSTATUS DoReset(PV3D_CTX c)
{
    ULONG v;
    if (!c->up) { Log(c, L"not up; "); return STATUS_DEVICE_NOT_READY; }
    IrqMaskAll(c);
    KeFlushQueuedDpcs();
    {
        BOOLEAN s = AsbDisable(c->rasb, ASB_S_CTRL), m = AsbDisable(c->rasb, ASB_M_CTRL);
        Log(c, L"asb stop s=%d m=%d; ", s, m);
    }
    v = RD(c->pm, PM_GRAFX);
    WR(c->pm, PM_GRAFX, PM_PASSWORD | (v & ~PM_V3DRSTN));
    KeStallExecutionProcessor(10);
    WR(c->pm, PM_GRAFX, PM_PASSWORD | (v | PM_V3DRSTN));
    KeStallExecutionProcessor(10);
    if (!AsbEnable(c->rasb, ASB_M_CTRL) || !AsbEnable(c->rasb, ASB_S_CTRL)) { Log(c, L"asb enable timeout; "); return STATUS_DEVICE_NOT_READY; }
    {
        ULONG i0 = RD(c->core, CORE_IDENT0);
        Log(c, L"after reset core_id=%08lx; ", i0);
        if (i0 != 0x04443356) return STATUS_DEVICE_NOT_READY;
    }
    MmuProgram(c);
    IrqProgram(c);
    Log(c, L"RESET OK; ");
    return STATUS_SUCCESS;
}

static BOOLEAN RunNop(PV3D_CTX c)
{
    ULONG i, ca = 0, end = (ULONG)GPU_VA_DATA + 64; BOOLEAN done = FALSE;
    RtlFillMemory(c->data, 64, CL_NOP); KeMemoryBarrier();
    WR(c->core, CLE_CT0QBA, (ULONG)GPU_VA_DATA);
    WR(c->core, CLE_CT0QEA, end);
    for (i = 0; i < 2000; i++) { ca = RD(c->core, CLE_CT0CA); if (ca == end) { done = TRUE; break; } KeStallExecutionProcessor(10); }
    Log(c, L"nop: done=%d CA=0x%08lx; ", done, ca);
    return done;
}

/* TFU job; returns TRUE if it completed (per CVTCT) */
static BOOLEAN TfuSubmit(PV3D_CTX c, ULONG srcVa, ULONG dstVa, BOOLEAN useIoc)
{
    ULONG i;
    WR(c->hub, TFU_IIA, srcVa); WR(c->hub, TFU_IIS, 16); WR(c->hub, TFU_ICA, 0); WR(c->hub, TFU_IUA, 0);
    WR(c->hub, TFU_IOA, dstVa | (TFU_IOA_LINEARTILE << TFU_IOA_FORMAT_SHIFT));
    WR(c->hub, TFU_IOS, (4UL << 16) | 16UL);
    for (i = 0; i < 4; i++) WR(c->hub, TFU_COEF0 + 4 * i, 0);
    WR(c->hub, TFU_ICFG, (TEX_FMT_R32F << TFU_ICFG_TTYPE_SHIFT) | (useIoc ? TFU_ICFG_IOC : 0));
    return TRUE;
}

static NTSTATUS DoSelftest(PV3D_CTX c)
{
    PULONG src = (PULONG)c->data, dst = (PULONG)((PUCHAR)c->data + (TFU_DST_VA - GPU_VA_DATA));
    ULONG x, y, bad = 0, cs0, cs1; LARGE_INTEGER to; NTSTATUS w; LARGE_INTEGER t0, t1, f;
    if (!c->up) { Log(c, L"not up; "); return STATUS_DEVICE_NOT_READY; }
    if (!RunNop(c)) return STATUS_IO_TIMEOUT;

    for (y = 0; y < 4; y++) for (x = 0; x < 16; x++) src[y * 16 + x] = 0x3f800000UL + (y * 16 + x);
    RtlFillMemory(dst, 256, 0xA5); KeMemoryBarrier();
    c->hubSts = 0; c->coreSts = 0; c->isrCount = 0; KeClearEvent(&c->evt);
    cs0 = RD(c->hub, TFU_CS);
    t0 = KeQueryPerformanceCounter(&f);
    TfuSubmit(c, (ULONG)TFU_SRC_VA, (ULONG)TFU_DST_VA, TRUE);
    to.QuadPart = -2000000LL;                                   /* 200 ms */
    w = KeWaitForSingleObject(&c->evt, Executive, KernelMode, FALSE, &to);
    t1 = KeQueryPerformanceCounter(NULL);
    cs1 = RD(c->hub, TFU_CS);
    KeMemoryBarrier();
    for (y = 0; y < 4; y++) for (x = 0; x < 16; x++) {
        ULONG off = 64 * (x / 4) + (x & 3) * 4 + (y & 3) * 16;
        if (*(PULONG)((PUCHAR)dst + off) != src[y * 16 + x]) bad++;
    }
    Log(c, L"tfu-irq: wait=%s us=%I64d isr=%ld hubSts=%lx coreSts=%lx cvtct %lu->%lu mismatches=%lu/64; ",
        (w == STATUS_SUCCESS) ? L"INTERRUPT" : L"TIMEOUT",
        (t1.QuadPart - t0.QuadPart) * 1000000 / f.QuadPart, c->isrCount, c->hubSts, c->coreSts, TFU_CVTCT(cs0), TFU_CVTCT(cs1), bad);
    Log(c, L"isrEntry=%ld/%ld/%ld/%ld; post: hub sts=%08lx msk=%08lx core sts=%08lx msk=%08lx; ", c->isrEntry[0], c->isrEntry[1], c->isrEntry[2], c->isrEntry[3], RD(c->hub, HUB_INT_STS), RD(c->hub, 0x5c), RD(c->core, CTL_INT_STS), RD(c->core, 0x5c));
    {
        BOOLEAN polledTfuc = (RD(c->hub, HUB_INT_STS) & HUB_INT_TFUC) != 0;
        if (bad || (!(c->hubSts & HUB_INT_TFUC) && !polledTfuc) || TFU_CVTCT(cs1) == TFU_CVTCT(cs0)) { Log(c, L"SELFTEST FAIL; "); return STATUS_UNSUCCESSFUL; }
        if (w != STATUS_SUCCESS) { WR(c->hub, HUB_INT_CLR, HUB_INT_TFUC); Log(c, L"(irq line not delivered, completion seen by polling INT_STS) "); }
    }
    Log(c, L"SELFTEST PASS; ");
    return STATUS_SUCCESS;
}

static NTSTATUS DoFault(PV3D_CTX c)
{
    LARGE_INTEGER to; NTSTATUS w; ULONG cs0, cs1;
    if (!c->up) { Log(c, L"not up; "); return STATUS_DEVICE_NOT_READY; }
    c->hubSts = 0; c->coreSts = 0; c->isrCount = 0; KeClearEvent(&c->evt);
    cs0 = RD(c->hub, TFU_CS);
    TfuSubmit(c, (ULONG)BAD_VA, (ULONG)TFU_DST_VA, TRUE);       /* source VA is unmapped */
    to.QuadPart = -2000000LL;
    w = KeWaitForSingleObject(&c->evt, Executive, KernelMode, FALSE, &to);
    cs1 = RD(c->hub, TFU_CS);
    Log(c, L"fault: wait=%s isr=%ld hubSts=%lx (PTI=0x10 WRV=0x20 CAP=0x08 TFUC=0x02) cvtct %lu->%lu vio_id=%08lx vio_addr=%08lx; ",
        (w == STATUS_SUCCESS) ? L"INTERRUPT" : L"TIMEOUT", c->isrCount, c->hubSts, TFU_CVTCT(cs0), TFU_CVTCT(cs1),
        RD(c->hub, MMU_VIO_ID), RD(c->hub, MMU_VIO_ADDR));
    {
        ULONG polled = RD(c->hub, HUB_INT_STS);
        Log(c, L"polled hub sts=%08lx; ", polled);
        WR(c->hub, HUB_INT_CLR, 0xffffffff);
        WR(c->hub, TFU_CS, TFU_CS_TFURST);
        Log(c, L"TFURST sent; cs=%08lx; ", RD(c->hub, TFU_CS));
        Log(c, ((c->hubSts | polled) & (HUB_INT_MMU_PTI | HUB_INT_MMU_WRV | HUB_INT_MMU_CAP)) ? L"FAULT DETECTED; " : L"FAULT NOT SEEN; ");
    }
    return STATUS_SUCCESS;
}



/* ---------- buffer objects (Phase 4A) ---------- */
static VOID MmuFlush(PV3D_CTX c)
{
    ULONG i, ctl = RD(c->hub, MMU_CTL);
    WR(c->hub, MMU_CTL, ctl | MMU_CTL_TLB_CLEAR);
    WR(c->hub, MMUC_CONTROL, MMUC_FLUSH | MMUC_ENABLE);
    for (i = 0; i < 1000 && ((RD(c->hub, MMU_CTL) & MMU_CTL_TLB_CLEARING) || (RD(c->hub, MMUC_CONTROL) & MMUC_FLUSHING)); i++) KeStallExecutionProcessor(1);
}
static ULONG VaAlloc(PV3D_CTX c, ULONG pages)
{
    ULONG limit = c->ptBytes / sizeof(ULONG), start = 0, run = 0, i;
    if (!c->vaMap) return 0;
    pages = (pages + 31) & ~31UL;                       /* 128 KB GMP granularity (like Linux v3d) */
    for (i = VA_FIRST_PAGE; i < limit; i++) {
        if (c->vaMap[i / 32] & (1UL << (i % 32))) { run = 0; continue; }
        if (run == 0) { if (i % 32) continue; start = i; }
        if (++run == pages) { ULONG k; for (k = start; k < start + pages; k++) c->vaMap[k / 32] |= (1UL << (k % 32)); return start; }
    }
    return 0;
}
static VOID VaFree(PV3D_CTX c, ULONG page, ULONG pages)
{ ULONG k; pages = (pages + 31) & ~31UL; for (k = page; k < page + pages; k++) c->vaMap[k / 32] &= ~(1UL << (k % 32)); }

static NTSTATUS BoCreate(PV3D_CTX c, WDFFILEOBJECT fo, ULONG size, BO_CREATE_OUT *o)
{
    PHYSICAL_ADDRESS lo = {0}, hi, skip = {0}; PMDL mdl; ULONG pages, h, va, i; PPFN_NUMBER pfn;
    if (!c->up) return STATUS_DEVICE_NOT_READY;
    if (!size || size > 64 * 1024 * 1024) return STATUS_INVALID_PARAMETER;
    pages = (size + PAGE_SIZE - 1) / PAGE_SIZE;
    if (c->totalPages + pages > MAX_TOTAL_PAGES) return STATUS_QUOTA_EXCEEDED;
    for (h = 0; h < MAXBO && c->bo[h].used; h++);
    if (h == MAXBO) return STATUS_INSUFFICIENT_RESOURCES;
    hi.QuadPart = 0x3c000000;
    mdl = MmAllocatePagesForMdlEx(lo, hi, skip, (SIZE_T)pages * PAGE_SIZE, MmNonCached, MM_ALLOCATE_FULLY_REQUIRED);
    if (!mdl) return STATUS_INSUFFICIENT_RESOURCES;
    va = VaAlloc(c, pages);
    if (!va) { MmFreePagesFromMdl(mdl); ExFreePool(mdl); return STATUS_INSUFFICIENT_RESOURCES; }
    pfn = MmGetMdlPfnArray(mdl);
    for (i = 0; i < pages; i++) c->pt[va + i] = PTE_WRITEABLE | PTE_VALID | (ULONG)pfn[i];
    KeMemoryBarrier();
    MmuFlush(c);
    c->bo[h].used = TRUE; c->bo[h].mdl = mdl; c->bo[h].va = va; c->bo[h].pages = pages; c->bo[h].uva = NULL; c->bo[h].owner = NULL; c->bo[h].fo = fo; c->totalPages += pages;
    o->handle = h + 1; o->gpuVa = va * PAGE_SIZE; o->size = pages * PAGE_SIZE;
    return STATUS_SUCCESS;
}
static NTSTATUS BoMap(PV3D_CTX c, ULONG handle, ULONG64 *uva)
{
    V3D_BO *b; PVOID m;
    if (!handle || handle > MAXBO || !c->bo[handle - 1].used) return STATUS_INVALID_HANDLE;
    b = &c->bo[handle - 1];
    if (b->uva) { if (b->owner != PsGetCurrentProcess()) return STATUS_DEVICE_BUSY; *uva = (ULONG64)b->uva; return STATUS_SUCCESS; }
    __try { m = MmMapLockedPagesSpecifyCache(b->mdl, UserMode, MmNonCached, NULL, FALSE, NormalPagePriority | MdlMappingNoExecute); }
    __except (EXCEPTION_EXECUTE_HANDLER) { m = NULL; }
    if (!m) return STATUS_INSUFFICIENT_RESOURCES;
    b->uva = m; b->owner = PsGetCurrentProcess(); *uva = (ULONG64)m;
    return STATUS_SUCCESS;
}
static NTSTATUS BoFreeOne(PV3D_CTX c, ULONG idx, BOOLEAN force)
{
    V3D_BO *b = &c->bo[idx]; ULONG i;
    if (!b->used) return STATUS_INVALID_HANDLE;
    if (b->uva) {
        if (b->owner != PsGetCurrentProcess()) return STATUS_DEVICE_BUSY;   /* never free pages still mapped in another process */
        MmUnmapLockedPages(b->uva, b->mdl); b->uva = NULL;
    }
    if (c->pt) { for (i = 0; i < b->pages; i++) c->pt[b->va + i] = 0; KeMemoryBarrier(); if (c->up) MmuFlush(c); }
    VaFree(c, b->va, b->pages);
    MmFreePagesFromMdl(b->mdl); ExFreePool(b->mdl);
    if (c->totalPages >= b->pages) c->totalPages -= b->pages;
    RtlZeroMemory(b, sizeof *b);
    UNREFERENCED_PARAMETER(force);
    return STATUS_SUCCESS;
}
static VOID BoFreeAll(PV3D_CTX c)
{ ULONG i; for (i = 0; i < MAXBO; i++) if (c->bo[i].used) BoFreeOne(c, i, TRUE); }

/* polled TFU job on arbitrary VAs, R32F raster -> LINEARTILE */
static NTSTATUS TfuRun(PV3D_CTX c, TFU_IN *in, TFU_OUT *o)
{
    ULONG i, cs0, ms; LARGE_INTEGER t0, t1, f;
    if (!c->up) return STATUS_DEVICE_NOT_READY;
    if ((in->width & 3) || (in->height & 3) || !in->width || !in->height || in->width > 4096 || in->height > 4096) return STATUS_INVALID_PARAMETER;
    ms = in->timeoutMs ? in->timeoutMs : 200; if (ms > 5000) ms = 5000;
    cs0 = RD(c->hub, TFU_CS);
    WR(c->hub, HUB_INT_CLR, HUB_INT_TFUC);
    t0 = KeQueryPerformanceCounter(&f);
    WR(c->hub, TFU_IIA, in->srcVa); WR(c->hub, TFU_IIS, in->width); WR(c->hub, TFU_ICA, 0); WR(c->hub, TFU_IUA, 0);
    WR(c->hub, TFU_IOA, in->dstVa | (TFU_IOA_LINEARTILE << TFU_IOA_FORMAT_SHIFT));
    WR(c->hub, TFU_IOS, (in->height << 16) | in->width);
    for (i = 0; i < 4; i++) WR(c->hub, TFU_COEF0 + 4 * i, 0);
    WR(c->hub, TFU_ICFG, (TEX_FMT_R32F << TFU_ICFG_TTYPE_SHIFT));
    for (i = 0; i < ms * 100; i++) { if (TFU_CVTCT(RD(c->hub, TFU_CS)) != TFU_CVTCT(cs0)) break; KeStallExecutionProcessor(10); }
    t1 = KeQueryPerformanceCounter(NULL);
    o->cvtct0 = TFU_CVTCT(cs0); o->cvtct1 = TFU_CVTCT(RD(c->hub, TFU_CS));
    o->hubSts = RD(c->hub, HUB_INT_STS); o->usec = (ULONG)((t1.QuadPart - t0.QuadPart) * 1000000 / f.QuadPart);
    WR(c->hub, HUB_INT_CLR, 0xffffffff);
    KeMemoryBarrier();
    if (o->cvtct0 == o->cvtct1) { WR(c->hub, TFU_CS, TFU_CS_TFURST); return STATUS_IO_TIMEOUT; }
    return STATUS_SUCCESS;
}


static VOID L2tWait(PV3D_CTX c) { ULONG i; for (i = 0; i < 10000 && (RD(c->core, CTL_L2TCACTL) & (L2TCACTL_L2TFLS | L2TCACTL_TMUWCF)); i++) KeStallExecutionProcessor(10); }

/* polled compute dispatch; cfg[] is the same layout as drm_v3d_submit_csd.cfg */
static NTSTATUS CsdRun(PV3D_CTX c, CSD_IN *in, CSD_OUT *o)
{
    ULONG i, ms; LARGE_INTEGER t0, t1, f; BOOLEAN done = FALSE;
    if (!c->up) return STATUS_DEVICE_NOT_READY;
    if (!(in->cfg[0] >> 16) || !(in->cfg[1] >> 16) || !(in->cfg[2] >> 16)) return STATUS_INVALID_PARAMETER;
    ms = in->timeoutMs ? in->timeoutMs : 500; if (ms > 5000) ms = 5000;
    /* invalidate caches (outside in): L2T flush, then slice caches */
    WR(c->core, CTL_L2TCACTL, L2TCACTL_L2TFLS); L2tWait(c);
    WR(c->core, CTL_SLCACTL, 0x0f0f0f0fUL);
    WR(c->core, CTL_INT_CLR, INT_CSDDONE);
    o->csdStatus0 = RD(c->core, CSD_STATUS);
    t0 = KeQueryPerformanceCounter(&f);
    for (i = 1; i < 7; i++) WR(c->core, CSD_CFG(i), in->cfg[i]);
    KeMemoryBarrier();
    WR(c->core, CSD_CFG(0), in->cfg[0]);                 /* queues the dispatch */
    for (i = 0; i < ms * 100; i++) { if (RD(c->core, CTL_INT_STS) & INT_CSDDONE) { done = TRUE; break; } KeStallExecutionProcessor(10); }
    t1 = KeQueryPerformanceCounter(NULL);
    o->usec = (ULONG)((t1.QuadPart - t0.QuadPart) * 1000000 / f.QuadPart);
    o->csdStatus1 = RD(c->core, CSD_STATUS);
    o->coreSts = RD(c->core, CTL_INT_STS);
    WR(c->core, CTL_INT_CLR, 0xffffffff);
    if (!done) return STATUS_IO_TIMEOUT;
    /* make shader writes visible: TMU write-combiner flush + L2T clean */
    WR(c->core, CTL_L2TCACTL, L2TCACTL_TMUWCF); L2tWait(c);
    WR(c->core, CTL_L2TCACTL, L2TCACTL_L2TFLS | L2TCACTL_FLM_CLEAN); L2tWait(c);
    KeMemoryBarrier();
    return STATUS_SUCCESS;
}


/* ---------- graphics: binner (CT0) + renderer (CT1) job, polled (Phase 4C) ---------- */
static BOOLEAN ClOvfAdd(PV3D_CTX c, ULONG *ovf, ULONG *n)
{
    BO_CREATE_OUT bo;
    if (*n >= MAXOVF) return FALSE;
    RtlZeroMemory(&bo, sizeof bo);
    if (!NT_SUCCESS(BoCreate(c, NULL, OVERFLOW_BYTES, &bo))) return FALSE;
    ovf[(*n)++] = bo.handle;
    WR(c->core, PTB_BPOA, bo.gpuVa);
    WR(c->core, PTB_BPOS, bo.size);
    return TRUE;
}

/* waits until INT_STS has 'mask'; serves binner out-of-memory by handing it overflow BOs. 0 ok, 1 timeout, 2 oom failure */
static ULONG ClWait(PV3D_CTX c, ULONG mask, ULONG ms, ULONG *ovf, ULONG *nOvf, ULONG *ooms)
{
    ULONG i, sts;
    for (i = 0; i < ms * 100; i++) {
        sts = RD(c->core, CTL_INT_STS);
        if (sts & INT_OUTOMEM) {
            (*ooms)++;
            if (!ClOvfAdd(c, ovf, nOvf)) return 2;
            WR(c->core, CTL_INT_CLR, INT_OUTOMEM);
            continue;
        }
        if ((sts & mask) == mask) return 0;
        if (sts & INT_GMPV) return 3;
        /* MMU fault bits are only recorded here (reported in hubSts); a fatal one will show up as a timeout */
        KeStallExecutionProcessor(10);
    }
    return 1;
}

static NTSTATUS ClRun(PV3D_CTX c, CL_IN *in, CL_OUT *o)
{
    ULONG ms, ovf[MAXOVF], nOvf = 0, i, r = 0; LARGE_INTEGER t0, t1, f;
    ULONG64 limit; ULONG rc = 0; BOOLEAN haveBin, haveRen; NTSTATUS st = STATUS_SUCCESS;
    if (!c->up) return STATUS_DEVICE_NOT_READY;
    haveBin = in->bclEnd != in->bclStart; haveRen = in->rclEnd != in->rclStart;
    if (!haveBin && !haveRen) return STATUS_SUCCESS;
    limit = (ULONG64)(c->ptBytes / sizeof(ULONG)) * PAGE_SIZE;
    if ((haveBin && (in->bclStart < (ULONG)(VA_FIRST_PAGE * PAGE_SIZE) || in->bclEnd <= in->bclStart || (ULONG64)in->bclEnd > limit)) ||
        (haveRen && (in->rclStart < (ULONG)(VA_FIRST_PAGE * PAGE_SIZE) || in->rclEnd <= in->rclStart || (ULONG64)in->rclEnd > limit))) return STATUS_INVALID_PARAMETER;
    ms = in->timeoutMs ? in->timeoutMs : 1000; if (ms > 10000) ms = 10000;

    WR(c->core, CTL_L2TCACTL, L2TCACTL_L2TFLS); L2tWait(c);
    WR(c->core, CTL_SLCACTL, 0x0f0f0f0fUL);
    WR(c->core, CTL_INT_CLR, INT_FLDONE | INT_FRDONE | INT_OUTOMEM | INT_GMPV);
    WR(c->hub, HUB_INT_CLR, HUB_IRQS);
    KeMemoryBarrier();
    t0 = KeQueryPerformanceCounter(&f);
    o->ooms = 0;

    if (haveBin) {
        if (!ClOvfAdd(c, ovf, &nOvf)) { st = STATUS_INSUFFICIENT_RESOURCES; goto cleanup; }   /* pre-arm overflow memory */
        if (in->qma) {      /* EXPERIMENT: pre-terminate every 128-byte initial tile list block with RETURN_FROM_SUB_LIST (0x12) */
            for (i = 0; i < MAXBO; i++) {
                V3D_BO *b = &c->bo[i]; ULONG64 lo = (ULONG64)b->va * PAGE_SIZE;
                if (b->used && in->qma >= lo && in->qma < lo + (ULONG64)b->pages * PAGE_SIZE) {
                    PUCHAR k = (PUCHAR)MmGetSystemAddressForMdlSafe(b->mdl, NormalPagePriority | MdlMappingNoExecute);
                    if (k) { ULONG off = (ULONG)(in->qma - lo), n = in->qms, q; for (q = 0; q + 128 <= n && off + q < b->pages * PAGE_SIZE; q += 128) k[off + q] = 0x12; KeMemoryBarrier(); }
                    break;
                }
            }
        }
        if (in->qma) { WR(c->core, CLE_CT0QMA, in->qma); WR(c->core, CLE_CT0QMS, in->qms); }
        if (in->qts) WR(c->core, CLE_CT0QTS, (in->qts & 0xfff) ? in->qts : (CLE_QTS_ENABLE | in->qts));   /* low bits set by caller = experiment override */
        WR(c->core, CLE_CT0QBA, in->bclStart);
        WR(c->core, CLE_CT0QEA, in->bclEnd);
        r = ClWait(c, INT_FLDONE, ms, ovf, &nOvf, &o->ooms);
        if (r) { rc = 1; goto fail; }
    }
    if (haveRen) {
        WR(c->core, CLE_CT1QBA, in->rclStart);
        WR(c->core, CLE_CT1QEA, in->rclEnd);
        r = ClWait(c, INT_FRDONE, ms, ovf, &nOvf, &o->ooms);
        if (r) { rc = 2; goto fail; }
    }
    t1 = KeQueryPerformanceCounter(NULL);
    o->usec = (ULONG)((t1.QuadPart - t0.QuadPart) * 1000000 / f.QuadPart);
    o->coreSts = RD(c->core, CTL_INT_STS); o->hubSts = RD(c->hub, HUB_INT_STS);
    o->ct0cs = RD(c->core, CLE_CT0CS); o->ct1cs = RD(c->core, CLE_CT1CS);
    for (i = 0; i < 48; i++) o->snap[i] = RD(c->core, 0x100 + 4 * i);
    for (i = 0; i < 8; i++) o->snap[48 + i] = RD(c->core, 0x300 + 4 * i);
    o->vioId = RD(c->hub, MMU_VIO_ID); o->vioAddr = RD(c->hub, MMU_VIO_ADDR); o->mmuCtl = RD(c->hub, MMU_CTL);
    WR(c->hub, HUB_INT_CLR, HUB_IRQS);
    WR(c->core, CTL_INT_CLR, 0xffffffff);
    WR(c->core, CTL_L2TCACTL, L2TCACTL_TMUWCF); L2tWait(c);
    WR(c->core, CTL_L2TCACTL, L2TCACTL_L2TFLS | L2TCACTL_FLM_CLEAN); L2tWait(c);
    KeMemoryBarrier();
    goto cleanup;
fail:
    t1 = KeQueryPerformanceCounter(NULL);
    o->usec = (ULONG)((t1.QuadPart - t0.QuadPart) * 1000000 / f.QuadPart);
    o->coreSts = RD(c->core, CTL_INT_STS); o->hubSts = RD(c->hub, HUB_INT_STS);
    o->ct0cs = RD(c->core, CLE_CT0CS); o->ct1cs = RD(c->core, CLE_CT1CS);
    o->vioId = RD(c->hub, MMU_VIO_ID); o->vioAddr = RD(c->hub, MMU_VIO_ADDR); o->mmuCtl = RD(c->hub, MMU_CTL);
    o->ct0ca = RD(c->core, CLE_CT0CA); o->ct1ca = RD(c->core, CLE_CT1CA);
    for (i = 0; i < 48; i++) o->snap[i] = RD(c->core, 0x100 + 4 * i);      /* CLE register snapshot for post-mortem */
    for (i = 0; i < 8; i++) o->snap[48 + i] = RD(c->core, 0x300 + 4 * i);  /* PTB */
    Log(c, L"CL fail stage=%lu reason=%lu core=%08lx hub=%08lx ct0cs=%08lx ct1cs=%08lx ooms=%lu; ", rc, r, o->coreSts, o->hubSts, o->ct0cs, o->ct1cs, o->ooms);
    st = (r == 1) ? STATUS_IO_TIMEOUT : (r == 2) ? STATUS_INSUFFICIENT_RESOURCES : STATUS_ACCESS_VIOLATION;
    WR(c->core, CTL_L2TCACTL, L2TCACTL_TMUWCF); L2tWait(c);                 /* push whatever the binner wrote so post-mortem reads see it */
    WR(c->core, CTL_L2TCACTL, L2TCACTL_L2TFLS | L2TCACTL_FLM_CLEAN); L2tWait(c);
    DoReset(c);                                        /* hung or faulted: bring the GPU back to a clean state */
cleanup:
    for (i = 0; i < nOvf; i++) BoFreeOne(c, ovf[i] - 1, TRUE);
    return st;
}


/* read-only register window for GET_PARAM style queries (identity / config registers only) */
static NTSTATUS ReadReg(PV3D_CTX c, REG_IN *in, REG_OUT *o)
{
    if (!c->hub || !c->core) return STATUS_DEVICE_NOT_READY;
    if (in->offset & 3) return STATUS_INVALID_PARAMETER;
    if (in->space == 0 && in->offset <= 0x20) { o->value = RD(c->hub, in->offset); return STATUS_SUCCESS; }
    if (in->space == 1 && in->offset <= 0x20) { o->value = RD(c->core, in->offset); return STATUS_SUCCESS; }
    return STATUS_ACCESS_DENIED;
}

/* TFU job with every register supplied by the caller (as drm_v3d_submit_tfu); polled */
static NTSTATUS TfuRaw(PV3D_CTX c, TFU_RAW_IN *in, TFU_OUT *o)
{
    ULONG i, cs0, ms; LARGE_INTEGER t0, t1, f;
    if (!c->up) return STATUS_DEVICE_NOT_READY;
    ms = in->timeoutMs ? in->timeoutMs : 500; if (ms > 5000) ms = 5000;
    cs0 = RD(c->hub, TFU_CS);
    WR(c->hub, HUB_INT_CLR, HUB_INT_TFUC);
    t0 = KeQueryPerformanceCounter(&f);
    WR(c->hub, TFU_IIA, in->iia); WR(c->hub, TFU_IIS, in->iis); WR(c->hub, TFU_ICA, in->ica); WR(c->hub, TFU_IUA, in->iua);
    WR(c->hub, TFU_IOA, in->ioa); WR(c->hub, TFU_IOS, in->ios);
    for (i = 0; i < 4; i++) WR(c->hub, TFU_COEF0 + 4 * i, in->coef[i]);
    WR(c->hub, TFU_ICFG, in->icfg & ~TFU_ICFG_IOC);        /* completion is polled */
    for (i = 0; i < ms * 100; i++) { if (TFU_CVTCT(RD(c->hub, TFU_CS)) != TFU_CVTCT(cs0)) break; KeStallExecutionProcessor(10); }
    t1 = KeQueryPerformanceCounter(NULL);
    o->cvtct0 = TFU_CVTCT(cs0); o->cvtct1 = TFU_CVTCT(RD(c->hub, TFU_CS));
    o->hubSts = RD(c->hub, HUB_INT_STS); o->usec = (ULONG)((t1.QuadPart - t0.QuadPart) * 1000000 / f.QuadPart);
    WR(c->hub, HUB_INT_CLR, 0xffffffff);
    KeMemoryBarrier();
    if (o->cvtct0 == o->cvtct1) { WR(c->hub, TFU_CS, TFU_CS_TFURST); return STATUS_IO_TIMEOUT; }
    return STATUS_SUCCESS;
}

/* binary IOCTLs; returns TRUE if handled */
static BOOLEAN HandleBin(PV3D_CTX c, WDFREQUEST Request, ULONG Code)
{
    PVOID in = NULL, out = NULL; size_t il = 0, ol = 0; NTSTATUS st = STATUS_INVALID_PARAMETER;
    switch (Code) {
    case IOCTL_V3D_BO_CREATE: {
        BO_CREATE_OUT *o; BO_CREATE_IN *i;
        if (!NT_SUCCESS(WdfRequestRetrieveInputBuffer(Request, sizeof *i, &in, &il)) || !NT_SUCCESS(WdfRequestRetrieveOutputBuffer(Request, sizeof *o, &out, &ol))) break;
        i = in; o = out; { ULONG sz = i->size; RtlZeroMemory(o, sizeof *o); o->status = BoCreate(c, WdfRequestGetFileObject(Request), sz, o); }
        WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, sizeof *o); return TRUE; }
    case IOCTL_V3D_BO_MAP: {
        BO_MAP_OUT *o; BO_H_IN *i;
        if (!NT_SUCCESS(WdfRequestRetrieveInputBuffer(Request, sizeof *i, &in, &il)) || !NT_SUCCESS(WdfRequestRetrieveOutputBuffer(Request, sizeof *o, &out, &ol))) break;
        i = in; o = out; { ULONG hd = i->handle; RtlZeroMemory(o, sizeof *o); o->status = BoMap(c, hd, &o->userVa); }
        WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, sizeof *o); return TRUE; }
    case IOCTL_V3D_BO_FREE: {
        ULONG *o; BO_H_IN *i;
        if (!NT_SUCCESS(WdfRequestRetrieveInputBuffer(Request, sizeof *i, &in, &il)) || !NT_SUCCESS(WdfRequestRetrieveOutputBuffer(Request, sizeof *o, &out, &ol))) break;
        i = in; o = out;
        *o = (!i->handle || i->handle > MAXBO) ? (ULONG)STATUS_INVALID_HANDLE : (ULONG)BoFreeOne(c, i->handle - 1, FALSE);
        WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, sizeof(ULONG)); return TRUE; }
    case IOCTL_V3D_TFU: {
        TFU_OUT *o; TFU_IN *i;
        if (!NT_SUCCESS(WdfRequestRetrieveInputBuffer(Request, sizeof *i, &in, &il)) || !NT_SUCCESS(WdfRequestRetrieveOutputBuffer(Request, sizeof *o, &out, &ol))) break;
        i = in; o = out; { TFU_IN cp = *i; RtlZeroMemory(o, sizeof *o); o->status = TfuRun(c, &cp, o); }
        WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, sizeof *o); return TRUE; }
    case IOCTL_V3D_CSD: {
        CSD_OUT *o; CSD_IN *i;
        if (!NT_SUCCESS(WdfRequestRetrieveInputBuffer(Request, sizeof *i, &in, &il)) || !NT_SUCCESS(WdfRequestRetrieveOutputBuffer(Request, sizeof *o, &out, &ol))) break;
        i = in; o = out; { CSD_IN cp = *i; RtlZeroMemory(o, sizeof *o); o->status = CsdRun(c, &cp, o); }
        WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, sizeof *o); return TRUE; }
    case IOCTL_V3D_CL: {
        CL_IN *i; static CL_OUT tmp;                        /* serialized by the ioctl lock; legacy callers pass only the first 12 dwords */
        if (!NT_SUCCESS(WdfRequestRetrieveInputBuffer(Request, sizeof *i, &in, &il)) || !NT_SUCCESS(WdfRequestRetrieveOutputBuffer(Request, FIELD_OFFSET(CL_OUT, snap), &out, &ol))) break;
        i = in; { CL_IN cp = *i; RtlZeroMemory(&tmp, sizeof tmp); tmp.status = ClRun(c, &cp, &tmp); }
        if (ol > sizeof tmp) ol = sizeof tmp;
        RtlCopyMemory(out, &tmp, ol);
        WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, ol); return TRUE; }
    case IOCTL_V3D_READREG: {
        REG_OUT *o; REG_IN *i;
        if (!NT_SUCCESS(WdfRequestRetrieveInputBuffer(Request, sizeof *i, &in, &il)) || !NT_SUCCESS(WdfRequestRetrieveOutputBuffer(Request, sizeof *o, &out, &ol))) break;
        i = in; o = out; { REG_IN cp = *i; RtlZeroMemory(o, sizeof *o); o->status = ReadReg(c, &cp, o); }
        WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, sizeof *o); return TRUE; }
    case IOCTL_V3D_TFU_RAW: {
        TFU_OUT *o; TFU_RAW_IN *i;
        if (!NT_SUCCESS(WdfRequestRetrieveInputBuffer(Request, sizeof *i, &in, &il)) || !NT_SUCCESS(WdfRequestRetrieveOutputBuffer(Request, sizeof *o, &out, &ol))) break;
        i = in; o = out; { TFU_RAW_IN cp = *i; RtlZeroMemory(o, sizeof *o); o->status = TfuRaw(c, &cp, o); }
        WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, sizeof *o); return TRUE; }
    default: return FALSE;
    }
    WdfRequestComplete(Request, st);
    return TRUE;
}

/* ---------- WDF plumbing ---------- */
NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG cfg;
    WDF_DRIVER_CONFIG_INIT(&cfg, EvtDeviceAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}

NTSTATUS EvtDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT DeviceInit)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp; WDF_OBJECT_ATTRIBUTES attr; WDFDEVICE dev; NTSTATUS st;
    WDF_IO_QUEUE_CONFIG qc; WDFQUEUE q; PV3D_CTX c;
    DECLARE_CONST_UNICODE_STRING(link, L"\\DosDevices\\V3DGpu");
    UNREFERENCED_PARAMETER(Driver);
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = EvtPrepareHardware;
    pnp.EvtDeviceReleaseHardware = EvtReleaseHardware;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnp);
    { WDF_FILEOBJECT_CONFIG fc; WDF_FILEOBJECT_CONFIG_INIT(&fc, NULL, NULL, EvtFileCleanup); WdfDeviceInitSetFileObjectConfig(DeviceInit, &fc, WDF_NO_OBJECT_ATTRIBUTES); }
    { WDF_FDO_EVENT_CALLBACKS fdo; WDF_FDO_EVENT_CALLBACKS_INIT(&fdo); fdo.EvtDeviceFilterAddResourceRequirements = EvtFilterAddReq; WdfFdoInitSetEventCallbacks(DeviceInit, &fdo); }
    { DECLARE_CONST_UNICODE_STRING(sddl, L"D:P(A;;GA;;;SY)(A;;GA;;;BA)"); WdfDeviceInitAssignSDDLString(DeviceInit, &sddl); }
    { DECLARE_CONST_UNICODE_STRING(nm, L"\\Device\\V3DGpu"); st = WdfDeviceInitAssignName(DeviceInit, &nm); if (!NT_SUCCESS(st)) return st; }
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, V3D_CTX);
    st = WdfDeviceCreate(&DeviceInit, &attr, &dev);
    if (!NT_SUCCESS(st)) return st;
    c = GetCtx(dev);
    c->Device = dev;
    KeInitializeEvent(&c->lock, SynchronizationEvent, TRUE);
    KeInitializeEvent(&c->evt, NotificationEvent, FALSE);
    KeInitializeDpc(&c->dpc, V3dDpc, c);
    c->log = (PWCHAR)ExAllocatePool2(POOL_FLAG_PAGED, LOGCCH * sizeof(WCHAR), 'd3vG');
    if (!c->log) return STATUS_INSUFFICIENT_RESOURCES;
    st = WdfDeviceCreateSymbolicLink(dev, &link);
    if (!NT_SUCCESS(st)) return st;
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qc, WdfIoQueueDispatchSequential);
    qc.EvtIoDeviceControl = EvtIoDeviceControl;
    return WdfIoQueueCreate(dev, &qc, WDF_NO_OBJECT_ATTRIBUTES, &q);
}

NTSTATUS EvtFilterAddReq(WDFDEVICE Device, WDFIORESREQLIST ReqList)
{
    WDFIORESLIST rl; IO_RESOURCE_DESCRIPTOR d; ULONG gs[2] = { EXTRA_GSIV_A, EXTRA_GSIV_B }, i; NTSTATUS st;
    UNREFERENCED_PARAMETER(Device);
    if (WdfIoResourceRequirementsListGetCount(ReqList) == 0) return STATUS_SUCCESS;
    rl = WdfIoResourceRequirementsListGetIoResList(ReqList, 0);
    for (i = 0; i < 2; i++) {
        RtlZeroMemory(&d, sizeof d);
        d.Option = 0; d.Type = CmResourceTypeInterrupt; d.ShareDisposition = CmResourceShareShared;
        d.Flags = CM_RESOURCE_INTERRUPT_LEVEL_SENSITIVE;
        d.u.Interrupt.MinimumVector = gs[i]; d.u.Interrupt.MaximumVector = gs[i];
        st = WdfIoResourceListAppendDescriptor(rl, &d);
        if (!NT_SUCCESS(st)) return st;
    }
    return STATUS_SUCCESS;
}

/* Prepare hardware only maps registers and remembers the interrupt descriptors. It does NOT touch the GPU. */
NTSTATUS EvtPrepareHardware(WDFDEVICE Device, WDFCMRESLIST Raw, WDFCMRESLIST Translated)
{
    PV3D_CTX c = GetCtx(Device); ULONG n = WdfCmResourceListGetCount(Translated), i;
    PHYSICAL_ADDRESS pa;
    UNREFERENCED_PARAMETER(Raw);
    c->nIrq = 0;
    for (i = 0; i < n; i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR d = WdfCmResourceListGetDescriptor(Translated, i);
        if (d->Type == CmResourceTypeInterrupt && c->nIrq < MAXIRQ) c->irqDesc[c->nIrq++] = *d;
    }
    pa.QuadPart = HUB_PA;  c->hub  = (PUCHAR)MmMapIoSpaceEx(pa, HUB_LEN,  PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = CORE_PA; c->core = (PUCHAR)MmMapIoSpaceEx(pa, CORE_LEN, PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = PM_PA;   c->pm   = (PUCHAR)MmMapIoSpaceEx(pa, PM_LEN,   PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = RASB_PA; c->rasb = (PUCHAR)MmMapIoSpaceEx(pa, RASB_LEN, PAGE_READWRITE | PAGE_NOCACHE);
    return STATUS_SUCCESS;
}

NTSTATUS EvtReleaseHardware(WDFDEVICE Device, WDFCMRESLIST Translated)
{
    PV3D_CTX c = GetCtx(Device);
    UNREFERENCED_PARAMETER(Translated);
    if (c->up) { RtlZeroMemory(c->log, LOGCCH * sizeof(WCHAR)); DoFini(c); }
    if (c->hub)  MmUnmapIoSpace(c->hub, HUB_LEN);
    if (c->core) MmUnmapIoSpace(c->core, CORE_LEN);
    if (c->pm)   MmUnmapIoSpace(c->pm, PM_LEN);
    if (c->rasb) MmUnmapIoSpace(c->rasb, RASB_LEN);
    c->hub = c->core = c->pm = c->rasb = NULL;
    return STATUS_SUCCESS;
}

static VOID IoctlLocked(PV3D_CTX c, WDFREQUEST Request, size_t OutLen, size_t InLen, ULONG Code);
VOID EvtIoDeviceControl(WDFQUEUE Queue, WDFREQUEST Request, size_t OutLen, size_t InLen, ULONG Code)
{
    PV3D_CTX c = GetCtx(WdfIoQueueGetDevice(Queue));
    KeWaitForSingleObject(&c->lock, Executive, KernelMode, FALSE, NULL);
    IoctlLocked(c, Request, OutLen, InLen, Code);
    KeSetEvent(&c->lock, IO_NO_INCREMENT, FALSE);
}
/* Process exit / handle close: free every BO created through this file object so a crashed client cannot leak pinned memory or GPU VA. */
VOID EvtFileCleanup(WDFFILEOBJECT FileObject)
{
    PV3D_CTX c = GetCtx(WdfFileObjectGetDevice(FileObject)); ULONG i, freed = 0, kept = 0;
    KeWaitForSingleObject(&c->lock, Executive, KernelMode, FALSE, NULL);
    for (i = 0; i < MAXBO; i++) {
        if (!c->bo[i].used || c->bo[i].fo != FileObject) continue;
        if (c->bo[i].uva && c->bo[i].owner != PsGetCurrentProcess()) { c->bo[i].fo = NULL; kept++; continue; }   /* mapped in another process: unsafe to free, leak instead of corrupting */
        if (NT_SUCCESS(BoFreeOne(c, i, TRUE))) freed++;
    }
    KeSetEvent(&c->lock, IO_NO_INCREMENT, FALSE);
    KdPrint(("v3d: file cleanup freed %lu BOs, %lu orphaned\n", freed, kept));
}
static VOID IoctlLocked(PV3D_CTX c, WDFREQUEST Request, size_t OutLen, size_t InLen, ULONG Code)
{
    NTSTATUS st = STATUS_INVALID_DEVICE_REQUEST;
    PVOID out = NULL; size_t got = 0, bytes = 0;
    UNREFERENCED_PARAMETER(InLen);
    if (HandleBin(c, Request, Code)) return;
    RtlZeroMemory(c->log, LOGCCH * sizeof(WCHAR));
    switch (Code) {
    case IOCTL_V3D_INIT:     st = DoInit(c); break;
    case IOCTL_V3D_SELFTEST: st = DoSelftest(c); break;
    case IOCTL_V3D_FAULT:    st = DoFault(c); break;
    case IOCTL_V3D_RESET:    st = DoReset(c); break;
    case IOCTL_V3D_FINI:     DoFini(c); st = STATUS_SUCCESS; break;
    case IOCTL_V3D_STATUS:
        Log(c, L"up=%d nIrq=%lu hub=%p; ", c->up, c->nIrq, c->hub);
        { ULONG i; for (i = 0; i < c->nIrq; i++) Log(c, L"irq%lu vec=%lu lvl=%lu aff=%llx flags=%x share=%d conn=%p; ", i, c->irqDesc[i].u.Interrupt.Vector, c->irqDesc[i].u.Interrupt.Level, (ULONG64)c->irqDesc[i].u.Interrupt.Affinity, c->irqDesc[i].Flags, c->irqDesc[i].ShareDisposition, c->irqObj[i]); }
        if (c->up) Log(c, L"hub sts=%08lx msk=%08lx core sts=%08lx msk=%08lx; ", RD(c->hub, HUB_INT_STS), RD(c->hub, 0x5c), RD(c->core, CTL_INT_STS), RD(c->core, 0x5c));
        st = STATUS_SUCCESS; break;
    }
    if (OutLen >= sizeof(WCHAR) && NT_SUCCESS(WdfRequestRetrieveOutputBuffer(Request, sizeof(WCHAR), &out, &got))) {
        size_t len = 0; RtlStringCchLengthW(c->log, LOGCCH, &len);
        bytes = (len + 1) * sizeof(WCHAR); if (bytes > got) { bytes = got & ~(size_t)1; }
        if (bytes >= sizeof(WCHAR)) { RtlCopyMemory(out, c->log, bytes); ((PWCHAR)out)[bytes / sizeof(WCHAR) - 1] = 0; }
    }
    /* status is conveyed in the text ("... OK/PASS/FAIL"); complete the request successfully so the text always arrives */
    WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, bytes);
    UNREFERENCED_PARAMETER(st);
}
