/* Root half of `perf record`: runs the target as the user, samples on counter overflow,
 * writes one line per sample:  event pid tid time_ns pc [frames...]
 * Installed root-owned and runnable with `sudo -n`, so it trusts nothing from its caller:
 * the user comes from SUDO_UID, files are created with that user's rights, and only that
 * user's processes are recorded.
 * usage: rec OUTDIR [-g] (-e slot:selector:period,... | -F hz) [-p pid | -a] [-C cpu,...] [-- cmd args]
 * Output in OUTDIR: samples ("event pid tid time pc frames..."), maps.<pid>, comm.<pid>,
 * stat ("cycles instructions cpu_ns faults elapsed_ns"). */
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <grp.h>
#include <libproc.h>
#include <mach/vm_prot.h>
#include <sys/resource.h>
#include <mach/mach_time.h>
#include <pwd.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <unistd.h>

typedef struct { uint64_t ts, a1, a2, a3, a4, tid; uint32_t debugid, cpuid; uint64_t unused; } kd_buf;
typedef struct { unsigned type, v1, v2, v3, v4; } kd_reg;
typedef struct { int nkdbufs, nolog; unsigned flags; int nkdthreads, bufid; } kbufinfo;
#define ID(sub, code) ((37u << 24) | ((sub) << 16) | ((code) << 2))   /* DBG_PERF */
#define NBUF 1000000
#define MAXF 512
#define IMAGES "/Library/macperf/images.dylib"
static uid_t uid; static gid_t gid;
static int target_pid, all_procs, timer_mode; static uint64_t cpu_mask[4]; static int cpu_filter;
static volatile sig_atomic_t stop;
static void on_signal(int s) { (void)s; stop = 1; }
static int owned_by_user(int pid) {
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, pid};
    struct kinfo_proc kp; size_t n = sizeof kp;
    /* real, effective and saved user must all be the caller: no setuid processes */
    return !sysctl(mib, 4, &kp, &n, NULL, 0) && n && kp.kp_eproc.e_pcred.p_ruid == uid &&
           kp.kp_eproc.e_ucred.cr_uid == uid && kp.kp_eproc.e_pcred.p_svuid == uid && !(kp.kp_proc.p_flag & P_SUGID);
}

typedef struct { uint64_t tid, ts, pc, frames[MAXF]; int ev, pid, want, have, live, kernel; } pend;
static pend pends[1024];
static struct { uint64_t tid, ts, pc; int ev, pid, live, ustack, kernel; } cpu[256];
static FILE *out;
static const char *dir;
static long nsamples, fired[8], wakeups;
static int slot_ev[16];
static mach_timebase_info_data_t tb;

