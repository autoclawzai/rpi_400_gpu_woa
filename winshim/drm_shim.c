/*
 * drm_shim.c - lets Mesa v3dv run on Windows by translating the Linux DRM v3d uAPI onto the v3d.sys IOCTL interface
 * (\\.\V3DGpu, see driver/v3d/driver.c). Compiled into the Vulkan ICD (copied into src/broadcom/vulkan by winpatch.py).
 *
 * Model: one global GPU address space (BO create returns the GPU VA), all jobs complete synchronously inside the submit
 * IOCTL (polled), so DRM syncobjs are emulated in user mode: a point counter that is set when the job has finished.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <io.h>
#include <fcntl.h>
#include <winioctl.h>
#include "drm-uapi/drm.h"
#include "drm-uapi/v3d_drm.h"
#include "xf86drm.h"
#include "xf86drmMode.h"
#include "sys/mman.h"
#include "sys/ioctl.h"
#include "poll.h"

static void shim_log(const char *fmt, ...);
#define KCODE(fn) CTL_CODE(0x8000, (fn), METHOD_BUFFERED, FILE_ANY_ACCESS)
#define K_BO_CREATE KCODE(0x810)
#define K_BO_MAP    KCODE(0x811)
#define K_BO_FREE   KCODE(0x812)
#define K_TFU_RAW   KCODE(0x816)
#define K_CSD       KCODE(0x814)
#define K_READREG   KCODE(0x815)
#define K_CL        KCODE(0x817)
#define K_BO_SYNC   KCODE(0x818)
#define K_INIT      KCODE(0x800)
#define K_STATUS    KCODE(0x804)

#define MAXBO 257
static struct { uint32_t va, size; } g_bo[MAXBO];
static void *g_bomap[MAXBO];
#define MAXSY 1024
static volatile uint64_t g_sy[MAXSY];
static volatile LONG g_syused[MAXSY];
static struct { DWORD tid; char op; uint32_t h; LONG seq; uint64_t val; } g_ring[1024];
static volatile LONG g_ringi;
#define RING(o, hh, sq, vv) do { LONG ri_ = InterlockedIncrement(&g_ringi) & 1023; g_ring[ri_].tid = GetCurrentThreadId(); g_ring[ri_].op = (o); g_ring[ri_].h = (hh); g_ring[ri_].seq = (sq); g_ring[ri_].val = (vv); } while (0)
static volatile LONG g_syseq[MAXSY];     /* bumped on every signal */
static volatile LONG g_sycons[MAXSY];    /* seq+1 at the moment a submit consumed (waited on) the syncobj; 0 = none */
static volatile LONG g_inited;

/* The v3d control device reports GetFileType()==FILE_TYPE_UNKNOWN, which UCRT's _open_osfhandle rejects (EINVAL).
 * So hand out a real CRT fd (opened on NUL) and remember which device HANDLE belongs to it. */
#define MAXDEV 32
static struct { int fd; HANDLE h; } g_dev[MAXDEV];
static CRITICAL_SECTION g_devcs; static volatile LONG g_devcs_init;
static void devcs(void) { if (InterlockedCompareExchange(&g_devcs_init, 1, 0) == 0) InitializeCriticalSection(&g_devcs); }
int v3d_shim_open(const char *path, int flags, ...)
{
    HANDLE h; int fd, i; (void)flags;
    if (!path) { errno = EINVAL; return -1; }
    h = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD e = GetLastError(); shim_log("v3d_shim_open(%s) CreateFile error %lu\n", path, e);
        errno = (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) ? ENOENT : (e == ERROR_ACCESS_DENIED ? EACCES : EIO); return -1;
    }
    fd = _open("NUL", _O_RDWR | _O_BINARY);
    if (fd < 0) { CloseHandle(h); errno = EMFILE; return -1; }
    devcs(); EnterCriticalSection(&g_devcs);
    for (i = 0; i < MAXDEV; i++) if (!g_dev[i].h) { g_dev[i].fd = fd; g_dev[i].h = h; break; }
    LeaveCriticalSection(&g_devcs);
    if (i == MAXDEV) { _close(fd); CloseHandle(h); errno = EMFILE; return -1; }
    shim_log("v3d_shim_open ok fd=%d handle=%p\n", fd, h);
    return fd;
}

static HANDLE dev(int fd)
{
    int i; HANDLE h = NULL;
    devcs(); EnterCriticalSection(&g_devcs);
    for (i = 0; i < MAXDEV; i++) if (g_dev[i].h && g_dev[i].fd == fd) { h = g_dev[i].h; break; }
    LeaveCriticalSection(&g_devcs);
    return h ? h : (HANDLE)_get_osfhandle(fd);
}
static int kio(int fd, DWORD code, void *in, DWORD il, void *out, DWORD ol)
{
    DWORD r = 0; HANDLE h = dev(fd);
    if (h == INVALID_HANDLE_VALUE || !DeviceIoControl(h, code, in, il, out, ol, &r, NULL)) { shim_log("DeviceIoControl 0x%lx failed gle=%lu h=%p\n", code, GetLastError(), h); errno = EIO; return -1; }
    return 0;
}
static void ensure_init(int fd)
{
    if (InterlockedCompareExchange(&g_inited, 1, 0) == 0) {
        WCHAR buf[4096]; DWORD r = 0;
        /* idempotent: INIT is a no-op when the GPU is already up; text log output is ignored */
        DeviceIoControl(dev(fd), K_INIT, NULL, 0, buf, sizeof buf, &r, NULL);
    }
}
static int rd(int fd, uint32_t space, uint32_t off, uint32_t *val)
{
    uint32_t in[2] = { space, off }, out[2] = { 0, 0 };
    if (kio(fd, K_READREG, in, sizeof in, out, sizeof out) || out[0]) { errno = EIO; return -1; }
    *val = out[1]; return 0;
}

