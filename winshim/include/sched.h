#pragma once
#include "win_compat.h"
static inline int sched_yield(void) { SwitchToThread(); return 0; }
