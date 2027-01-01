/* `rec -count (-p PID | -a) slot:selector,...`: exact counting for `perf stat`.
 * kperf reads all counters of a CPU at every context switch (and every 10 ms, 1 ms when rotating); the difference
 * since the previous read belongs to the thread that was running. Threads created by a counted
 * thread are counted too, which is how child processes are inherited.
 * Events that do not fit the eight counters at once come as groups, separated by ";", which
 * take turns. Each group's running time is reported so the caller can scale, as Linux does.
 * Each line on stdin is answered with per-CPU totals and "END"; end of input stops counting. */
#include <poll.h>

#define SW_HANDOFF 0x01400008u
#define SW_SCHED   0x01400000u
#define NEWTHREAD  0x07000004u
#define VMFAULT    0x01300008u
#define GROUPS 8
enum { V_CYCLES, V_INSTR, V_CFG0, V_TIME = V_CFG0 + 8 * GROUPS, V_SWITCH, V_MIGRATE, V_FAULT, V_RUN0, V_N = V_RUN0 + GROUPS };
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

static int tracing, scheduling;
/* which group the counters held, and from when to when */
#define EPOCHS 256
static struct { uint64_t from, to; int group; } epochs[EPOCHS];
static unsigned epoch;
/* the group that was loaded for the whole of [a, b], or -1 */
static int group_during(uint64_t a, uint64_t b) {
    for (unsigned i = 0; i <= epoch && i < EPOCHS; i++) {
        unsigned k = (epoch - i) % EPOCHS;
        if (a >= epochs[k].from) return b <= epochs[k].to ? epochs[k].group : -1;
    }
    return -1;
}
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
#define VFS_LOOKUP 0x03010090u
#define EXEC_NAME  0x07010008u          /* the kernel's own record of a launched program's name */
static unsigned long long thread_id(uint64_t tid);     /* reports the thread's process name once */
static void count_event(const kd_buf *e) {
    unsigned c = e->cpuid & 255, id = e->debugid & ~3u, fn = e->debugid & 3;
    if (tracing && (id & 0xffff0000u) == 0x040c0000u) {      /* BSD system call of a followed thread */
        int h = set_find(e->tid, 0);
        if (h >= 0 && fn && !foreign(set[h].pid))
            thread_id(e->tid),
            printf("%c %llu %llu %d %u %llu %llu %llu %llu\n", fn == 1 ? 'E' : 'X', e->ts * tb.numer / tb.denom, e->tid,
                   set[h].pid, (id & 0xffff) >> 2, e->a1, e->a2, e->a3, e->a4);
        return;
    }
    if (tracing && id == VFS_LOOKUP) {          /* the path a followed thread's lookup was given, in pieces */
        int h = set_find(e->tid, 0);
        if (h >= 0 && !foreign(set[h].pid))
            printf("P %llu %u %llu %llu %llu %llu\n", e->tid, fn, e->a1, e->a2, e->a3, e->a4);
        return;
    }
    if (tracing && !scheduling && id == EXEC_NAME) {
        int h = set_find(e->tid, 0);
        if (h >= 0 && !foreign(set[h].pid))
            printf("C %llu %llu %llu %llu %llu\n", e->tid, e->a1, e->a2, e->a3, e->a4);
        return;
    }
    if (id == ID(6, 3)) {                       /* the CPU's counters, in three records */
        if (fn == 1) { pc[c].now[0] = e->a1; pc[c].now[1] = e->a2; pc[c].now[2] = e->a3; pc[c].now[3] = e->a4; pc[c].ts = e->ts; pc[c].tid = e->tid; pc[c].have = 1; }
        else if (fn == 0 && pc[c].have) { pc[c].now[4] = e->a1; pc[c].now[5] = e->a2; pc[c].now[6] = e->a3; pc[c].now[7] = e->a4; }
        else if (fn == 2 && pc[c].have) {
            pc[c].now[8] = e->a1; pc[c].now[9] = e->a2; pc[c].have = 0;
            if (pc[c].primed && (all_procs || set_find(pc[c].tid, 0) >= 0)) {
                uint64_t ns = (pc[c].ts - pc[c].prev_ts) * tb.numer / tb.denom;
                int g = group_during(pc[c].prev_ts, pc[c].ts);
                for (int i = 0; i < 2; i++) total[c][i] += pc[c].now[i] - pc[c].prev[i];
                if (g >= 0) {
                    for (int i = 0; i < 8; i++) total[c][V_CFG0 + 8 * g + i] += pc[c].now[2 + i] - pc[c].prev[2 + i];
                    total[c][V_RUN0 + g] += ns;
                }
                total[c][V_TIME] += ns;
            }
            memcpy(pc[c].prev, pc[c].now, sizeof pc[c].now);
            pc[c].prev_ts = pc[c].ts; pc[c].primed = 1;
        }
    } else if (id == NEWTHREAD) {               /* logged by the creating thread: a1 new thread, a2 its pid */
        if (set_find(e->tid, 0) >= 0 || (target_pid && (int)e->a2 == target_pid)) {
            int h = set_find(e->a1, 1);
            if (h >= 0) set[h].pid = (int)e->a2;
            if (tracing) printf("F %llu %llu\n", e->tid, e->a1);    /* a new thread starts with its creator's name */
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

/* `rec -sched`: every context switch and wakeup, for `perf sched`. Threads of the caller's
 * processes are identified; everything else is a numbered unknown with no name or process.
 *   N id pid name                                      (a thread seen for the first time or renamed)
 *   S time cpu prev_id prev_priority xnu_state next_id next_priority
 *   W time cpu waker_id woken_id priority
 * Runs until end of input. */
#define MACH_DISPATCH 0x01400080u
#define MAKE_RUNNABLE 0x01400018u
#define ANONYMOUS 0x40000000u
static struct { unsigned id, batch; char name[20]; } seen_thread[SET_SIZE];
static struct { uint64_t old_pri, new_pri; } switching[256];

/* The caller's processes. Once seen to be theirs, a process stays so until the pid is reused. */
static int mine(int pid) {
    static struct { int pid, ok; unsigned batch; } cache[1024];
    unsigned h = (unsigned)pid % 1024;
    if (cache[h].pid == pid && cache[h].batch == batch) return cache[h].ok;
    struct kinfo_proc kp; size_t n = sizeof kp;
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, pid};
    int alive = pid > 0 && !sysctl(mib, 4, &kp, &n, NULL, 0) && n;
    int ok = alive ? owned_by_user(pid) : cache[h].pid == pid && cache[h].ok;
    cache[h].pid = pid; cache[h].batch = batch;
    return cache[h].ok = ok;
}
static unsigned long long thread_id(uint64_t tid) {
    static unsigned others;
    int h = set_find(tid, 1);
    if (h < 0) return ANONYMOUS;
    int pid = set[h].pid;
    if (!mine(pid)) {
        if (!(seen_thread[h].id & ANONYMOUS)) seen_thread[h].id = ANONYMOUS | ++others;
        return seen_thread[h].id;
    }
    if (seen_thread[h].batch != batch) {
        char name[64] = "";
        seen_thread[h].batch = batch;
        /* the process may exit while its events are still being read: remember its name */
        static struct { int pid; char name[20]; } known[1024];
        if (proc_name(pid, name, sizeof name) > 0) { name[15] = 0; known[pid % 1024].pid = pid; strcpy(known[pid % 1024].name, name); }
        else if (known[pid % 1024].pid == pid) strcpy(name, known[pid % 1024].name);
        name[15] = 0;
        for (char *s = name; *s; s++) if (*s == '\n' || *s == '\r') *s = ' ';
        if (name[0] && strcmp(name, seen_thread[h].name)) {
            strcpy(seen_thread[h].name, name);
            printf("N %llu %d %s\n", tid, pid, name);
        }
    }
    seen_thread[h].id = (unsigned)tid;
    return tid;
}
static void sched_event(const kd_buf *e) {
    unsigned c = e->cpuid & 255, id = e->debugid & ~3u;
    if (id == NEWTHREAD) {
        int h = set_find(e->a1, 1);
        if (h >= 0) set[h].pid = (int)e->a2;
    } else if (id == SW_SCHED || id == SW_HANDOFF) {
        switching[c].old_pri = e->a3; switching[c].new_pri = e->a4;
    } else if (id == MACH_DISPATCH) {            /* logged by the incoming thread, about the outgoing one */
        unsigned long long prev = thread_id(e->a1), next = thread_id(e->tid);
        if (e->a1 != e->tid)
            printf("S %llu %u %llu %llu %llu %llu %llu\n", e->ts * tb.numer / tb.denom, c, prev,
                   switching[c].old_pri, e->a3, next, switching[c].new_pri);
    } else if (id == MAKE_RUNNABLE) {
        unsigned long long waker = thread_id(e->tid), woken = thread_id(e->a1);
        printf("W %llu %u %llu %llu %llu\n", e->ts * tb.numer / tb.denom, c, waker, woken, e->a2);
    }
}
