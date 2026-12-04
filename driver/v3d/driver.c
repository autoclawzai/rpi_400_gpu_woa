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
#define IOCTL_V3D_FAULT    CTL_CODE(V3D_DEV, 0x805, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_V3D_TRYIRQ   CTL_CODE(V3D_DEV, 0x806, METHOD_BUFFERED, FILE_ANY_ACCESS)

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

typedef struct _V3D_CTX {
    WDFDEVICE Device;
    PUCHAR hub, core, pm, rasb;
    CM_PARTIAL_RESOURCE_DESCRIPTOR irqDesc[2];
    ULONG nIrq;
    PKINTERRUPT irqObj[3];
    KDPC dpc;
    KEVENT evt;
    volatile LONG hubSts, coreSts, isrCount, isrEntry[3];
    volatile LONG irqLive;
    BOOLEAN up;
    PULONG pt; ULONG ptBytes; PVOID scratch; PVOID data;
    PWCHAR log;
} V3D_CTX, *PV3D_CTX;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(V3D_CTX, GetCtx)

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD EvtDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE EvtPrepareHardware;
EVT_WDF_DEVICE_RELEASE_HARDWARE EvtReleaseHardware;
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL EvtIoDeviceControl;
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
    InterlockedIncrement(&c->isrEntry[(Interrupt == c->irqObj[2]) ? 2 : (Interrupt == c->irqObj[1]) ? 1 : 0]);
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
    RtlZeroMemory(c->pt, c->ptBytes); RtlZeroMemory(c->scratch, PAGE_SIZE); RtlFillMemory(c->data, DATA_BYTES, 0xA5);
    dpa = MmGetPhysicalAddress(c->data).QuadPart;
    for (i = 0; i < DATA_BYTES / PAGE_SIZE; i++) c->pt[(GPU_VA_DATA / PAGE_SIZE) + i] = PTE_WRITEABLE | PTE_VALID | (ULONG)((dpa >> 12) + i);
    KeMemoryBarrier();
    Log(c, L"pt=%luKB@0x%llx data@0x%llx; ", c->ptBytes / 1024, MmGetPhysicalAddress(c->pt).QuadPart, dpa);
    return TRUE;
}