static void emit(pend *p) {
    if (!p->live) return;
    fprintf(out, "%d %d %llu %llu %llx", p->ev + (p->kernel ? 16 : 0), p->pid, p->tid, p->ts * tb.numer / tb.denom, p->pc);
    for (int i = 0; i < p->have && i < p->want; i++) fprintf(out, " %llx", p->frames[i]);
    fputc('\n', out);
    p->live = 0; nsamples++; fired[p->ev & 7]++;
}
static pend *slot(uint64_t tid) {
    for (unsigned i = 0, h = tid % 1024; i < 1024; i++, h = (h + 1) % 1024) {
        if (pends[h].tid == tid) return &pends[h];
        if (!pends[h].tid) { pends[h].tid = tid; return &pends[h]; }
    }
    pends[tid % 1024].live = 0; pends[tid % 1024].tid = tid;
    return &pends[tid % 1024];
}
/* A process we attached to never loaded images.dylib: list its mapped executables from outside. */
static void describe(int pid) {
    char p[1100], name[256] = "";
    if (setegid(gid) || seteuid(uid)) return;                 /* files are created as the user */
    proc_name(pid, name, sizeof name);
    snprintf(p, sizeof p, "%s/comm.%d", dir, pid);
    int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
    if (fd >= 0) { write(fd, name, strlen(name)); close(fd); }
    snprintf(p, sizeof p, "%s/maps.%d", dir, pid);
    if ((target_pid || all_procs) && (fd = open(p, O_WRONLY | O_APPEND | O_CREAT | O_NOFOLLOW, 0600)) >= 0) {
        struct proc_regionwithpathinfo r;
        for (uint64_t a = 0; proc_pidinfo(pid, PROC_PIDREGIONPATHINFO, a, &r, sizeof r) == sizeof r;
             a = r.prp_prinfo.pri_address + r.prp_prinfo.pri_size) {
            const char *path = r.prp_vip.vip_path;
            if (!(r.prp_prinfo.pri_protection & VM_PROT_EXECUTE) || !path[0] || r.prp_prinfo.pri_offset || strstr(path, "dyld_shared_cache")) continue;
            char line[1200];
            int n = snprintf(line, sizeof line, "%llx\t0\t%s\n", r.prp_prinfo.pri_address, path);
            write(fd, line, n);
        }
        close(fd);
    }
    seteuid(0); setegid(0);
}
static int tracked(int pid) {          /* may we record this process? */
    static int yes[4096]; static int n;
    for (int i = 0; i < n; i++) if (yes[i] == pid) return 1;
    if (target_pid && pid != target_pid) return 0;
    if (!target_pid && !all_procs) {                     /* launched: must have loaded images.dylib */
        char p[1024]; snprintf(p, sizeof p, "%s/maps.%d", dir, pid);
        if (access(p, F_OK)) return 0;
    }
    if (pid == getpid() || !owned_by_user(pid)) return 0;
    if (n < 4096) yes[n++] = pid;
    describe(pid);
    return 1;
}
static void handle(const kd_buf *e) {
    unsigned c = e->cpuid & 255, id = e->debugid & ~3u, fn = e->debugid & 3;
    if (id == ID(6, 0) && fn == 1) {                              /* overflow interrupt */
        unsigned counter = (e->a1 >> 32) & 0xffff;
        cpu[c].ustack = 0; cpu[c].kernel = 0;
        cpu[c].live = counter < 16; cpu[c].pid = -1;
        cpu[c].tid = e->tid; cpu[c].ts = e->ts; cpu[c].pc = e->a3; cpu[c].ev = slot_ev[counter & 15];
    } else if (timer_mode && id == ID(0, 0) && fn == 1) {          /* timer sample begins */
        cpu[c].live = 1; cpu[c].ustack = 0; cpu[c].pid = -1; cpu[c].tid = e->tid; cpu[c].ts = e->ts; cpu[c].pc = 0; cpu[c].ev = 0; cpu[c].kernel = 0;
    } else if (id == ID(2, 5) && cpu[c].live && cpu[c].tid == e->tid) {   /* kernel stack header */
        cpu[c].kernel = e->a2 > 0;
    } else if (id == ID(1, 1) && cpu[c].live && cpu[c].tid == e->tid) {   /* PERF_TI_DATA */
        cpu[c].pid = (int)e->a1;
    } else if (id == ID(0, 0) && fn == 2 && cpu[c].live && cpu[c].tid == e->tid) {  /* release kernels log no handler-end event */
        cpu[c].live = 0;
        int wanted = !cpu_filter || (cpu_mask[c / 64] >> (c % 64) & 1);
        if (!cpu[c].ustack && wanted && cpu[c].pid > 0 && tracked(cpu[c].pid)) {
            pend *p = slot(cpu[c].tid);
            emit(p);
            p->live = 1; p->ev = cpu[c].ev; p->pid = cpu[c].pid; p->ts = cpu[c].ts; p->pc = cpu[c].pc;
            p->want = p->have = 0; p->kernel = cpu[c].kernel;
        }
    } else if (id == ID(2, 6)) {                                  /* user stack header */
        cpu[c].ustack = 1;                       /* this block delivers a stack, it is not a new sample */
        pend *p = slot(e->tid);
        if (p->live) { p->want = e->a2 > MAXF ? MAXF : (int)e->a2; p->have = 0; if (!p->want) emit(p); }
    } else if (id == ID(2, 4)) {                                  /* user stack frames */
        pend *p = slot(e->tid);
        if (p->live && p->want) {
            uint64_t f[4] = {e->a1, e->a2, e->a3, e->a4};
            for (int i = 0; i < 4 && p->have < p->want; i++) p->frames[p->have++] = f[i];
            if (p->have >= p->want) emit(p);
        }
    }
}
static int kd(int op, int val, void *buf, size_t *len) {
    int mib[4] = {CTL_KERN, KERN_KDEBUG, op, val};
    return sysctl(mib, (op == KERN_KDSETBUF || op == KERN_KDENABLE) ? 4 : 3, buf, len, NULL, 0);
}
static void *fw;
#define FN(ret, name, ...) ret (*name)(__VA_ARGS__) = (ret (*)(__VA_ARGS__))dlsym(fw, #name)
#define CHECK(call) do { if (call) { fprintf(stderr, "perf: %s failed: %s\n", #call, strerror(errno)); goto done; } } while (0)

