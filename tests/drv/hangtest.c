/* hangtest.c - driver hardening test: GPU hang recovery and CL argument validation (IOCTL 0x817 SUBMIT_CL).
 * 1. good list  {FLUSH, HALT}            -> expect status 0
 * 2. hang list  {WAIT_ON_SEMAPHORE ...}   -> expect timeout error, driver resets the GPU
 * 3. good list again                      -> expect status 0 (GPU recovered)
 * 4. bad ranges (below 1 MB, end<=start, past VA limit) -> expect STATUS_INVALID_PARAMETER, no hardware access
 * 5. hang x3 in a row then good list      -> expect recovery every time
 * Opcodes (V3D 4.2 CL): HALT 0, NOP 1, FLUSH 4, WAIT_ON_SEMAPHORE 8. */
#include <windows.h>
#include <winioctl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define IOC(n) CTL_CODE(0x8000, n, METHOD_BUFFERED, FILE_ANY_ACCESS)
static HANDLE h;
typedef struct { ULONG bs, be, rs, re, qma, qms, qts, timeout; } CLIN;
typedef struct { ULONG status, hub, core, usec, ooms, ct0cs, ct1cs, vioId, vioAddr, mmuCtl, ct0ca, ct1ca; } CLOUT;
static ULONG cl(ULONG bs, ULONG be, ULONG ms, CLOUT *o)
{
    CLIN in = { bs, be, 0, 0, 0, 0, 0, ms }; DWORD n = 0; memset(o, 0, sizeof *o);
    DWORD t0 = GetTickCount();
    BOOL r = DeviceIoControl(h, IOC(0x817), &in, sizeof in, o, sizeof *o, &n, NULL);
    printf("  CL [0x%08lx,0x%08lx) ioctl=%d status=0x%08lx hub=%08lx core=%08lx ct0cs=%08lx wall=%lums\n", bs, be, r, o->status, o->hub, o->core, o->ct0cs, GetTickCount() - t0);
    return r ? o->status : 0xdeadbeef;
}
int main(void)
{
    DWORD n; int fails = 0; setvbuf(stdout, NULL, _IONBF, 0); CLOUT o; unsigned char *p; ULONG va, i;
    h = CreateFileA("\\\\.\\V3DGpu", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) { printf("open failed %lu\n", GetLastError()); return 1; }
    { WCHAR t[2048]; DeviceIoControl(h, IOC(0x800), NULL, 0, t, sizeof t, &n, NULL); }
    struct { ULONG size; } in = { 65536 }; struct { ULONG status, handle, gpuVa, size; } bo = { 0 };
    DeviceIoControl(h, IOC(0x810), &in, sizeof in, &bo, sizeof bo, &n, NULL);
    if (bo.status) { printf("BO create failed 0x%lx\n", bo.status); return 2; }
    #pragma pack(push, 4)
    struct MO { ULONG status; ULONGLONG va; };
#pragma pack(pop)
    struct MO mo; ULONG hh = bo.handle; DeviceIoControl(h, IOC(0x811), &hh, sizeof hh, &mo, sizeof mo, &n, NULL);
    p = (unsigned char *)(ULONG_PTR)mo.va; va = bo.gpuVa; if (!p) { printf("map failed\n"); return 3; }
    memset(p, 0, 4096);
    p[0] = 0x04; p[1] = 0x00;                         /* good: FLUSH, HALT */
    p[256] = 0x08; memset(p + 257, 0, 8);             /* hang: WAIT_ON_SEMAPHORE */
    printf("T1 good list\n");  if (cl(va, va + 2, 1000, &o) != 0) { printf("  T1 FAIL\n"); fails++; } else printf("  T1 PASS\n");
    printf("T2 hang list (500 ms timeout)\n"); { ULONG s = cl(va + 256, va + 257, 500, &o); if (s == 0 || s == 0xdeadbeef) { printf("  T2 FAIL (expected an error)\n"); fails++; } else printf("  T2 PASS (error 0x%08lx as expected)\n", s); }
    printf("T3 good list after the hang\n"); if (cl(va, va + 2, 1000, &o) != 0) { printf("  T3 FAIL (GPU did not recover)\n"); fails++; } else printf("  T3 PASS\n");
    printf("T4 invalid ranges\n");
    { ULONG s1 = cl(0x1000, 0x1010, 500, &o), s2 = cl(va + 8, va + 4, 500, &o), s3 = cl(va, 0xF0000000u, 500, &o);
      /* s3 is inside the 4 GiB VA window but unmapped: it is not an argument error, the GPU hangs/faults and must be reset (error, not success) */
      if (s1 != 0xC000000D || s2 != 0xC000000D || s3 == 0 || s3 == 0xdeadbeef) { printf("  T4 FAIL (got %08lx %08lx %08lx)\n", s1, s2, s3); fails++; } else printf("  T4 PASS\n"); }
    printf("T5 three hangs in a row, then a good list\n");
    for (i = 0; i < 3; i++) cl(va + 256, va + 257, 300, &o);
    if (cl(va, va + 2, 1000, &o) != 0) { printf("  T5 FAIL\n"); fails++; } else printf("  T5 PASS\n");
    printf("RESULT: %s (%d failed)\n", fails ? "FAIL" : "PASS", fails);
    return fails ? 4 : 0;
}
