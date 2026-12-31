/* Can macOS sample every N hardware events? Run as root: sudo ./pmitest [miss|miss-spec|branch] [period]
 * Forks a child that runs known functions, samples it on counter overflow, and
 * prints which function each sample landed in. Same address space, so dladdr works. */
#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <unistd.h>

/* from xnu bsd/sys/kdebug_private.h */
typedef struct { uint64_t ts, a1, a2, a3, a4, tid; uint32_t debugid, cpuid; uint64_t unused; } kd_buf;
typedef struct { unsigned type, v1, v2, v3, v4; } kd_reg;
#define KD_RANGETYPE 0x40000
#define ID(cls, sub, code) (((cls) << 24) | ((sub) << 16) | ((code) << 2))
#define PMI_ID (ID(37, 6, 0) | 1)   /* PERF_KPC_HNDLR | DBG_FUNC_START */
#define NBUF 1000000

/* ---- workload ---- */
#define N (1u << 23)
volatile uint64_t sink;
__attribute__((noinline)) void cache_missing(const uint32_t *next) {
    uint32_t i = 0; for (long k = 0; k < 20000000; k++) i = next[i]; sink = i;
}
__attribute__((noinline)) void cache_friendly(void) {
    volatile uint32_t a[512] = {0};
    for (long k = 0; k < 400000000; k++) a[k & 511]++;
}
__attribute__((noinline)) void branchy(void) {
    uint64_t x = 88172645463325252ull, s = 0;
    for (long k = 0; k < 100000000; k++) {
        x ^= x << 13; x ^= x >> 7; x ^= x << 17;          /* unpredictable bit */
        if (x & 1) __asm__ volatile("add %0, %0, #1" : "+r"(s));
        else       __asm__ volatile("eor %0, %0, #7" : "+r"(s));
    }
    sink = s;
}
static void workload(void) {
    uint32_t *next = malloc(N * sizeof *next);
    for (uint32_t i = 0; i < N; i++) next[i] = i;
    for (uint32_t i = N - 1; i > 0; i--) {          /* Sattolo: one big cycle */
        uint32_t j = arc4random_uniform(i), t = next[i]; next[i] = next[j]; next[j] = t;
    }
    cache_missing(next);
    cache_friendly();
    branchy();
    free(next);
}

/* ---- kperf / kpc ---- */
static void *fw;
#define FN(ret, name, ...) ret (*name)(__VA_ARGS__) = (ret (*)(__VA_ARGS__))dlsym(fw, #name)
#define CHECK(call) do { if (call) { fprintf(stderr, "FAILED: %s (errno %d %s)\n", #call, errno, strerror(errno)); goto out; } } while (0)

static int kd(int op, int val, void *buf, size_t *len) {
    int mib[4] = {CTL_KERN, KERN_KDEBUG, op, val};
    u_int n = (op == KERN_KDSETBUF || op == KERN_KDENABLE) ? 4 : 3;
    return sysctl(mib, n, buf, len, NULL, 0);
}

