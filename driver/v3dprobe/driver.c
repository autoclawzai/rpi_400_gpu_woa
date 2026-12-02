/*
 * v3dprobe - phase 1A: bind ACPI\BCM2850 (GPU0) and ONLY log the resources Windows gives us.
 * No register access, no mapping: nothing here can hang the GPU.
 * Result goes to the device's hardware key (registry) value "ResLog" (REG_SZ) and DbgPrint.
 */
#include <ntddk.h>
#include <wdf.h>
#include <ntstrsafe.h>
#include <stdarg.h>

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD EvtDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE EvtPrepareHardware;

static VOID Append(PWCHAR buf, size_t cch, PCWSTR fmt, ...)
{
    size_t used = 0; va_list ap;
    RtlStringCchLengthW(buf, cch, &used);
    va_start(ap, fmt);
    RtlStringCchVPrintfW(buf + used, cch - used, fmt, ap);
    va_end(ap);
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
    WCHAR log[1024] = L"";
    ULONG n = WdfCmResourceListGetCount(Translated), i;
    WDFKEY key; UNICODE_STRING name, val;
    UNREFERENCED_PARAMETER(Raw);

    for (i = 0; i < n; i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR d = WdfCmResourceListGetDescriptor(Translated, i);
        switch (d->Type) {
        case CmResourceTypeMemory:
            Append(log, 1024, L"MEM%lu 0x%llx len 0x%lx; ", i, d->u.Memory.Start.QuadPart, d->u.Memory.Length);
            break;
        case CmResourceTypeInterrupt:
            Append(log, 1024, L"IRQ%lu vec %lu lvl %lu; ", i, d->u.Interrupt.Vector, d->u.Interrupt.Level);
            break;
        default:
            Append(log, 1024, L"TYPE%lu %u; ", i, d->Type);
        }
    }
    KdPrint(("v3dprobe: %ws\n", log));

    if (NT_SUCCESS(WdfDeviceOpenRegistryKey(Device, PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        RtlInitUnicodeString(&name, L"ResLog");
        RtlInitUnicodeString(&val, log);
        WdfRegistryAssignUnicodeString(key, &name, &val);
        WdfRegistryClose(key);
    }
    return STATUS_SUCCESS;
}