static VOID FreeMemory(PV3D_CTX c)
{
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

static VOID DoFini(PV3D_CTX c)
{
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
    Log(c, L"isrEntry=%ld/%ld; post: hub sts=%08lx msk=%08lx core sts=%08lx msk=%08lx; ", c->isrEntry[0], c->isrEntry[1], RD(c->hub, HUB_INT_STS), RD(c->hub, 0x5c), RD(c->core, CTL_INT_STS), RD(c->core, 0x5c));
    if (w != STATUS_SUCCESS || bad || !(c->hubSts & HUB_INT_TFUC)) { Log(c, L"SELFTEST FAIL; "); return STATUS_UNSUCCESSFUL; }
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
    WR(c->hub, TFU_CS, TFU_CS_TFURST);
    Log(c, L"TFURST sent; cs=%08lx; ", RD(c->hub, TFU_CS));
    return (c->hubSts & (HUB_INT_MMU_PTI | HUB_INT_MMU_WRV | HUB_INT_MMU_CAP)) ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
}


/* Scan helper: connect a temporary handler to an arbitrary GSIV (translated by the HAL), run a TFU job, report. */
static NTSTATUS DoTryIrq(PV3D_CTX c, ULONG gsiv)
{
    ULONG vec, irql = 0; KAFFINITY aff = 0; IO_CONNECT_INTERRUPT_PARAMETERS p; NTSTATUS st; LARGE_INTEGER to; NTSTATUS w;
    PULONG src; ULONG x;
    if (!c->up) { Log(c, L"not up; "); return STATUS_DEVICE_NOT_READY; }
    vec = HalGetInterruptVector(InterruptBus, 0, gsiv, gsiv, (PKIRQL)&irql, &aff);
    Log(c, L"gsiv=%lu -> vec=%lu irql=%lu aff=%llx; ", gsiv, vec, irql, (ULONG64)aff);
    if (!vec) return STATUS_NOT_FOUND;
    RtlZeroMemory(&p, sizeof p);
    p.Version = CONNECT_FULLY_SPECIFIED;
    p.FullySpecified.PhysicalDeviceObject = WdfDeviceWdmGetPhysicalDevice(c->Device);
    p.FullySpecified.InterruptObject = &c->irqObj[2];
    p.FullySpecified.ServiceRoutine = V3dIsr;
    p.FullySpecified.ServiceContext = c;
    p.FullySpecified.SynchronizeIrql = (KIRQL)irql;
    p.FullySpecified.ShareVector = TRUE;
    p.FullySpecified.Vector = vec;
    p.FullySpecified.Irql = (KIRQL)irql;
    p.FullySpecified.InterruptMode = LevelSensitive;
    p.FullySpecified.ProcessorEnableMask = aff;
    st = IoConnectInterruptEx(&p);
    if (!NT_SUCCESS(st)) { Log(c, L"connect failed 0x%08lx; ", st); c->irqObj[2] = NULL; return st; }
    src = (PULONG)c->data; for (x = 0; x < 64; x++) src[x] = 0x3f800000UL + x;
    RtlFillMemory((PUCHAR)c->data + (TFU_DST_VA - GPU_VA_DATA), 256, 0xA5); KeMemoryBarrier();
    c->hubSts = 0; c->coreSts = 0; c->isrEntry[2] = 0; KeClearEvent(&c->evt);
    WR(c->hub, HUB_INT_CLR, 0xffffffff);
    TfuSubmit(c, (ULONG)TFU_SRC_VA, (ULONG)TFU_DST_VA, TRUE);
    to.QuadPart = -500000LL;
    w = KeWaitForSingleObject(&c->evt, Executive, KernelMode, FALSE, &to);
    Log(c, L"entries=%ld wait=%s hubSts=%lx; ", c->isrEntry[2], (w == STATUS_SUCCESS) ? L"INTERRUPT" : L"timeout", c->hubSts);
    p.Version = CONNECT_FULLY_SPECIFIED;
    {
        IO_DISCONNECT_INTERRUPT_PARAMETERS d; RtlZeroMemory(&d, sizeof d);
        d.Version = CONNECT_FULLY_SPECIFIED; d.ConnectionContext.InterruptObject = c->irqObj[2];
        c->irqLive = 0; IoDisconnectInterruptEx(&d); c->irqObj[2] = NULL; KeFlushQueuedDpcs();
    }
    WR(c->hub, HUB_INT_CLR, 0xffffffff);
    IrqProgram(c);
    return STATUS_SUCCESS;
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
    { DECLARE_CONST_UNICODE_STRING(sddl, L"D:P(A;;GA;;;SY)(A;;GA;;;BA)"); WdfDeviceInitAssignSDDLString(DeviceInit, &sddl); }
    { DECLARE_CONST_UNICODE_STRING(nm, L"\\Device\\V3DGpu"); st = WdfDeviceInitAssignName(DeviceInit, &nm); if (!NT_SUCCESS(st)) return st; }
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, V3D_CTX);
    st = WdfDeviceCreate(&DeviceInit, &attr, &dev);
    if (!NT_SUCCESS(st)) return st;
    c = GetCtx(dev);
    c->Device = dev;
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

/* Prepare hardware only maps registers and remembers the interrupt descriptors. It does NOT touch the GPU. */
NTSTATUS EvtPrepareHardware(WDFDEVICE Device, WDFCMRESLIST Raw, WDFCMRESLIST Translated)
{
    PV3D_CTX c = GetCtx(Device); ULONG n = WdfCmResourceListGetCount(Translated), i;
    PHYSICAL_ADDRESS pa;
    UNREFERENCED_PARAMETER(Raw);
    c->nIrq = 0;
    for (i = 0; i < n; i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR d = WdfCmResourceListGetDescriptor(Translated, i);
        if (d->Type == CmResourceTypeInterrupt && c->nIrq < 2) c->irqDesc[c->nIrq++] = *d;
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

VOID EvtIoDeviceControl(WDFQUEUE Queue, WDFREQUEST Request, size_t OutLen, size_t InLen, ULONG Code)
{
    PV3D_CTX c = GetCtx(WdfIoQueueGetDevice(Queue)); NTSTATUS st = STATUS_INVALID_DEVICE_REQUEST;
    PVOID out = NULL; size_t got = 0, bytes = 0;
    UNREFERENCED_PARAMETER(InLen);
    RtlZeroMemory(c->log, LOGCCH * sizeof(WCHAR));
    switch (Code) {
    case IOCTL_V3D_INIT:     st = DoInit(c); break;
    case IOCTL_V3D_SELFTEST: st = DoSelftest(c); break;
    case IOCTL_V3D_FAULT:    st = DoFault(c); break;
    case IOCTL_V3D_RESET:    st = DoReset(c); break;
    case IOCTL_V3D_TRYIRQ: {
        PULONG in = NULL; size_t il = 0;
        if (NT_SUCCESS(WdfRequestRetrieveInputBuffer(Request, sizeof(ULONG), (PVOID *)&in, &il))) st = DoTryIrq(c, *in);
        break; }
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