int main(int argc, char **argv) {
    int branch = argc > 1 && !strcmp(argv[1], "branch");
    int spec = argc > 1 && !strcmp(argv[1], "miss-spec");
    uint64_t event = branch ? 0xcb /* BRANCH_MISPRED_NONSPEC */
                   : spec ? 0xa3 /* L1D_CACHE_MISS_LD */ : 0xbf /* L1D_CACHE_MISS_LD_NONSPEC */;
    uint64_t period = argc > 2 ? strtoull(argv[2], NULL, 10) : branch ? 2000 : 10000;
    if (geteuid()) { fprintf(stderr, "needs root: sudo %s\n", argv[0]); return 1; }
    fw = dlopen("/System/Library/PrivateFrameworks/kperf.framework/kperf", RTLD_LAZY);
    if (!fw) { fprintf(stderr, "%s\n", dlerror()); return 1; }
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

    int go[2], info[2], rc = 1;
    if (pipe(go) || pipe(info)) { perror("pipe"); return 1; }
    pid_t child = fork();
    if (!child) {
        uint64_t tid; pthread_threadid_np(NULL, &tid); write(info[1], &tid, sizeof tid);
        char c; if (read(go[0], &c, 1) != 1) _exit(1);
        workload(); _exit(0);
    }
    uint64_t tid; if (read(info[0], &tid, sizeof tid) != sizeof tid) return 1;
    signal(SIGINT, SIG_IGN);

    /* counter 5 is configurable slot 3; counters 5-7 capture the PC in hardware */
    uint64_t cfg[32] = {0}, per[32] = {0}; uint32_t act[32] = {0};
    cfg[3] = event | 0x20000 /* count EL0 (user) */; per[3] = period; act[3] = 1;
    kd_buf *buf = malloc(NBUF * sizeof *buf);

    CHECK(kpc_force_all_ctrs_set(1));
    CHECK(kpc_set_config(2 /* configurable */, cfg));
    /* MUST precede kpc_set_counting, or the whole run uses the previous session's period */
    CHECK(kpc_set_period(2, per));
    CHECK(kpc_set_counting(2));
    CHECK(kpc_set_thread_counting(2));
    uint32_t nact = 0;                               /* the kernel only lets this grow */
    CHECK(kperf_action_count_get(&nact));
    if (nact < 1) CHECK(kperf_action_count_set(1));
    CHECK(kperf_action_samplers_set(1, (1 << 0) | (1 << 3) /* thread info, user stack */));
    CHECK(kperf_action_filter_set_by_pid(1, child));
    CHECK(kpc_set_actionid(2, act));
    kd(KERN_KDREMOVE, 0, NULL, NULL);
    CHECK(kd(KERN_KDSETBUF, NBUF, NULL, NULL));
    CHECK(kd(KERN_KDSETUP, 0, NULL, NULL));
    kd_reg reg = {KD_RANGETYPE, ID(37, 0, 0), ID(37, 0xff, 0x3fff), 0, 0};
    size_t sz = sizeof reg;
    CHECK(kd(KERN_KDSETREG, 0, &reg, &sz));
    CHECK(kperf_sample_set(1));
    CHECK(kd(KERN_KDENABLE, 1, NULL, NULL));

    struct { const char *name; long n; } hit[64]; int nhit = 0;
    long total = 0, captured = 0, stacks = 0;
    write(go[1], "g", 1);
    for (int done = 0; !done;) {
        int st; if (waitpid(child, &st, WNOHANG) == child) done = 1;
        usleep(50000);
        size_t len = NBUF * sizeof *buf;
        CHECK(kd(KERN_KDREADTR, 0, buf, &len));
        for (size_t i = 0; i < len; i++) {          /* len is now an event count */
            if (buf[i].tid != tid) continue;
            if (buf[i].debugid == (ID(37, 2, 6))) stacks++;   /* PERF_CS_UHDR */
            if (buf[i].debugid != PMI_ID) continue;
            total++;
            if ((buf[i].a1 >> 48) & 0x08 /* KPC_CAPTURED_PC */) captured++;
            Dl_info d; const char *name = "?";
            if (dladdr((void *)(uintptr_t)buf[i].a3, &d) && d.dli_sname) name = d.dli_sname;
            int j = 0; while (j < nhit && strcmp(hit[j].name, name)) j++;
            if (j == nhit) { if (nhit == 64) continue; hit[nhit].name = name; hit[nhit++].n = 0; }
            hit[j].n++;
        }
    }
    printf("\nevent=%s period=%llu samples=%ld hw_captured_pc=%ld user_stacks=%ld\n",
           branch ? "branch-mispredict" : spec ? "L1D-load-miss-speculative" : "L1D-load-miss", period, total, captured, stacks);
    for (int j = 0; j < nhit; j++)
        printf("  %6.2f%%  %8ld  %s\n", total ? 100.0 * hit[j].n / total : 0, hit[j].n, hit[j].name);
    const char *want = branch ? "branchy" : "cache_missing";
    long got = 0;
    for (int j = 0; j < nhit; j++) if (!strcmp(hit[j].name, want)) got = hit[j].n;
    int sampled = total >= 100 && got * 100 >= total * 60;
    printf("record -e/-c: %s (%s has %ld of %ld samples, need 60%% and 100 samples)\n",
           sampled ? "PASS" : "FAIL", want, got, total);
    printf("record -g:    %s (%ld user stacks)\n", stacks * 2 >= total && stacks ? "PASS" : "FAIL", stacks);
    printf("exact PC:     %s (%ld of %ld captured by hardware)\n", captured * 2 >= total && total ? "PASS" : "FAIL", captured, total);
    rc = sampled ? 0 : 1;
out:
    kd(KERN_KDENABLE, 0, NULL, NULL);
    kperf_sample_set(0);
    kpc_set_counting(0);
    kpc_set_thread_counting(0);
    kperf_reset();
    kpc_force_all_ctrs_set(0);
    kd(KERN_KDREMOVE, 0, NULL, NULL);
    kill(child, SIGKILL);
    return rc;
}