/* Counter settings outlive the process that made them: start and finish from nothing. */
static void clear_counters(void) {
    FN(int, kpc_set_config, uint32_t, uint64_t *);
    FN(int, kpc_set_period, uint32_t, uint64_t *);
    FN(int, kpc_set_actionid, uint32_t, uint32_t *);
    FN(int, kpc_set_counting, uint32_t);
    FN(int, kpc_set_thread_counting, uint32_t);
    FN(int, kpc_force_all_ctrs_set, int);
    FN(void, kperf_reset, void);
    uint64_t zero[32] = {0}; uint32_t none[32] = {0}; int off = 0;
    kperf_reset();
    kpc_force_all_ctrs_set(1);
    kpc_set_period(2, zero);
    kpc_set_actionid(2, none);
    kpc_set_config(2, zero);
    kpc_set_counting(0);
    kpc_set_thread_counting(0);
    kpc_force_all_ctrs_set(0);
    sysctlbyname("kperf.kdebug.action", NULL, NULL, &off, sizeof off);
    sysctlbyname("kperf.kdebug.filter", NULL, NULL, &off, 0);
}
#include "count.h"

static void sched_event(const kd_buf *e);
static void drain(kd_buf *buf, int *wrapped) {
    kbufinfo bi; size_t bl = sizeof bi;
    if (!kd(KERN_KDGETBUF, 0, &bi, &bl) && (bi.flags & 0x8)) (*wrapped)++;
    size_t len = NBUF * sizeof *buf;
    batch++;
    if (!kd(KERN_KDREADTR, 0, buf, &len)) for (size_t i = 0; i < len; i++) {
        if (scheduling) sched_event(&buf[i]); else count_event(&buf[i]);
    }
}