/* ---------- syncobj emulation ---------- */
static uint32_t sy_new(int signaled)
{
    uint32_t i;
    for (i = 1; i < MAXSY; i++) if (InterlockedCompareExchange(&g_syused[i], 1, 0) == 0) { g_sy[i] = signaled ? 1 : 0; return i; }
    return 0;
}
static void sy_signal(uint32_t h, uint64_t pt) { if (h && h < MAXSY) { InterlockedIncrement(&g_syseq[h]); RING('S', h, g_syseq[h], pt); if (pt > g_sy[h] || pt == 0) g_sy[h] = pt ? pt : (g_sy[h] ? g_sy[h] : 1); } }
static int64_t now_ns(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec; }
static int sy_wait(const uint32_t *h, const uint64_t *pts, uint32_t n, int64_t abs_timeout_ns, unsigned flags, uint32_t *first)
{
    for (;;) {
        uint32_t i, ok = 0; int any = -1;
        for (i = 0; i < n; i++) {
            uint64_t need = pts ? (pts[i] ? pts[i] : 1) : 1;
            if (h[i] && h[i] < MAXSY && g_sy[h[i]] >= need) { ok++; if (any < 0) any = (int)i; }
        }
        if ((flags & DRM_SYNCOBJ_WAIT_FLAGS_WAIT_ALL) ? ok == n : ok > 0) { if (first) *first = any < 0 ? 0 : (uint32_t)any; return 0; }
        if (now_ns() >= abs_timeout_ns) { { int q; LONG e = g_ringi; shim_log("sy_wait ring (oldest first):\n"); for (q = 1; q <= 100; q++) { LONG ii = (e - 100 + q) & 1023; if (g_ring[ii].op) shim_log("   tid=%lu %c h=%u seq=%ld val=%llu\n", g_ring[ii].tid, g_ring[ii].op, g_ring[ii].h, g_ring[ii].seq, (unsigned long long)g_ring[ii].val); } }
            shim_log("sy_wait TIMEOUT n=%u flags=0x%x h0=%u val0=%llu need0=%llu\n", n, flags, n ? h[0] : 0, n && h[0] < MAXSY ? (unsigned long long)g_sy[h[0]] : 0ULL, pts ? (unsigned long long)pts[0] : 1ULL); errno = ETIME; return -1; }
        Sleep(1);
    }
}

/* ---------- multisync extension: wait in_syncs, signal out_syncs ---------- */
static void ms_pre(uint64_t ext_ptr)
{
    while (ext_ptr) {
        struct drm_v3d_extension *e = (struct drm_v3d_extension *)(uintptr_t)ext_ptr;
        if (e->id == DRM_V3D_EXT_ID_MULTI_SYNC) {
            struct drm_v3d_multi_sync *m = (struct drm_v3d_multi_sync *)e; uint32_t i;
            struct drm_v3d_sem *in = (struct drm_v3d_sem *)(uintptr_t)m->in_syncs;
            for (i = 0; i < m->in_sync_count; i++) { uint32_t h = in[i].handle; uint64_t pt = in[i].point; if (sy_wait(&h, &pt, 1, now_ns() + 20000000LL, 0, NULL) == 0 && h && h < MAXSY) { g_sycons[h] = g_syseq[h] + 1; RING('C', h, g_syseq[h], 0); } }
        }
        ext_ptr = e->next;
    }
}
static void ms_post(uint64_t ext_ptr, uint32_t out_sync)
{
    sy_signal(out_sync, 1);
    while (ext_ptr) {
        struct drm_v3d_extension *e = (struct drm_v3d_extension *)(uintptr_t)ext_ptr;
        if (e->id == DRM_V3D_EXT_ID_MULTI_SYNC) {
            struct drm_v3d_multi_sync *m = (struct drm_v3d_multi_sync *)e; uint32_t i;
            struct drm_v3d_sem *out = (struct drm_v3d_sem *)(uintptr_t)m->out_syncs;
            for (i = 0; i < m->out_sync_count; i++) sy_signal(out[i].handle, out[i].point ? out[i].point : 1);
        }
        ext_ptr = e->next;
    }
}


/* ---------- CPU queue emulation (DRM_IOCTL_V3D_SUBMIT_CPU): timestamp queries, indirect CSD ---------- */
/* V3D is not cache coherent; BOs are cached CPU memory -> bracket every job with explicit cache maintenance (dir 0 clean, 1 invalidate, 2 both) */
static void bo_sync_list(int fd, const uint32_t *hl, uint32_t n, uint32_t dir)
{
    uint32_t k, j; static int off = -1;
    if (off < 0) off = getenv("V3D_NOSYNC") ? 1 : 0;
    if (off || !hl) return;
    for (k = 0; k < n && k < 64; k++) {
        uint32_t in[2], out = 0;
        if (!hl[k] || hl[k] >= MAXBO || !g_bo[hl[k]].va) continue;
        for (j = 0; j < k; j++) if (hl[j] == hl[k]) break;
        if (j < k) continue;
        in[0] = hl[k]; in[1] = dir;
        kio(fd, K_BO_SYNC, in, sizeof in, &out, sizeof out);
    }
}
static uint8_t *bo_ptr(int fd, uint32_t h)
{
    uint32_t in = h; uint64_t out[2] = { 0 };
    if (h == 0 || h >= MAXBO || !g_bo[h].va) return NULL;
    if (g_bomap[h]) return (uint8_t *)g_bomap[h];
    if (kio(fd, K_BO_MAP, &in, sizeof in, out, sizeof out)) return NULL;
    {
        unsigned char *b = (unsigned char *)out; uint32_t st = *(uint32_t *)b; uint64_t va = *(uint64_t *)(b + 4);
        if (st || !va) return NULL;
        g_bomap[h] = (void *)(uintptr_t)va;
    }
    return (uint8_t *)g_bomap[h];
}
static int sy_is_signaled(uint32_t h) { return h && h < MAXSY && g_sy[h] >= 1; }

