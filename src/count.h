/* `rec -count (-p PID | -a) slot:selector,...`: exact counting for `perf stat`.
 * kperf reads all counters of a CPU at every context switch (and every 10 ms); the difference
 * since the previous read belongs to the thread that was running. Threads created by a counted
 * thread are counted too, which is how child processes are inherited.
 * Each line on stdin is answered with per-CPU totals and "END"; end of input stops counting. */
#include <poll.h>

#define SW_HANDOFF 0x01400008u
#define SW_SCHED   0x01400000u
#define NEWTHREAD  0x07000004u
#define VMFAULT    0x01300008u
enum { V_CYCLES, V_INSTR, V_CFG0, V_TIME = V_CFG0 + 8, V_SWITCH, V_MIGRATE, V_FAULT, V_N };
typedef struct { uint64_t thread; int pid; char command[20]; } kd_threadmap;

#define SET_SIZE (1 << 18)
static struct { uint64_t tid; unsigned last_cpu; int pid; } set[SET_SIZE];
static int set_find(uint64_t tid, int add) {
    for (unsigned i = 0, h = (unsigned)(tid * 2654435761u) % SET_SIZE; i < SET_SIZE; i++, h = (h + 1) % SET_SIZE) {
        if (set[h].tid == tid) return (int)h;
        if (!set[h].tid) { if (!add) return -1; set[h].tid = tid; set[h].last_cpu = ~0u; return (int)h; }
    }
    return -1;
}
static uint64_t total[256][V_N];
static struct { uint64_t prev[10], now[10], prev_ts, ts, tid; int have, primed; } pc[256];

static int tracing;
static unsigned batch;                 /* one per read of the trace buffer */
/* Is pid a live process running with rights the caller does not have (a setuid program that a
 * followed process started)? Its activity must not be reported. A process that has exited can no
 * longer be asked, so one that gained rights and died within one 10 ms batch is the exception. */
static int foreign(int pid) {
    static struct { int pid, bad; unsigned batch; } seen[1024];
    unsigned h = (unsigned)pid % 1024;
    if (seen[h].pid == pid && (seen[h].bad || seen[h].batch == batch)) return seen[h].bad;
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, pid};
    struct kinfo_proc kp; size_t n = sizeof kp;
    int alive = !sysctl(mib, 4, &kp, &n, NULL, 0) && n;
    seen[h].pid = pid; seen[h].batch = batch;
    return seen[h].bad = alive && !owned_by_user(pid);
}
static void count_event(const kd_buf *e) {
    unsigned c = e->cpuid & 255, id = e->debugid & ~3u, fn = e->debugid & 3;
    if (tracing && (id & 0xffff0000u) == 0x040c0000u) {      /* BSD system call of a followed thread */
        int h = set_find(e->tid, 0);
        if (h >= 0 && fn && !foreign(set[h].pid))
            printf("%c %llu %llu %d %u %llu %llu %llu %llu\n", fn == 1 ? 'E' : 'X', e->ts * tb.numer / tb.denom, e->tid,
                   set[h].pid, (id & 0xffff) >> 2, e->a1, e->a2, e->a3, e->a4);
        return;
    }
    if (id == ID(6, 3)) {                       /* the CPU's counters, in three records */
        if (fn == 1) { pc[c].now[0] = e->a1; pc[c].now[1] = e->a2; pc[c].now[2] = e->a3; pc[c].now[3] = e->a4; pc[c].ts = e->ts; pc[c].tid = e->tid; pc[c].have = 1; }
        else if (fn == 0 && pc[c].have) { pc[c].now[4] = e->a1; pc[c].now[5] = e->a2; pc[c].now[6] = e->a3; pc[c].now[7] = e->a4; }
        else if (fn == 2 && pc[c].have) {
            pc[c].now[8] = e->a1; pc[c].now[9] = e->a2; pc[c].have = 0;
            if (pc[c].primed && (all_procs || set_find(pc[c].tid, 0) >= 0)) {
                for (int i = 0; i < 10; i++) total[c][i] += pc[c].now[i] - pc[c].prev[i];
                total[c][V_TIME] += (pc[c].ts - pc[c].prev_ts) * tb.numer / tb.denom;
            }
            memcpy(pc[c].prev, pc[c].now, sizeof pc[c].now);
            pc[c].prev_ts = pc[c].ts; pc[c].primed = 1;
        }
    } else if (id == NEWTHREAD) {               /* logged by the creating thread: a1 new thread, a2 its pid */
        if (set_find(e->tid, 0) >= 0 || (target_pid && (int)e->a2 == target_pid)) {
            int h = set_find(e->a1, 1);
            if (h >= 0) set[h].pid = (int)e->a2;
        }
    } else if (id == SW_HANDOFF || id == SW_SCHED) {
        if (e->a2 == e->tid) return;
        int h = set_find(e->tid, all_procs);
        if (h < 0) return;
        total[c][V_SWITCH]++;
        if (set[h].last_cpu != ~0u && set[h].last_cpu != c) total[c][V_MIGRATE]++;
        set[h].last_cpu = c;
    } else if (id == VMFAULT && fn == 1) {
        if (all_procs || set_find(e->tid, 0) >= 0) total[c][V_FAULT]++;
    }
}
