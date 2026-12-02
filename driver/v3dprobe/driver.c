/*
 * v3dprobe - phase 1B: bring-up probe for ACPI\BCM2850 (GPU0, VideoCore VI / V3D 4.2).
 *
 * Staged and controlled by DWORD "Stage" in the device's "Device Parameters" key (default 0):
 *   0 = log translated resources + READ-ONLY firmware queries (V3D clock state/rate) via RPIQ mailbox
 *   1 = stage 0 + if the V3D clock is off, set rate (default 500 MHz) and turn it on, re-query
 *   2 = stage 1 + map hub registers (MEM0) and read V3D_HUB_IDENT0..3 - only if clock is on, rate > 0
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
#define DOMAIN_V3D          1   /* raspberrypi-power.h RPI_POWER_DOMAIN_V3D */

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

#define V3D_HUB_IDENT0 0x08
#define V3D_HUB_IDENT1 0x0c
#define V3D_HUB_IDENT2 0x10
#define V3D_HUB_IDENT3 0x14

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD EvtDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE EvtPrepareHardware;

#define LOGCCH 2048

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
    WCHAR log[LOGCCH] = L"";
    ULONG n = WdfCmResourceListGetCount(Translated), i;
    ULONG stage = 0, state = 0, rate = 0, tmp = 0;
    PHYSICAL_ADDRESS hub = {0}; ULONG hubLen = 0;
    WDFKEY key = NULL; UNICODE_STRING name, val;
    FILE_OBJECT *fo;
    UNREFERENCED_PARAMETER(Raw);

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
            if ((state & 1) && rate > 0 && hub.QuadPart && hubLen >= 0x20) {
                PUCHAR va = (PUCHAR)MmMapIoSpaceEx(hub, hubLen, PAGE_READWRITE | PAGE_NOCACHE);
                if (va) {
                    ULONG i0 = READ_REGISTER_ULONG((PULONG)(va + V3D_HUB_IDENT0));
                    ULONG i1 = READ_REGISTER_ULONG((PULONG)(va + V3D_HUB_IDENT1));
                    ULONG i2 = READ_REGISTER_ULONG((PULONG)(va + V3D_HUB_IDENT2));
                    ULONG i3 = READ_REGISTER_ULONG((PULONG)(va + V3D_HUB_IDENT3));
                    Append(log, L"IDENT0=0x%08lx IDENT1=0x%08lx IDENT2=0x%08lx IDENT3=0x%08lx; ", i0, i1, i2, i3);
                    MmUnmapIoSpace(va, hubLen);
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
    return STATUS_SUCCESS;
}
