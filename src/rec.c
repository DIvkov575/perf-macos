/* Root half of `perf record`: runs the target as the user, samples on counter overflow,
 * writes one line per sample:  event pid tid time_ns pc [frames...]
 * Installed root-owned and runnable with `sudo -n`, so it trusts nothing from its caller:
 * the user comes from SUDO_UID, files are created with that user's rights, and only that
 * user's processes are recorded.
 * usage: rec OUTDIR STACKS slot:selector:period[,...] -- cmd args   */
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <grp.h>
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
static volatile sig_atomic_t stop;
static void on_signal(int s) { (void)s; stop = 1; }
static int owned_by_user(int pid) {
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, pid};
    struct kinfo_proc kp; size_t n = sizeof kp;
    return !sysctl(mib, 4, &kp, &n, NULL, 0) && n && kp.kp_eproc.e_pcred.p_ruid == uid;
}

typedef struct { uint64_t tid, ts, pc, frames[MAXF]; int ev, pid, want, have, live; } pend;
static pend pends[1024];
static struct { uint64_t tid, ts, pc; int ev, pid, live; } cpu[256];
static FILE *out;
static const char *dir;
static long nsamples;
static int slot_ev[16];
static mach_timebase_info_data_t tb;

static void emit(pend *p) {
    if (!p->live) return;
    fprintf(out, "%d %d %llu %llu %llx", p->ev, p->pid, p->tid, p->ts * tb.numer / tb.denom, p->pc);
    for (int i = 0; i < p->have && i < p->want; i++) fprintf(out, " %llx", p->frames[i]);
    fputc('\n', out);
    p->live = 0; nsamples++;
}
static pend *slot(uint64_t tid) {
    for (unsigned i = 0, h = tid % 1024; i < 1024; i++, h = (h + 1) % 1024) {
        if (pends[h].tid == tid) return &pends[h];
        if (!pends[h].tid) { pends[h].tid = tid; return &pends[h]; }
    }
    pends[tid % 1024].live = 0; pends[tid % 1024].tid = tid;
    return &pends[tid % 1024];
}
static int tracked(int pid) {          /* did this process load our image logger? */
    static int yes[4096]; static int n;
    for (int i = 0; i < n; i++) if (yes[i] == pid) return 1;
    char p[1024]; snprintf(p, sizeof p, "%s/maps.%d", dir, pid);
    if (access(p, F_OK) || !owned_by_user(pid)) return 0;
    if (n < 4096) yes[n++] = pid;
    return 1;
}
static void handle(const kd_buf *e) {
    unsigned c = e->cpuid & 255, id = e->debugid & ~3u, fn = e->debugid & 3;
    if (id == ID(6, 0) && fn == 1) {                              /* overflow interrupt */
        unsigned counter = (e->a1 >> 32) & 0xffff;
        cpu[c].live = counter < 16; cpu[c].pid = -1;
        cpu[c].tid = e->tid; cpu[c].ts = e->ts; cpu[c].pc = e->a3; cpu[c].ev = slot_ev[counter & 15];
    } else if (id == ID(1, 1) && cpu[c].live && cpu[c].tid == e->tid) {   /* PERF_TI_DATA */
        cpu[c].pid = (int)e->a1;
    } else if (id == ID(0, 0) && fn == 2 && cpu[c].live && cpu[c].tid == e->tid) {  /* release kernels log no handler-end event */
        cpu[c].live = 0;
        if (cpu[c].pid > 0 && tracked(cpu[c].pid)) {
            pend *p = slot(cpu[c].tid);
            emit(p);
            p->live = 1; p->ev = cpu[c].ev; p->pid = cpu[c].pid; p->ts = cpu[c].ts; p->pc = cpu[c].pc;
            p->want = p->have = 0;
        }
    } else if (id == ID(2, 6)) {                                  /* user stack header */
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

int main(int argc, char **argv) {
    if (argc < 6 || strcmp(argv[4], "--")) return 2;
    const char *su = getenv("SUDO_UID"), *sg = getenv("SUDO_GID");
    uid = su ? (uid_t)atoi(su) : 0; gid = sg ? (gid_t)atoi(sg) : 0;
    struct passwd *pw = getpwuid(uid);
    if (geteuid() || !uid || !pw) { fprintf(stderr, "perf: recorder must be started with sudo by a normal user\n"); return 1; }
    dir = argv[1];
    struct stat ds;
    if (dir[0] != '/' || lstat(dir, &ds) || !S_ISDIR(ds.st_mode) || ds.st_uid != uid) { fprintf(stderr, "perf: bad work directory\n"); return 1; }
    if (initgroups(pw->pw_name, gid)) { perror("initgroups"); return 1; }
    int stacks = atoi(argv[2]), rc = 1, wrapped = 0;
    uint64_t cfg[32] = {0}, per[32] = {0}; uint32_t act[32] = {0};
    int ev = 0;
    for (char *s = strtok(argv[3], ","); s; s = strtok(NULL, ","), ev++) {
        unsigned k; unsigned long long sel, period;
        if (sscanf(s, "%u:%llu:%llu", &k, &sel, &period) != 3 || k > 7 || ev > 7 || period < 1000) return 2;
        cfg[k] = sel | 0x20000; per[k] = period; act[k] = 1; slot_ev[k + 2] = ev;
    }
    mach_timebase_info(&tb);
    fw = dlopen("/System/Library/PrivateFrameworks/kperf.framework/kperf", RTLD_LAZY);
    if (!fw) { fprintf(stderr, "perf: %s\n", dlerror()); return 1; }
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
    FN(int, kperf_reset, void);

    char path[1024]; snprintf(path, sizeof path, "%s/samples", dir);
    if (setegid(gid) || seteuid(uid)) return 1;          /* create the file as the user */
    int ofd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
    if (seteuid(0) || setegid(0)) return 1;
    out = ofd < 0 ? NULL : fdopen(ofd, "w");
    if (!out) { perror(path); return 1; }
    int go[2]; if (pipe(go)) return 1;
    pid_t child = fork();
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
        setenv("DYLD_INSERT_LIBRARIES", IMAGES, 1);
        execvp(argv[5], argv + 5);
        perror(argv[5]); _exit(127);
    }
    close(go[0]);
    signal(SIGINT, SIG_IGN);                 /* Ctrl-C ends the target; we then finish normally */
    signal(SIGTERM, on_signal); signal(SIGHUP, on_signal); signal(SIGQUIT, on_signal); signal(SIGPIPE, SIG_IGN);
    kd_buf *buf = malloc(NBUF * sizeof *buf);
    CHECK(kpc_force_all_ctrs_set(1));
    CHECK(kpc_set_config(2, cfg));
    CHECK(kpc_set_period(2, per));          /* must precede set_counting or the old period is used */
    CHECK(kpc_set_counting(2));
    CHECK(kpc_set_thread_counting(2));
    uint32_t nact = 0;
    CHECK(kperf_action_count_get(&nact));
    if (nact < 1) CHECK(kperf_action_count_set(1));
    CHECK(kperf_action_samplers_set(1, 1 | (stacks ? 8 : 0)));
    CHECK(kperf_action_filter_set_by_pid(1, -1));
    CHECK(kpc_set_actionid(2, act));
    kd(KERN_KDREMOVE, 0, NULL, NULL);
    CHECK(kd(KERN_KDSETBUF, NBUF, NULL, NULL));
    CHECK(kd(KERN_KDSETUP, 0, NULL, NULL));
    kd_reg reg = {0x40000 /* range */, ID(0, 0), ID(0xff, 0x3fff), 0, 0};
    size_t sz = sizeof reg;
    CHECK(kd(KERN_KDSETREG, 0, &reg, &sz));
    CHECK(kperf_sample_set(1));
    CHECK(kd(KERN_KDENABLE, 1, NULL, NULL));
    write(go[1], "g", 1);
    for (int fin = 0, st; !fin || fin++ < 3;) {          /* two extra drains after exit */
        if (!fin && waitpid(child, &st, WNOHANG) == child) {
            fin = 1; rc = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
        }
        usleep(20000);
        if (stop && !fin) kill(child, SIGKILL);
        kbufinfo bi; size_t bl = sizeof bi;
        if (!kd(KERN_KDGETBUF, 0, &bi, &bl) && (bi.flags & 0x8)) wrapped++;
        size_t len = NBUF * sizeof *buf;
        CHECK(kd(KERN_KDREADTR, 0, buf, &len));
        for (size_t i = 0; i < len; i++) handle(&buf[i]);
    }
    for (int i = 0; i < 1024; i++) emit(&pends[i]);
    if (wrapped) fprintf(stderr, "perf: WARNING: trace buffer wrapped, samples were lost. Use a larger -c.\n");
    fprintf(stderr, "[ perf record: %ld samples ]\n", nsamples);
done:
    kd(KERN_KDENABLE, 0, NULL, NULL);
    kperf_sample_set(0);
    kpc_set_counting(0);
    kpc_set_thread_counting(0);
    kperf_reset();
    kpc_force_all_ctrs_set(0);
    kd(KERN_KDREMOVE, 0, NULL, NULL);
    close(go[1]);
    fclose(out);
    return rc;
}
