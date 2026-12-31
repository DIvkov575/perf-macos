#pragma once
#include_next <sched.h>
#include <stdint.h>
#include <string.h>
#ifndef CPU_SETSIZE
#define CPU_SETSIZE 1024
typedef struct { unsigned long __bits[CPU_SETSIZE / 64]; } cpu_set_t;
#define CPU_ZERO(s) memset((s), 0, sizeof(cpu_set_t))
#define CPU_SET(c, s) ((s)->__bits[(c) / 64] |= 1UL << ((c) % 64))
#define CPU_CLR(c, s) ((s)->__bits[(c) / 64] &= ~(1UL << ((c) % 64)))
#define CPU_ISSET(c, s) (!!((s)->__bits[(c) / 64] & (1UL << ((c) % 64))))
static inline int sched_getaffinity(int p, size_t n, void *s) { (void)p; memset(s, 0xff, n); return 0; }
static inline int sched_setaffinity(int p, size_t n, const void *s) { (void)p; (void)n; (void)s; return 0; }
static inline int sched_getcpu(void) { return 0; }
#endif
