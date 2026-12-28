/* Force-included into every Mesa C/C++ file in the Windows ARM64 build (clang-cl). POSIX bits Mesa's broadcom code expects. */
#pragma once
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <time.h>
#include <sys/types.h>
#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif
#ifndef major
#define major(dev) ((unsigned)(((dev) >> 8) & 0xfff))
#define minor(dev) ((unsigned)(((dev) & 0xff) | (((dev) >> 12) & 0xfff00)))
#define makedev(ma, mi) ((unsigned long long)(((ma) << 8) | ((mi) & 0xff) | (((mi) & ~0xffULL) << 12)))
#endif
#ifndef ARM64_FPCR
#define ARM64_FPCR 0x5A20
#endif
#ifndef ARM64_FPSR
#define ARM64_FPSR 0x5A21
#endif
#ifndef _SSIZE_T_DEFINED
#define _SSIZE_T_DEFINED
typedef long long ssize_t;
#endif
#ifndef CLOCK_MONOTONIC
#define CLOCK_REALTIME 0
#define CLOCK_MONOTONIC 1
#define CLOCK_PROCESS_CPUTIME_ID 2
#define CLOCK_MONOTONIC_RAW 4
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#ifndef WINSHIM_CLOCK_DEFINED
#define WINSHIM_CLOCK_DEFINED
typedef int clockid_t;
static inline int clock_gettime(clockid_t id, struct timespec *ts)
{
    LARGE_INTEGER c, f;
    (void)id;
    QueryPerformanceCounter(&c); QueryPerformanceFrequency(&f);
    ts->tv_sec = (time_t)(c.QuadPart / f.QuadPart);
    ts->tv_nsec = (long)(((c.QuadPart % f.QuadPart) * 1000000000LL) / f.QuadPart);
    return 0;
}
static inline int clock_getres(clockid_t id, struct timespec *ts) { (void)id; ts->tv_sec = 0; ts->tv_nsec = 100; return 0; }
static inline int usleep(unsigned long us) { Sleep((unsigned long)((us + 999) / 1000)); return 0; }
static inline int vasprintf(char **out, const char *fmt, va_list ap)
{
    va_list cp; int n; va_copy(cp, ap);
    n = _vscprintf(fmt, cp); va_end(cp);
    if (n < 0) { *out = NULL; return -1; }
    *out = (char *)malloc((size_t)n + 1);
    if (!*out) return -1;
    return vsnprintf(*out, (size_t)n + 1, fmt, ap);
}
static inline int asprintf(char **out, const char *fmt, ...)
{
    va_list ap; int n; va_start(ap, fmt); n = vasprintf(out, fmt, ap); va_end(ap); return n;
}
#endif

#ifdef __cplusplus
extern "C"
#endif
int v3d_shim_open(const char *path, int flags, ...);

void v3d_shim_vkerr(const char *file, int line, int err);