static int count_main(int argc, char **argv) {
    int i = 2, rc = 1, wrapped = 0;
    tracing = !strcmp(argv[1], "-trace");
    scheduling = !strcmp(argv[1], "-sched");
    if (scheduling) { all_procs = 1; tracing = 1; }          /* no counters, output as it happens */
    else if (i < argc && !strcmp(argv[i], "-a")) { all_procs = 1; i++; }
    else if (i + 1 < argc && !strcmp(argv[i], "-p")) { target_pid = atoi(argv[i + 1]); i += 2; }
    else return 2;
    if (!all_procs && (target_pid <= 0 || !owned_by_user(target_pid))) { fprintf(stderr, "perf: process %d does not exist or is not yours\n", target_pid); return 1; }
    static uint64_t cfg[GROUPS][32];
    int ngroups = 1;
    for (char *s = i < argc ? argv[i] : NULL; s && *s; ) {
        unsigned k; unsigned long long sel; int used = 0;
        if (sscanf(s, "%u:%llu%n", &k, &sel, &used) != 2 || k > 7) return 2;
        cfg[ngroups - 1][k] = sel | 0x20000;                          /* user mode */
        s += used;
        if (*s == ';') { if (++ngroups > GROUPS) return 2; s++; }
        else if (*s == ',') s++;
        else if (*s) return 2;
    }
    epochs[0].from = 0; epochs[0].to = UINT64_MAX;
    FN(int, kpc_force_all_ctrs_set, int);
    FN(int, kpc_set_config, uint32_t, uint64_t *);
    FN(int, kpc_set_counting, uint32_t);
    FN(int, kpc_set_thread_counting, uint32_t);
    FN(int, kperf_action_count_set, uint32_t);
    FN(int, kperf_action_count_get, uint32_t *);
    FN(int, kperf_action_samplers_set, uint32_t, uint32_t);
    FN(int, kperf_action_filter_set_by_pid, uint32_t, int32_t);
    FN(int, kperf_sample_set, uint32_t);
    FN(int, kperf_timer_count_set, uint32_t);
    FN(int, kperf_timer_count_get, uint32_t *);
    FN(int, kperf_timer_period_set, uint32_t, uint64_t);
    FN(int, kperf_timer_action_set, uint32_t, uint32_t);
    signal(SIGINT, SIG_IGN); signal(SIGQUIT, SIG_IGN); signal(SIGPIPE, SIG_IGN);
    signal(SIGTERM, on_signal); signal(SIGHUP, on_signal);
    kd_buf *buf = malloc(NBUF * sizeof *buf);
    clear_counters();
    uint32_t n = 0;
    if (!tracing) {                       /* system call tracing needs no counters */
    CHECK(kpc_force_all_ctrs_set(1));
    CHECK(kpc_set_config(2, cfg[0]));
    CHECK(kpc_set_counting(3));
    CHECK(kpc_set_thread_counting(3));
    CHECK(kperf_action_count_get(&n));
    if (n < 1) CHECK(kperf_action_count_set(1));
    CHECK(kperf_action_samplers_set(1, 1 << 5));       /* per-CPU counters only: idle is sampled too */
    CHECK(kperf_action_filter_set_by_pid(1, -1));
    struct __attribute__((packed)) { uint64_t types[2]; uint32_t ids[2]; } filter = {{0x44, 0}, {SW_SCHED, SW_HANDOFF}};
    CHECK(sysctlbyname("kperf.kdebug.filter", NULL, NULL, &filter, sizeof filter));
    int action = 1;
    CHECK(sysctlbyname("kperf.kdebug.action", NULL, NULL, &action, sizeof action));
    CHECK(kperf_timer_count_get(&n));
    if (n < 1) CHECK(kperf_timer_count_set(1));
    CHECK(kperf_timer_period_set(0, (ngroups > 1 ? 1000000ULL : 10000000ULL) * tb.denom / tb.numer));
    CHECK(kperf_timer_action_set(0, 1));
    }
    kd(KERN_KDREMOVE, 0, NULL, NULL);
    CHECK(kd(KERN_KDSETBUF, NBUF, NULL, NULL));
    CHECK(kd(KERN_KDSETUP, 0, NULL, NULL));
    kd_reg reg = {0x40000, 0x01000000, 0x26000000, 0, 0};
    size_t sz = sizeof reg;
    CHECK(kd(KERN_KDSETREG, 0, &reg, &sz));
    if (!tracing) CHECK(kperf_sample_set(1));
    CHECK(kd(KERN_KDENABLE, 1, NULL, NULL));
    /* threads that already exist; later ones arrive as NEWTHREAD events */
    kbufinfo bi; size_t bl = sizeof bi;
    CHECK(kd(KERN_KDGETBUF, 0, &bi, &bl));
    size_t mlen = (size_t)bi.nkdthreads * sizeof(kd_threadmap);
    kd_threadmap *map = malloc(mlen + 1);
    CHECK(kd(KERN_KDTHRMAP, 0, map, &mlen));
    for (size_t j = 0; (target_pid || scheduling) && j < mlen / sizeof *map; j++) if (scheduling || map[j].pid == target_pid) { int h = set_find(map[j].thread, 1); if (h >= 0) set[h].pid = map[j].pid; }
    free(map);
    uint64_t t0 = mach_absolute_time(), rotated = t0;
    printf("READY\n"); fflush(stdout);
    while (!stop) {
        struct pollfd p = {0, POLLIN, 0};
        int asked = poll(&p, 1, ngroups > 1 ? 2 : 10) > 0;
        drain(buf, &wrapped);
        if (tracing) fflush(stdout);
        if (ngroups > 1 && (mach_absolute_time() - rotated) * tb.numer / tb.denom >= 8000000) {
            int next = (epochs[epoch % EPOCHS].group + 1) % ngroups;
            epochs[epoch % EPOCHS].to = mach_absolute_time();
            kpc_set_config(2, cfg[next]);
            rotated = mach_absolute_time();
            epoch++;
            epochs[epoch % EPOCHS].group = next;
            epochs[epoch % EPOCHS].from = rotated;
            epochs[epoch % EPOCHS].to = UINT64_MAX;
        }
        if (!asked) continue;
        char line[64];
        ssize_t got = read(0, line, sizeof line);
        if (got <= 0) {
            if (tracing) { drain(buf, &wrapped); printf("W %d\n", wrapped); fflush(stdout); }
            break;
        }
        usleep(20000);                      /* let the next timer tick close running slices */
        drain(buf, &wrapped);
        printf("T %llu %d\n", (mach_absolute_time() - t0) * tb.numer / tb.denom, wrapped);
        for (int c = 0; c < 256; c++) {
            if (!pc[c].primed) continue;
            printf("C %d", c);
            for (int v = 0; v < V_N; v++) printf(" %llu", total[c][v]);
            printf("\n");
        }
        printf("END\n"); fflush(stdout);
    }
    rc = 0;
done:
    kd(KERN_KDENABLE, 0, NULL, NULL);
    kperf_sample_set(0);
    clear_counters();
    kd(KERN_KDREMOVE, 0, NULL, NULL);
    return rc;
}

