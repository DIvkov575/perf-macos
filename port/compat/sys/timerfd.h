#pragma once
#include <time.h>
#define TFD_NONBLOCK 04000
#define TFD_CLOEXEC 02000000
struct itimerspec { struct timespec it_interval, it_value; };
static inline int timerfd_create(int c, int f) { (void)c; (void)f; return -1; }
static inline int timerfd_settime(int fd, int f, const struct itimerspec *n, struct itimerspec *o) { (void)fd; (void)f; (void)n; (void)o; return -1; }
