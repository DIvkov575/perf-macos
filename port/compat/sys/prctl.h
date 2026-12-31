#pragma once
#define PR_SET_NAME 15
#define PR_SET_PDEATHSIG 1
#define PR_SET_PTRACER 0
#define PR_SET_PTRACER_ANY 0
#define PR_TASK_PERF_EVENTS_DISABLE 31
#define PR_TASK_PERF_EVENTS_ENABLE 32
static inline int prctl(int o, ...) { (void)o; return 0; }