int main(int argc, char **argv) {
    const char *su = getenv("SUDO_UID"), *sg = getenv("SUDO_GID");
    uid = su ? (uid_t)atoi(su) : 0; gid = sg ? (gid_t)atoi(sg) : 0;
    struct passwd *pw = getpwuid(uid);
    if (geteuid() || !uid || !pw) { fprintf(stderr, "perf: recorder must be started with sudo by a normal user\n"); return 1; }
    if (argc < 2 || (argc < 3 && strcmp(argv[1], "-sched"))) return 2;
    if (initgroups(pw->pw_name, gid)) { perror("initgroups"); return 1; }
    mach_timebase_info(&tb);
    fw = dlopen("/System/Library/PrivateFrameworks/kperf.framework/kperf", RTLD_LAZY);
    if (!fw) { fprintf(stderr, "perf: %s\n", dlerror()); return 1; }
    if (!strcmp(argv[1], "-count") || !strcmp(argv[1], "-trace") || !strcmp(argv[1], "-sched")) return count_main(argc, argv);
    dir = argv[1];
    struct stat ds;
    if (dir[0] != '/' || lstat(dir, &ds) || !S_ISDIR(ds.st_mode) || ds.st_uid != uid) { fprintf(stderr, "perf: bad work directory\n"); return 1; }

    int stacks = 0, rc = 1, wrapped = 0, ev = 0, i = 2; unsigned long hz = 0;
    uint64_t cfg[32] = {0}, per[32] = {0}; uint32_t act[32] = {0};
    char **cmd = NULL;
    for (; i < argc; i++) {
        if (!strcmp(argv[i], "--")) { if (i + 1 < argc) cmd = argv + i + 1; break; }
        else if (!strcmp(argv[i], "-g")) stacks = 1;
        else if (!strcmp(argv[i], "-a")) all_procs = 1;
        else if (!strcmp(argv[i], "-p") && i + 1 < argc) target_pid = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-F") && i + 1 < argc) hz = strtoul(argv[++i], NULL, 10);
        else if (!strcmp(argv[i], "-C") && i + 1 < argc) {
            for (char *s = strtok(argv[++i], ","); s; s = strtok(NULL, ",")) { unsigned c = atoi(s); if (c < 256) cpu_mask[c / 64] |= 1ULL << (c % 64); }
            cpu_filter = 1;
        } else if (!strcmp(argv[i], "-e") && i + 1 < argc) {
            for (char *s = strtok(argv[++i], ","); s; s = strtok(NULL, ","), ev++) {
                unsigned k; unsigned long long sel, period;
                if (sscanf(s, "%u:%llu:%llu", &k, &sel, &period) != 3 || k > 7 || ev > 7 || period < 1000) return 2;
                cfg[k] = sel | 0x20000; per[k] = period; act[k] = 1; slot_ev[k + 2] = ev;
            }
        } else return 2;
    }
    timer_mode = hz != 0 && !ev;        /* with events, -F adjusts their periods instead */
    if ((!ev && !hz) || hz > 20000) { fprintf(stderr, "perf: need events, or a frequency up to 20000 Hz\n"); return 2; }
    if (target_pid && !owned_by_user(target_pid)) { fprintf(stderr, "perf: process %d does not exist or is not yours\n", target_pid); return 1; }
    if (!cmd && !target_pid && !all_procs) return 2;
    FN(int, kpc_force_all_ctrs_set, int);
    FN(int, kpc_set_config, uint32_t, uint64_t *);
    FN(int, kpc_set_counting, uint32_t);
    FN(int, kpc_set_thread_counting, uint32_t);
    FN(int, kpc_set_period, uint32_t, uint64_t *);
    FN(int, kpc_set_actionid, uint32_t, uint32_t *);
    FN(int, kperf_action_count_set, uint32_t);
    FN(int, kperf_action_count_get, uint32_t *);
    FN(int, kperf_action_samplers_set, uint32_t, uint32_t);
    FN(int, kperf_action_filter_set_by_pid, uint32_t, int32_t);
    FN(int, kperf_sample_set, uint32_t);
    FN(int, kperf_timer_count_set, uint32_t);
    FN(int, kperf_timer_count_get, uint32_t *);
    FN(int, kperf_timer_period_set, uint32_t, uint64_t);
    FN(int, kperf_timer_action_set, uint32_t, uint32_t);

    char path[1024]; snprintf(path, sizeof path, "%s/samples", dir);
    if (setegid(gid) || seteuid(uid)) return 1;          /* create the file as the user */
    int ofd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
    if (seteuid(0) || setegid(0)) return 1;
    out = ofd < 0 ? NULL : fdopen(ofd, "w");
    if (!out) { perror(path); return 1; }
    int go[2]; if (pipe(go)) return 1;
    pid_t child = cmd ? fork() : -1;
    if (!child) {
        char c; close(go[1]);
        if (read(go[0], &c, 1) != 1) _exit(1);
        if (setgid(gid) || initgroups(pw->pw_name, gid) || setuid(uid) || getuid() != uid || geteuid() != uid) { perror("perf: drop privileges"); _exit(126); }
        char envp[1100]; snprintf(envp, sizeof envp, "%s/env", dir);   /* caller's environment, read as the user */
        FILE *ef = fopen(envp, "r");
        if (ef) {
            char *line = NULL; size_t cap = 0;
            extern char **environ; static char *none[] = {NULL}; environ = none;
            while (getdelim(&line, &cap, 0, ef) > 0) { char *eq = strchr(line, '='); if (eq) { *eq = 0; setenv(line, eq + 1, 1); } }
            fclose(ef);
        }
        setenv("MACPERF_DIR", dir, 1);
        if (!target_pid && !all_procs) setenv("DYLD_INSERT_LIBRARIES", IMAGES, 1);
        execvp(cmd[0], cmd);
        perror(cmd[0]); _exit(127);
    }
    close(go[0]);
    /* Ctrl-C ends a launched command; without one it ends the recording */
    signal(SIGINT, cmd ? SIG_IGN : on_signal);
    signal(SIGTERM, on_signal); signal(SIGHUP, on_signal); signal(SIGQUIT, on_signal); signal(SIGPIPE, SIG_IGN);
    kd_buf *buf = malloc(NBUF * sizeof *buf);
    clear_counters();
    CHECK(kpc_force_all_ctrs_set(1));
    if (ev) {
        CHECK(kpc_set_config(2, cfg));
        CHECK(kpc_set_period(2, per));      /* must precede set_counting or the old period is used */
        CHECK(kpc_set_counting(2));
        CHECK(kpc_set_thread_counting(2));
    }
    uint32_t nact = 0;
    CHECK(kperf_action_count_get(&nact));
    if (nact < 1) CHECK(kperf_action_count_set(1));
    CHECK(kperf_action_samplers_set(1, 1 | (stacks || timer_mode ? 8 : 0) | (timer_mode ? 4 : 0)));   /* a timer sample has no other PC */
    CHECK(kperf_action_filter_set_by_pid(1, -1));
    if (ev) CHECK(kpc_set_actionid(2, act));
    else {
        uint32_t nt = 0;
        CHECK(kperf_timer_count_get(&nt));
        if (nt < 1) CHECK(kperf_timer_count_set(1));
        CHECK(kperf_timer_period_set(0, 1000000000ULL * tb.denom / tb.numer / hz));
        CHECK(kperf_timer_action_set(0, 1));
    }
    kd(KERN_KDREMOVE, 0, NULL, NULL);
    CHECK(kd(KERN_KDSETBUF, NBUF, NULL, NULL));
    CHECK(kd(KERN_KDSETUP, 0, NULL, NULL));
    kd_reg reg = {0x40000 /* range */, ID(0, 0), ID(0xff, 0x3fff), 0, 0};
    size_t sz = sizeof reg;
    CHECK(kd(KERN_KDSETREG, 0, &reg, &sz));
    CHECK(kperf_sample_set(1));
    CHECK(kd(KERN_KDENABLE, 1, NULL, NULL));
    struct rusage_info_v4 before = {0}, after = {0}; struct rusage ru = {0};
    if (target_pid) proc_pid_rusage(target_pid, RUSAGE_INFO_V4, (rusage_info_t *)&before);
    uint64_t t0 = mach_absolute_time(), tuned = t0;
    if (cmd) write(go[1], "g", 1);
    for (int fin = 0, st; !fin || fin++ < 3;) {          /* two extra drains after the end */
        if (!fin && cmd) {
            siginfo_t si = {0};
            if (!waitid(P_PID, child, &si, WEXITED | WNOWAIT | WNOHANG) && si.si_pid == child) {
                if (!target_pid) proc_pid_rusage(child, RUSAGE_INFO_V4, (rusage_info_t *)&after);
                wait4(child, &st, 0, &ru);
                fin = 1; rc = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
            }
        }
        if (!fin && (stop || (!cmd && target_pid && kill(target_pid, 0)))) {
            if (cmd) kill(child, SIGKILL); else { fin = 1; rc = 0; }
        }
        if (fin == 1 && target_pid) proc_pid_rusage(target_pid, RUSAGE_INFO_V4, (rusage_info_t *)&after);
        usleep(20000);
        kbufinfo bi; size_t bl = sizeof bi;
        if (!kd(KERN_KDGETBUF, 0, &bi, &bl) && (bi.flags & 0x8)) wrapped++;
        size_t len = NBUF * sizeof *buf;
        CHECK(kd(KERN_KDREADTR, 0, buf, &len));
        long before_drain = nsamples;
        for (size_t i = 0; i < len; i++) handle(&buf[i]);
        if (nsamples > before_drain) { wakeups++; fflush(out); }       /* `perf top` reads along */
        uint64_t now = mach_absolute_time(), window = (now - tuned) * tb.numer / tb.denom;
        if (ev && hz && window > 100000000) {                    /* steer each event towards -F */
            int changed = 0;
            for (int k = 0; k < 8; k++) {
                if (!act[k]) continue;
                int e = slot_ev[k + 2];
                double ratio = (double)fired[e] / ((double)window / 1e9 * hz);
                fired[e] = 0;
                if (ratio > 0.8 && ratio < 1.25) continue;
                ratio = ratio > 16 ? 16 : ratio < 1.0 / 16 ? 1.0 / 16 : ratio;
                uint64_t next = (uint64_t)((double)per[k] * ratio);
                if (next < 1000) next = 1000;
                if (next != per[k]) { per[k] = next; changed = 1; }
            }
            if (changed) {                       /* new periods only take effect across a restart */
                kpc_set_counting(0);
                len = NBUF * sizeof *buf;        /* samples still buffered belong to the old period */
                CHECK(kd(KERN_KDREADTR, 0, buf, &len));
                for (size_t i = 0; i < len; i++) handle(&buf[i]);
                for (int i = 0; i < 1024; i++) emit(&pends[i]);
                kpc_set_period(2, per);
                kpc_set_counting(2);
                for (int k = 0; k < 8; k++) if (act[k]) fprintf(out, "P %d %llu\n", slot_ev[k + 2], per[k]);
            }
            tuned = now;
        }
    }
    for (int i = 0; i < 1024; i++) emit(&pends[i]);
    uint64_t elapsed = (mach_absolute_time() - t0) * tb.numer / tb.denom;
    snprintf(path, sizeof path, "%s/stat", dir);
    if (!setegid(gid) && !seteuid(uid)) {
        int sfd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
        if (sfd >= 0) {
            dprintf(sfd, "%llu %llu %llu %ld %llu %ld\n", after.ri_cycles - before.ri_cycles, after.ri_instructions - before.ri_instructions,
                    (after.ri_user_time + after.ri_system_time - before.ri_user_time - before.ri_system_time) * tb.numer / tb.denom,
                    ru.ru_minflt + ru.ru_majflt, elapsed, wakeups);
            close(sfd);
        }
        seteuid(0); setegid(0);
    }
    if (wrapped) fprintf(stderr, "perf: WARNING: trace buffer wrapped, samples were lost. Use a larger -c.\n");
done:
    kd(KERN_KDENABLE, 0, NULL, NULL);
    kperf_sample_set(0);
    clear_counters();
    kd(KERN_KDREMOVE, 0, NULL, NULL);
    close(go[1]);
    fclose(out);
    return rc;
}
