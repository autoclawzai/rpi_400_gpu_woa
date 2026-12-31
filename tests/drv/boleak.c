/* boleak.c - driver 2.5 test: allocates BOs and exits WITHOUT freeing them. With EvtFileCleanup the driver frees them when the handle closes.
 * Usage: boleak.exe [count] [mb]   (defaults 10 x 64 MB = 640 MB of the 768 MB cap). Run it several times: every run must get all its BOs. */
#include <windows.h>
#include <winioctl.h>
#include <stdio.h>
#include <stdlib.h>
#define IOC(n) CTL_CODE(0x8000, n, METHOD_BUFFERED, FILE_ANY_ACCESS)
int main(int argc, char **argv)
{
    int count = argc > 1 ? atoi(argv[1]) : 10, mb = argc > 2 ? atoi(argv[2]) : 64, i, ok = 0; DWORD n;
    HANDLE h = CreateFileA("\\\\.\\V3DGpu", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) { printf("open failed %lu\n", GetLastError()); return 1; }
    { WCHAR t[2048]; DeviceIoControl(h, IOC(0x800), NULL, 0, t, sizeof t, &n, NULL); }
    for (i = 0; i < count; i++) {
        struct { ULONG size; } in = { (ULONG)mb * 1024 * 1024 }; struct { ULONG status, handle, gpuVa, size; } out = { 0 };
        BOOL r = DeviceIoControl(h, IOC(0x810), &in, sizeof in, &out, sizeof out, &n, NULL);
        printf("bo %d: ioctl=%d status=0x%08lx handle=%lu gpuVa=0x%08lx\n", i, r, out.status, out.handle, out.gpuVa);
        if (r && out.status == 0) { ok++; if (i == 0) { struct { ULONG status; ULONG64 va; } mo; ULONG hh = out.handle; DeviceIoControl(h, IOC(0x811), &hh, sizeof hh, &mo, sizeof mo, &n, NULL); printf("  mapped: status=0x%lx\n", mo.status); } }
    }
    printf("RESULT: %s allocated %d/%d (exiting without free)\n", ok == count ? "PASS" : "FAIL", ok, count);
    return ok == count ? 0 : 2;
}