static int submit_cpu(int fd, struct drm_v3d_submit_cpu *a)
{
    uint32_t *bh = (uint32_t *)(uintptr_t)a->bo_handles;
    uint64_t p = a->extensions; int rc = 0;
    ms_pre(a->extensions);
    while (p && !rc) {
        struct drm_v3d_extension *e = (struct drm_v3d_extension *)(uintptr_t)p;
        switch (e->id) {
        case DRM_V3D_EXT_ID_MULTI_SYNC: break;
        case DRM_V3D_EXT_ID_CPU_TIMESTAMP_QUERY: {
            struct drm_v3d_timestamp_query *t = (struct drm_v3d_timestamp_query *)e;
            uint8_t *bo = a->bo_handle_count >= 1 ? bo_ptr(fd, bh[0]) : NULL;
            uint32_t *off = (uint32_t *)(uintptr_t)t->offsets, *sy = (uint32_t *)(uintptr_t)t->syncs, i;
            uint64_t ts = (uint64_t)now_ns();
            if (!bo) { errno = EINVAL; rc = -1; break; }
            for (i = 0; i < t->count; i++) { *(uint64_t *)(bo + off[i]) = ts; sy_signal(sy[i], 1); }
            shim_log("CPU timestamp_query count=%u ts=%llu\n", t->count, (unsigned long long)ts);
            break; }
        case DRM_V3D_EXT_ID_CPU_RESET_TIMESTAMP_QUERY: {
            struct drm_v3d_reset_timestamp_query *t = (struct drm_v3d_reset_timestamp_query *)e;
            uint8_t *bo = a->bo_handle_count >= 1 ? bo_ptr(fd, bh[0]) : NULL;
            uint32_t *sy = (uint32_t *)(uintptr_t)t->syncs, i;
            if (!bo) { errno = EINVAL; rc = -1; break; }
            memset(bo + t->offset, 0, (size_t)t->count * 8);
            for (i = 0; i < t->count; i++) if (sy[i] && sy[i] < MAXSY) g_sy[sy[i]] = 0;
            shim_log("CPU reset_timestamp_query offset=%u count=%u\n", t->offset, t->count);
            break; }
        case DRM_V3D_EXT_ID_CPU_COPY_TIMESTAMP_QUERY: {
            struct drm_v3d_copy_timestamp_query *c = (struct drm_v3d_copy_timestamp_query *)e;
            uint8_t *dst = a->bo_handle_count >= 2 ? bo_ptr(fd, bh[0]) : NULL, *ts = a->bo_handle_count >= 2 ? bo_ptr(fd, bh[1]) : NULL;
            uint32_t *off = (uint32_t *)(uintptr_t)c->offsets, *sy = (uint32_t *)(uintptr_t)c->syncs, i;
            if (!dst || !ts) { errno = EINVAL; rc = -1; break; }
            dst += c->offset;
            for (i = 0; i < c->count; i++) {
                int avail = sy_is_signaled(sy[i]); uint64_t v = *(uint64_t *)(ts + off[i]);
                uint8_t *d = dst + (size_t)i * c->stride;
                if (avail || c->do_partial) { if (c->do_64bit) *(uint64_t *)d = v; else *(uint32_t *)d = (uint32_t)v; }
                if (c->availability_bit) { if (c->do_64bit) *(uint64_t *)(d + 8) = (uint64_t)avail; else *(uint32_t *)(d + 4) = (uint32_t)avail; }
            }
            shim_log("CPU copy_timestamp_query count=%u stride=%u 64=%u\n", c->count, c->stride, c->do_64bit);
            break; }
        case DRM_V3D_EXT_ID_CPU_INDIRECT_CSD: {
            struct drm_v3d_indirect_csd *c = (struct drm_v3d_indirect_csd *)e;
            uint8_t *wgb = a->bo_handle_count >= 1 ? bo_ptr(fd, bh[0]) : NULL, *ind = bo_ptr(fd, c->indirect);
            uint32_t w[3], in[8], out[5] = { 0 }, i, nb; uint64_t total;
            if (!wgb) { errno = EINVAL; rc = -1; break; }
            memcpy(w, wgb + c->offset, sizeof w);
            if (ind) for (i = 0; i < 3; i++) if (c->wg_uniform_offsets[i] != 0xffffffffu) ((uint32_t *)ind)[c->wg_uniform_offsets[i]] = w[i];
            shim_log("CPU indirect_csd wg=%u,%u,%u wg_size=%u\n", w[0], w[1], w[2], c->wg_size);
            if (!w[0] || !w[1] || !w[2]) break;                 /* empty dispatch */
            for (i = 0; i < 7; i++) in[i] = c->submit.cfg[i];
            for (i = 0; i < 3; i++) in[i] = (in[i] & 0xffffu) | (w[i] << 16);
            total = (uint64_t)c->wg_size * w[0] * w[1] * w[2];
            nb = (uint32_t)((total + 15) / 16);
            in[4] = nb - 1;
            in[7] = 2000;
            bo_sync_list(fd, bh, a->bo_handle_count, 0);
            if (kio(fd, K_CSD, in, sizeof in, out, sizeof out)) { rc = -1; break; }
            bo_sync_list(fd, bh, a->bo_handle_count, 2);
            shim_log("CPU indirect_csd status=%u usec=%u\n", out[0], out[4]);
            if (out[0]) { errno = EIO; rc = -1; }
            break; }
        default:
            shim_log("SUBMIT_CPU: unsupported extension id=%u\n", e->id);
            errno = ENOSYS; rc = -1; break;
        }
        p = e->next;
    }
    if (!rc) ms_post(a->extensions, 0);
    return rc;
}

