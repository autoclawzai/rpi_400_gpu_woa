#pragma once
#include <sys/ioccom.h>
#ifdef __cplusplus
extern "C"
#endif
int ioctl(int fd, unsigned long request, ...);