static int sf_new(void);
/* ---------- ioctl ---------- */
static int drmIoctl_impl(int fd, unsigned long req, void *arg);
int drmIoctl(int fd, unsigned long req, void *arg)
{
    int r = drmIoctl_impl(fd, req, arg);
    if (r) shim_log("ioctl fd=%d req=0x%lx failed errno=%d\n", fd, req, errno);
    return r;
}
static int drmIoctl_impl(int fd, unsigned long req, void *arg)
{
    ensure_init(fd);
    if (req == DRM_IOCTL_V3D_GET_PARAM) {
        struct drm_v3d_get_param *p = arg; uint32_t v = 0;
        switch (p->param) {
        case DRM_V3D_PARAM_V3D_UIFCFG:     if (rd(fd, 0, 0x04, &v)) return -1; break;
        case DRM_V3D_PARAM_V3D_HUB_IDENT1: if (rd(fd, 0, 0x0c, &v)) return -1; break;
        case DRM_V3D_PARAM_V3D_HUB_IDENT2: if (rd(fd, 0, 0x10, &v)) return -1; break;
        case DRM_V3D_PARAM_V3D_HUB_IDENT3: if (rd(fd, 0, 0x14, &v)) return -1; break;
        case DRM_V3D_PARAM_V3D_CORE0_IDENT0: if (rd(fd, 1, 0x00, &v)) return -1; break;
        case DRM_V3D_PARAM_V3D_CORE0_IDENT1: if (rd(fd, 1, 0x04, &v)) return -1; break;
        case DRM_V3D_PARAM_V3D_CORE0_IDENT2: if (rd(fd, 1, 0x08, &v)) return -1; break;
        case DRM_V3D_PARAM_SUPPORTS_TFU: case DRM_V3D_PARAM_SUPPORTS_CSD: case DRM_V3D_PARAM_SUPPORTS_CACHE_FLUSH:
        case DRM_V3D_PARAM_SUPPORTS_MULTISYNC_EXT: case DRM_V3D_PARAM_SUPPORTS_CPU_QUEUE: v = 1; break;
        default: v = 0; break;                       /* perfmon, cpu queue, reset counters: not supported */
        }
        shim_log("GET_PARAM %u = 0x%x\n", (unsigned)p->param, v);
        p->value = v; return 0;
    }
    if (req == DRM_IOCTL_V3D_CREATE_BO) {
        struct drm_v3d_create_bo *p = arg; uint32_t in = p->size, out[4] = { 0 };
        if (kio(fd, K_BO_CREATE, &in, sizeof in, out, sizeof out)) return -1;
        if (out[0] || out[1] >= MAXBO) { errno = ENOMEM; return -1; }
        p->handle = out[1]; p->offset = out[2]; g_bo[out[1]].va = out[2]; g_bo[out[1]].size = out[3];
        return 0;
    }
    if (req == DRM_IOCTL_V3D_GET_BO_OFFSET) {
        struct drm_v3d_get_bo_offset *p = arg;
        if (p->handle == 0 || p->handle >= MAXBO || !g_bo[p->handle].va) { errno = ENOENT; return -1; }
        p->offset = g_bo[p->handle].va; return 0;
    }
    if (req == DRM_IOCTL_V3D_MMAP_BO) {
        struct drm_v3d_mmap_bo *p = arg;
        if (p->handle == 0 || p->handle >= MAXBO || !g_bo[p->handle].va) { errno = ENOENT; return -1; }
        p->offset = (uint64_t)p->handle * 4096; return 0;
    }
    if (req == DRM_IOCTL_V3D_WAIT_BO) return 0;       /* all jobs are synchronous */
    if (req == DRM_IOCTL_GEM_CLOSE) {
        struct drm_gem_close *p = arg; uint32_t in = p->handle, out = 0;
        if (in == 0 || in >= MAXBO) { errno = EINVAL; return -1; }
        kio(fd, K_BO_FREE, &in, sizeof in, &out, sizeof out);
        g_bo[in].va = 0; g_bo[in].size = 0; g_bomap[in] = NULL; return 0;
    }
    if (req == DRM_IOCTL_V3D_SUBMIT_CSD) {
        struct drm_v3d_submit_csd *a = arg; uint32_t in[8], out[5] = { 0 }; int i;
        ms_pre(a->extensions);
        for (i = 0; i < 7; i++) in[i] = a->cfg[i];
        in[7] = 2000;
        bo_sync_list(fd, (const uint32_t *)(uintptr_t)a->bo_handles, a->bo_handle_count, 0);
        if (kio(fd, K_CSD, in, sizeof in, out, sizeof out)) return -1;
        bo_sync_list(fd, (const uint32_t *)(uintptr_t)a->bo_handles, a->bo_handle_count, 2);
        shim_log("SUBMIT_CSD status=%u csd=%u/%u coreSts=0x%x usec=%u\n", out[0], out[1], out[2], out[3], out[4]);
        if (out[0]) { errno = EIO; return -1; }
        ms_post(a->extensions, a->out_sync);
        return 0;
    }
    if (req == DRM_IOCTL_V3D_SUBMIT_TFU) {
        struct drm_v3d_submit_tfu *a = arg; uint32_t in[12], out[5] = { 0 };
        ms_pre(a->extensions);
        in[0] = a->icfg; in[1] = a->iia; in[2] = a->iis; in[3] = a->ica; in[4] = a->iua; in[5] = a->ioa; in[6] = a->ios;
        in[7] = a->coef[0]; in[8] = a->coef[1]; in[9] = a->coef[2]; in[10] = a->coef[3]; in[11] = 1000;
        bo_sync_list(fd, a->bo_handles, 4, 0);
        if (kio(fd, K_TFU_RAW, in, sizeof in, out, sizeof out)) return -1;
        bo_sync_list(fd, a->bo_handles, 4, 2);
        shim_log("SUBMIT_TFU status=0x%x icfg=%x iia=%x iis=%x ica=%x iua=%x ioa=%x ios=%x usec=%u\n", out[0], in[0], in[1], in[2], in[3], in[4], in[5], in[6], out[4]);
        if (out[0]) { errno = EIO; return -1; }
        ms_post(a->extensions, a->out_sync);
        return 0;
    }
    if (req == DRM_IOCTL_V3D_SUBMIT_CL) {
        struct drm_v3d_submit_cl *a = arg; uint32_t in[8], out[12 + 56] = { 0 };
        ms_pre(a->extensions);
        in[0] = a->bcl_start; in[1] = a->bcl_end; in[2] = a->rcl_start; in[3] = a->rcl_end;
        in[4] = a->qma; in[5] = a->qms; in[6] = a->qts; in[7] = 3000;
        { const char *e; if ((e = getenv("V3D_QTSX"))) in[6] |= (uint32_t)strtoul(e, NULL, 16) & 0xfff; if (getenv("V3D_NOQTS")) in[6] = 0; if ((e = getenv("V3D_QMS"))) in[5] = (uint32_t)strtoul(e, NULL, 16); }
        bo_sync_list(fd, (const uint32_t *)(uintptr_t)a->bo_handles, a->bo_handle_count, 0);
        if (kio(fd, K_CL, in, sizeof in, out, sizeof out)) return -1;
        bo_sync_list(fd, (const uint32_t *)(uintptr_t)a->bo_handles, a->bo_handle_count, 2);
        shim_log("SUBMIT_CL status=0x%x bcl=%x-%x rcl=%x-%x core=0x%x hub=0x%x ct0cs=0x%x ct1cs=0x%x ooms=%u usec=%u\n",
                 out[0], a->bcl_start, a->bcl_end, a->rcl_start, a->rcl_end, out[2], out[1], out[5], out[6], out[4], out[3]);
        if (getenv("V3D_DUMPALL") && a->qma) { uint32_t q; char sb[256]; int ln = sprintf(sb, "  ok PTB BPCA/BPCS/BPOA/BPOS:"); for (q = 0; q < 4; q++) ln += sprintf(sb + ln, " %08x", out[12 + 48 + q]); shim_log("%s\n", sb); }
        if (getenv("V3D_DUMPALL") && a->qma) {
            uint32_t k6; const uint32_t *hl6 = (const uint32_t *)(uintptr_t)a->bo_handles;
            for (k6 = 0; k6 < a->bo_handle_count && k6 < 64; k6++) {
                uint32_t hh = hl6[k6], o6; uint8_t *pp; static char lb6[1024]; int ln;
                if (hh >= MAXBO || !g_bo[hh].va || g_bo[hh].va != a->bcl_start) continue;
                pp = bo_ptr(fd, hh); if (!pp) continue;
                ln = sprintf(lb6, "  ok BCL (%u bytes) qma=%x qms=%x qts=%x:", a->bcl_end - a->bcl_start, a->qma, a->qms, a->qts);
                for (o6 = 0; o6 < 128 && o6 < a->bcl_end - a->bcl_start; o6++) ln += sprintf(lb6 + ln, "%s%02x", o6 % 16 ? " " : "\n   ", pp[o6]);
                shim_log("%s\n", lb6);
            }
        }
        if (getenv("V3D_DUMPALL") && a->qma) {
            uint32_t k5; const uint32_t *hl5 = (const uint32_t *)(uintptr_t)a->bo_handles;
            for (k5 = 0; k5 < a->bo_handle_count && k5 < 64; k5++) {
                uint32_t hh = hl5[k5], o5; uint8_t *pp; static char lb5[2048]; int ln;
                if (hh >= MAXBO || !g_bo[hh].va || (g_bo[hh].va != a->qma && g_bo[hh].va != a->qts)) continue;
                pp = bo_ptr(fd, hh); if (!pp) continue;
                ln = sprintf(lb5, "  ok %s head (va 0x%x qms=%x):", g_bo[hh].va == a->qma ? "QMA" : "QTS", g_bo[hh].va, a->qms);
                for (o5 = 0; o5 < 128; o5++) ln += sprintf(lb5 + ln, "%s%02x", o5 % 16 ? " " : "\n   ", pp[o5]);
                shim_log("%s\n", lb5);
            }
        }
        if (out[1] & 0x38) shim_log("  CL mmu flags: hub=0x%x vio_id=0x%x vio_addr=0x%x mmu_ctl=0x%x\n", out[1], out[7], out[8], out[9]);
        if (out[0]) {
            uint32_t k, bi; const uint32_t *hl = (const uint32_t *)(uintptr_t)a->bo_handles;
            { uint32_t q; static char sb[4096]; int ln = sprintf(sb, "  SNAP CLE 0x100..0x1bc:"); for (q = 0; q < 48; q++) ln += sprintf(sb + ln, "%s%08x", q % 8 ? " " : "\n   ", out[12 + q]);
              ln += sprintf(sb + ln, "\n  SNAP PTB 0x300..0x31c:\n   "); for (q = 0; q < 8; q++) ln += sprintf(sb + ln, "%08x ", out[12 + 48 + q]); shim_log("%s\n", sb); }
            shim_log("  CL fault: vio_id=0x%x vio_addr=0x%x mmu_ctl=0x%x ct0ca=0x%x ct1ca=0x%x\n", out[7], out[8], out[9], out[10], out[11]);
            shim_log("  CL qma=%x qms=%x qts=%x flags=%x bo_handle_count=%u\n", a->qma, a->qms, a->qts, a->flags, a->bo_handle_count);
            for (k = 0; k < a->bo_handle_count && k < 64; k++) shim_log("  CL bo[%u] handle=%u va=0x%x size=0x%x\n", k, hl[k], g_bo[hl[k] < MAXBO ? hl[k] : 0].va, g_bo[hl[k] < MAXBO ? hl[k] : 0].size);
            for (bi = 0; bi < 2; bi++) {
                uint32_t st = bi ? a->rcl_start : a->bcl_start, en = bi ? a->rcl_end : a->bcl_end, h2;
                for (h2 = 1; h2 < MAXBO; h2++) if (g_bo[h2].va && st >= g_bo[h2].va && st < g_bo[h2].va + g_bo[h2].size) {
                    uint8_t *pp = bo_ptr(fd, h2); uint32_t o2, len = en - st; if (len > 512) len = 512;
                    if (!pp) break;
                    shim_log("  %s dump (bo %u, %u bytes):", bi ? "RCL" : "BCL", h2, en - st);
                    for (o2 = 0; o2 < len; o2++) { if (o2 % 16 == 0) shim_log("\n   %04x:", o2); shim_log(" %02x", pp[st - g_bo[h2].va + o2]); }
                    shim_log("\n"); break;
                }
            }
            for (k = 0; k < a->bo_handle_count && k < 64; k++) {      /* QMA / QTS heads first, one write each */
                uint32_t hh = hl[k], o4; uint8_t *pp; static char lb[8192]; int ln;
                if (hh >= MAXBO || !g_bo[hh].va || (g_bo[hh].va != a->qma && g_bo[hh].va != a->qts)) continue;
                pp = bo_ptr(fd, hh); if (!pp) continue;
                { uint32_t base4 = 0; if (g_bo[hh].va == a->qma && out[11] >= a->qma && out[11] - a->qma < g_bo[hh].size) { base4 = (out[11] - a->qma) & ~0xfu; base4 = base4 > 0x80 ? base4 - 0x80 : 0; }
                ln = sprintf(lb, "  %s dump from +0x%x (va 0x%x):", g_bo[hh].va == a->qma ? "QMA" : "QTS", base4, g_bo[hh].va);
                for (o4 = 0; o4 < 512; o4++) ln += sprintf(lb + ln, "%s%02x", o4 % 16 ? " " : "\n   ", pp[base4 + o4]); }
                shim_log("%s\n", lb);
                if (g_bo[hh].va == a->qma) { uint32_t t, ln2 = 0; static char tb[2048]; ln2 = sprintf(tb, "  TILEBLK first byte/len (128B blocks):"); for (t = 0; t < 80 && (t + 1) * 128 <= g_bo[hh].size; t++) { uint32_t z = 0, e; for (e = 128; e > 0 && pp[t * 128 + e - 1] == 0; e--); z = e; ln2 += sprintf(tb + ln2, "%s%02u:%02x/%u", t % 8 ? " " : "\n   ", t, pp[t * 128], z); } shim_log("%s\n", tb); }
                continue;
                for (o4 = 0; o4 < 512; o4++) ln += sprintf(lb + ln, "%s%02x", o4 % 16 ? " " : "\n   ", pp[o4]);
                shim_log("%s\n", lb);
            }
            for (k = 0; k < a->bo_handle_count && k < 64; k++) {      /* small referenced BOs (generic tile list etc.) */
                uint32_t hh = hl[k], o3; uint8_t *pp;
                uint32_t nd = 192;
                if (hh >= MAXBO || !g_bo[hh].va || g_bo[hh].va == a->bcl_start || g_bo[hh].va == a->rcl_start) continue;
                if (g_bo[hh].size > 0x1000) continue;
                pp = bo_ptr(fd, hh); if (!pp) continue;
                shim_log("  BO %u (va 0x%x) first %u bytes:", hh, g_bo[hh].va, nd);
                for (o3 = 0; o3 < nd; o3++) { if (o3 % 16 == 0) shim_log("\n   %04x:", o3); shim_log(" %02x", pp[o3]); }
                shim_log("\n");
            }
            errno = EIO; return -1;
        }
        ms_post(a->extensions, a->out_sync);
        return 0;
    }
    if (req == DRM_IOCTL_V3D_SUBMIT_CPU) return submit_cpu(fd, (struct drm_v3d_submit_cpu *)arg);

    /* SYNC_IOC_MERGE (sync_merge() from util/libsync.h): ioctl group '>' number 3 */
    if (((req >> 8) & 0xff) == '>' && (req & 0xff) == 3) {
        struct { char name[32]; int32_t fd2; int32_t fence; uint32_t flags; uint32_t pad; } *m = arg;
        int f = sf_new(); if (f < 0) { errno = EMFILE; return -1; } m->fence = f; return 0;
    }
    /* syncobj emulation */
    if (getenv("V3D_SYNCLOG") && (((req >> 8) & 0xff) == 'd') && (req & 0xff) >= 0xa0 && (req & 0xff) <= 0xcf) {
        shim_log("syncioctl nr=0x%x\n", (unsigned)(req & 0xff));
    }
    if (req == DRM_IOCTL_SYNCOBJ_CREATE) { struct drm_syncobj_create *a = arg; a->handle = sy_new((a->flags & DRM_SYNCOBJ_CREATE_SIGNALED) != 0); if (!a->handle) { errno = ENOMEM; return -1; } return 0; }
    if (req == DRM_IOCTL_SYNCOBJ_DESTROY) { struct drm_syncobj_destroy *a = arg; if (a->handle && a->handle < MAXSY) { g_sy[a->handle] = 0; g_syused[a->handle] = 0; } return 0; }
    if (req == DRM_IOCTL_SYNCOBJ_RESET) { struct drm_syncobj_array *a = arg; uint32_t *h = (uint32_t *)(uintptr_t)a->handles, i; for (i = 0; i < a->count_handles; i++) { if (h[i] < MAXSY) { LONG cn = g_sycons[h[i]]; g_sycons[h[i]] = 0; RING('R', h[i], g_syseq[h[i]], cn); if (cn && g_syseq[h[i]] + 1 != cn) { if (getenv("V3D_SYNCLOG")) shim_log("   RESET skipped (newer signal) h=%u\n", h[i]); continue; } g_sy[h[i]] = 0; } if (getenv("V3D_SYNCLOG")) shim_log("   RESET h=%u\n", h[i]); } return 0; }
    if (req == DRM_IOCTL_SYNCOBJ_SIGNAL) { struct drm_syncobj_array *a = arg; uint32_t *h = (uint32_t *)(uintptr_t)a->handles, i; for (i = 0; i < a->count_handles; i++) { sy_signal(h[i], 1); if (getenv("V3D_SYNCLOG")) shim_log("   SIGNAL h=%u\n", h[i]); } return 0; }
    if (req == DRM_IOCTL_SYNCOBJ_TIMELINE_SIGNAL) { struct drm_syncobj_timeline_array *a = arg; uint32_t *h = (uint32_t *)(uintptr_t)a->handles, i; uint64_t *pt = (uint64_t *)(uintptr_t)a->points; for (i = 0; i < a->count_handles; i++) sy_signal(h[i], pt[i]); return 0; }
    if (req == DRM_IOCTL_SYNCOBJ_WAIT) { struct drm_syncobj_wait *a = arg; return sy_wait((uint32_t *)(uintptr_t)a->handles, NULL, a->count_handles, a->timeout_nsec, a->flags, &a->first_signaled); }
    if (req == DRM_IOCTL_SYNCOBJ_TIMELINE_WAIT) { struct drm_syncobj_timeline_wait *a = arg; return sy_wait((uint32_t *)(uintptr_t)a->handles, (uint64_t *)(uintptr_t)a->points, a->count_handles, a->timeout_nsec, a->flags, &a->first_signaled); }
    if (req == DRM_IOCTL_SYNCOBJ_QUERY) { struct drm_syncobj_timeline_array *a = arg; uint32_t *h = (uint32_t *)(uintptr_t)a->handles, i; uint64_t *pt = (uint64_t *)(uintptr_t)a->points; for (i = 0; i < a->count_handles; i++) pt[i] = h[i] < MAXSY ? g_sy[h[i]] : 0; return 0; }
    if (req == DRM_IOCTL_SYNCOBJ_TRANSFER) { struct drm_syncobj_transfer *a = arg; if (a->src_handle < MAXSY && a->dst_handle < MAXSY) { uint64_t v = a->src_point ? a->src_point : g_sy[a->src_handle]; sy_signal(a->dst_handle, a->dst_point ? a->dst_point : v); } return 0; }
    errno = ENOTTY; return -1;
}
int ioctl(int fd, unsigned long request, ...)
{
    va_list ap; void *arg; int r;
    va_start(ap, request); arg = va_arg(ap, void *); va_end(ap);
    r = drmIoctl(fd, request, arg); return r;
}

/* ---------- libdrm-like helpers ---------- */
drmVersionPtr drmGetVersion(int fd)
{
    drmVersionPtr v = (drmVersionPtr)calloc(1, sizeof *v); (void)fd;
    if (!v) return NULL;
    v->version_major = 1; v->version_minor = 0; v->version_patchlevel = 0;
    v->name = _strdup("v3d"); v->name_len = 3; v->date = _strdup("20261215"); v->date_len = 8; v->desc = _strdup("Windows v3d.sys shim"); v->desc_len = 20;
    return v;
}
void drmFreeVersion(drmVersionPtr v) { if (v) { free(v->name); free(v->date); free(v->desc); free(v); } }
int drmGetCap(int fd, uint64_t cap, uint64_t *value) { (void)fd; (void)cap; *value = 1; return 0; }
int drmIsKMS(int fd) { (void)fd; return 0; }
int drmGetDevices2(uint32_t flags, drmDevicePtr devices[], int max_devices)
{
    HANDLE h; drmDevicePtr d; (void)flags;
    h = CreateFileW(L"\\\\.\\V3DGpu", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    CloseHandle(h);
    if (!devices || max_devices < 1) return 1;
    d = (drmDevicePtr)calloc(1, sizeof *d);
    d->nodes = (char **)calloc(DRM_NODE_MAX, sizeof(char *));
    d->nodes[DRM_NODE_RENDER] = _strdup("\\\\.\\V3DGpu");
    d->nodes[DRM_NODE_PRIMARY] = _strdup("\\\\.\\V3DGpu");
    d->available_nodes = (1 << DRM_NODE_RENDER) | (1 << DRM_NODE_PRIMARY);
    d->bustype = DRM_BUS_PLATFORM;
    d->businfo.platform = (drmPlatformBusInfoPtr)calloc(1, sizeof(drmPlatformBusInfo));
    strcpy(d->businfo.platform->fullname, "fec00000.v3d");
    d->deviceinfo.platform = (drmPlatformDeviceInfoPtr)calloc(1, sizeof(drmPlatformDeviceInfo));
    d->deviceinfo.platform->compatible = (char **)calloc(2, sizeof(char *));
    d->deviceinfo.platform->compatible[0] = _strdup("brcm,2711-v3d");
    devices[0] = d;
    return 1;
}
void drmFreeDevices(drmDevicePtr devices[], int count)
{
    int i; for (i = 0; i < count; i++) { drmDevicePtr d = devices[i]; if (!d) continue;
        free(d->nodes[DRM_NODE_RENDER]); free(d->nodes[DRM_NODE_PRIMARY]); free(d->nodes); free(d->businfo.platform);
        free(d->deviceinfo.platform->compatible[0]); free(d->deviceinfo.platform->compatible); free(d->deviceinfo.platform); free(d); }
}
int drmPrimeHandleToFD(int fd, uint32_t handle, uint32_t flags, int *prime_fd) { (void)fd; (void)handle; (void)flags; (void)prime_fd; errno = ENOSYS; return -1; }
int drmPrimeFDToHandle(int fd, int prime_fd, uint32_t *handle) { (void)fd; (void)prime_fd; (void)handle; errno = ENOSYS; return -1; }
int drmSyncobjCreate(int fd, uint32_t flags, uint32_t *handle) { struct drm_syncobj_create a = { 0, flags }; int r = drmIoctl(fd, DRM_IOCTL_SYNCOBJ_CREATE, &a); *handle = a.handle; return r; }
int drmSyncobjDestroy(int fd, uint32_t handle) { struct drm_syncobj_destroy a = { handle, 0 }; return drmIoctl(fd, DRM_IOCTL_SYNCOBJ_DESTROY, &a); }
int drmSyncobjSignal(int fd, const uint32_t *h, uint32_t n) { struct drm_syncobj_array a = { (uintptr_t)h, n, 0 }; return drmIoctl(fd, DRM_IOCTL_SYNCOBJ_SIGNAL, &a); }
int drmSyncobjReset(int fd, const uint32_t *h, uint32_t n) { struct drm_syncobj_array a = { (uintptr_t)h, n, 0 }; return drmIoctl(fd, DRM_IOCTL_SYNCOBJ_RESET, &a); }
int drmSyncobjWait(int fd, uint32_t *h, unsigned n, int64_t t, unsigned flags, uint32_t *first) { (void)fd; return sy_wait(h, NULL, n, t, flags, first); }
int drmSyncobjTimelineWait(int fd, uint32_t *h, uint64_t *p, unsigned n, int64_t t, unsigned flags, uint32_t *first) { (void)fd; return sy_wait(h, p, n, t, flags, first); }
int drmSyncobjQuery(int fd, uint32_t *h, uint64_t *p, uint32_t n) { struct drm_syncobj_timeline_array a = { (uintptr_t)h, (uintptr_t)p, n, 0 }; return drmIoctl(fd, DRM_IOCTL_SYNCOBJ_QUERY, &a); }
int drmSyncobjQuery2(int fd, uint32_t *h, uint64_t *p, uint32_t n, uint32_t flags) { (void)flags; return drmSyncobjQuery(fd, h, p, n); }
int drmSyncobjTransfer(int fd, uint32_t dh, uint64_t dp, uint32_t sh, uint64_t sp, uint32_t flags) { struct drm_syncobj_transfer a = { sh, dh, sp, dp, flags, 0 }; return drmIoctl(fd, DRM_IOCTL_SYNCOBJ_TRANSFER, &a); }
int drmSyncobjTimelineSignal(int fd, const uint32_t *h, uint64_t *p, uint32_t n) { struct drm_syncobj_timeline_array a = { (uintptr_t)h, (uintptr_t)p, n, 0 }; return drmIoctl(fd, DRM_IOCTL_SYNCOBJ_TIMELINE_SIGNAL, &a); }
/* sync_file emulation: all jobs complete before submit returns, so a sync file is just a closable placeholder fd. */
static int sf_new(void) { return _open("NUL", _O_RDWR | _O_BINARY); }
int drmSyncobjExportSyncFile(int fd, uint32_t handle, int *sync_file_fd) { (void)fd; (void)handle; int f = sf_new(); if (f < 0) { errno = EMFILE; return -1; } *sync_file_fd = f; return 0; }
int drmSyncobjImportSyncFile(int fd, uint32_t handle, int sync_file_fd) { (void)fd; (void)sync_file_fd; sy_signal(handle, 1); return 0; }
int drmSyncobjHandleToFD(int fd, uint32_t handle, int *obj_fd) { (void)fd; (void)handle; (void)obj_fd; errno = ENOSYS; return -1; }
int drmSyncobjFDToHandle(int fd, int obj_fd, uint32_t *handle) { (void)fd; (void)obj_fd; (void)handle; errno = ENOSYS; return -1; }
drmModeResPtr drmModeGetResources(int fd) { (void)fd; return NULL; }
void drmModeFreeResources(drmModeResPtr p) { (void)p; }
drmModeConnectorPtr drmModeGetConnector(int fd, uint32_t id) { (void)fd; (void)id; return NULL; }
void drmModeFreeConnector(drmModeConnectorPtr p) { (void)p; }


/* ---------- diagnostics / robustness ----------
 * The ICD uses the static CRT, whose default invalid-parameter handler is __fastfail (process dies with 0xC0000409).
 * POSIX code (close(-1), etc.) expects an errno return instead, so install a handler that logs and returns.
 * Set V3D_SHIM_LOG=<file> to get the log (module-relative addresses; map them with vulkan_broadcom.map). */
#include <stdio.h>
#include <stdarg.h>
static char *g_modbase; static size_t g_modsize;
static void shim_log(const char *fmt, ...)
{
    char path[MAX_PATH]; FILE *f; va_list ap;
    if (!GetEnvironmentVariableA("V3D_SHIM_LOG", path, sizeof path)) return;
    f = fopen(path, "a"); if (!f) return;
    va_start(ap, fmt); vfprintf(f, fmt, ap); va_end(ap); fclose(f);
}
static void shim_bt(const char *tag)
{
    void *fr[32]; USHORT n = RtlCaptureStackBackTrace(0, 32, fr, NULL), i;
    shim_log("%s backtrace:", tag);
    for (i = 0; i < n; i++) {
        char *a = (char *)fr[i];
        if (a >= g_modbase && a < g_modbase + g_modsize) shim_log(" +0x%llx", (unsigned long long)(a - g_modbase)); else shim_log(" %p", fr[i]);
    }
    shim_log("\n");
}
static void shim_inv_param(const wchar_t *expr, const wchar_t *func, const wchar_t *file, unsigned line, uintptr_t r)
{
    (void)r;
    shim_log("invalid CRT parameter in %ls (expr %ls) %ls:%u\n", func ? func : L"?", expr ? expr : L"?", file ? file : L"?", line);
    shim_bt("invalid-param");
    errno = EINVAL;
}
static LONG CALLBACK shim_veh(PEXCEPTION_POINTERS ep)
{
    DWORD c = ep->ExceptionRecord->ExceptionCode;
    if (c == 0x40010006 || c == 0x406D1388 || c == 0xE06D7363 || c == 0x4001000A || c == 0x40010005) return EXCEPTION_CONTINUE_SEARCH;
    if ((c & 0xF0000000) == 0xC0000000 || c == 0x80000003) {
        char *a = (char *)ep->ExceptionRecord->ExceptionAddress;
        shim_log("EXCEPTION 0x%08lx at %p (%s +0x%llx)\n", c, a, (a >= g_modbase && a < g_modbase + g_modsize) ? "icd" : "other", (unsigned long long)(a - g_modbase));
        shim_bt("exception");
        shim_log("tid=%lu av: op=%llu addr=%p nparams=%lu\n", GetCurrentThreadId(), (unsigned long long)ep->ExceptionRecord->ExceptionInformation[0], (void *)ep->ExceptionRecord->ExceptionInformation[1], ep->ExceptionRecord->NumberParameters);
#if defined(_M_ARM64)
        shim_log("regs x0=%p x1=%p x2=%p x19=%p x20=%p sp=%p\n", (void *)ep->ContextRecord->X0, (void *)ep->ContextRecord->X1, (void *)ep->ContextRecord->X2, (void *)ep->ContextRecord->X19, (void *)ep->ContextRecord->X20, (void *)ep->ContextRecord->Sp);
#endif
#if defined(_M_ARM64)
        {
            CONTEXT *cx = ep->ContextRecord; ULONG_PTR fp = (ULONG_PTR)cx->Fp; int k;
            #define RVAOF(x) ((char *)(x) >= g_modbase && (char *)(x) < g_modbase + g_modsize ? (long long)((char *)(x) - g_modbase) : -1LL)
            shim_log("ctx pc=+0x%llx lr=+0x%llx (raw lr=%p)\nfp-chain:", RVAOF(cx->Pc), RVAOF(cx->Lr), (void *)cx->Lr);
            for (k = 0; k < 24 && fp && !(fp & 7); k++) {
                ULONG_PTR fr[2]; SIZE_T got = 0;
                if (!ReadProcessMemory(GetCurrentProcess(), (void *)fp, fr, sizeof fr, &got) || got != sizeof fr) break;
                if (RVAOF(fr[1]) >= 0) shim_log(" +0x%llx", RVAOF(fr[1])); else shim_log(" %p", (void *)fr[1]);
                if (fr[0] <= fp) break; fp = fr[0];
            }
            shim_log("\n");
        }
#endif
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID res)
{
    (void)res;
    if (reason == DLL_PROCESS_ATTACH) {
        IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)((char *)h + ((IMAGE_DOS_HEADER *)h)->e_lfanew);
        g_modbase = (char *)h; g_modsize = nt->OptionalHeader.SizeOfImage;
        _set_invalid_parameter_handler(shim_inv_param);
        _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
        AddVectoredExceptionHandler(1, shim_veh);
    }
    return TRUE;
}

/* ---------- mmap / poll ---------- */
void *mmap(void *addr, size_t len, int prot, int flags, int fd, int64_t off)
{
    (void)addr; (void)prot;
    if ((flags & MAP_ANONYMOUS) || fd < 0) {
        void *p = VirtualAlloc(NULL, len, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        return p ? p : MAP_FAILED;
    } else {
        uint32_t h = (uint32_t)(off / 4096), in = h; uint64_t out[2] = { 0 };
        if (h == 0 || h >= MAXBO || !g_bo[h].va) { errno = EINVAL; return MAP_FAILED; }
        if (g_bomap[h]) return g_bomap[h];
        if (kio(fd, K_BO_MAP, &in, sizeof in, out, sizeof out)) return MAP_FAILED;
        if ((uint32_t)out[0] != 0 || !out[0] + 0 * 0) { }
        {
            /* output layout: ULONG status; ULONG64 userVa (pack 4 => status at 0, userVa at 4) */
            unsigned char *b = (unsigned char *)out; uint32_t st = *(uint32_t *)b; uint64_t va = *(uint64_t *)(b + 4);
            if (st || !va) { errno = ENOMEM; return MAP_FAILED; }
            g_bomap[h] = (void *)(uintptr_t)va; return g_bomap[h];
        }
    }
}
int munmap(void *addr, size_t len)
{
    int i; (void)len;
    for (i = 1; i < MAXBO; i++) if (g_bomap[i] == addr) return 0;     /* unmapped by the driver when the BO is freed */
    return VirtualFree(addr, 0, MEM_RELEASE) ? 0 : -1;
}
int poll(struct pollfd *fds, nfds_t n, int timeout)
{
    nfds_t i; (void)timeout;
    for (i = 0; i < n; i++) fds[i].revents = fds[i].events;
    return (int)n;
}

/* wsi_common_drm.c is not built on Windows; v3dv_wsi.c only asks whether two fds are the same device */
#include <stdbool.h>
bool wsi_common_drm_devices_equal(int fd_a, int fd_b) { (void)fd_a; (void)fd_b; return true; }

/* ---------- util_sync_provider (real DRM implementation; Mesa only builds it with libdrm) ---------- */
#ifndef DRM_CAP_SYNCOBJ_TIMELINE
#define DRM_CAP_SYNCOBJ_TIMELINE 0x14
#endif
#include "util/u_sync_provider.c"

void v3d_shim_vkerr(const char *file, int line, int err) { shim_log("vk_error %d at %s:%d\n", err, file ? file : "?", line); }

void v3d_shim_vkmsg(const char *m) { shim_log("  vk msg: %s\n", m); }
void v3d_shim_vkmsg_i(const char *m, int v) { shim_log("  vk msg: %s = %d\n", m, v); }
