/* The part of Linux's perf_event_open that `perf stat` needs (counting only), on top of the
 * root helper's counting mode. Linux perf code runs unchanged above this. */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <linux/perf_event.h>

#define HELPER "/Library/macperf/rec"
/* as in src/count.h */
#define GROUPS 8
#define MAXNAMES (8 * GROUPS)
enum { V_CYCLES, V_INSTR, V_CFG0, V_TIME = V_CFG0 + 8 * GROUPS, V_SWITCH, V_MIGRATE, V_FAULT, V_RUN0, V_N = V_RUN0 + GROUPS };

struct event { int used, value, cpu, pid; const char *hw; uint64_t raw; uint64_t read_format, id; };
static struct event events[4096];
static int target, system_wide, running, dead;
static pid_t helper;
static FILE *to_helper, *from_helper;
static uint64_t totals[256][V_N], elapsed, fetched_at;
static char names[MAXNAMES][64];
static int slots[MAXNAMES], nnames, ngroups;     /* slot = group * 8 + counter */

/* attr -> column of the helper's totals, or a CPU event that needs a counter */
static int classify(const struct perf_event_attr *a, struct event *e) {
    static const char *const hardware[] = { [PERF_COUNT_HW_CACHE_MISSES] = "cache-misses",
        [PERF_COUNT_HW_BRANCH_INSTRUCTIONS] = "branches", [PERF_COUNT_HW_BRANCH_MISSES] = "branch-misses" };
    static const char *const cache[3][2] = {
        [PERF_COUNT_HW_CACHE_L1D] = { "L1-dcache-load-misses", "L1-dcache-store-misses" },
        [PERF_COUNT_HW_CACHE_L1I] = { "L1-icache-load-misses", NULL },
    };
    uint64_t c = a->config & 0xffffffff;
    if (a->type == PERF_TYPE_SOFTWARE) {
        switch (c) {
        case PERF_COUNT_SW_CPU_CLOCK: case PERF_COUNT_SW_TASK_CLOCK: e->value = V_TIME; return 0;
        case PERF_COUNT_SW_PAGE_FAULTS: e->value = V_FAULT; return 0;
        case PERF_COUNT_SW_CONTEXT_SWITCHES: e->value = V_SWITCH; return 0;
        case PERF_COUNT_SW_CPU_MIGRATIONS: e->value = V_MIGRATE; return 0;
        case PERF_COUNT_SW_DUMMY: e->value = -1; return 0;
        }
        return -1;
    }
    if (a->type == PERF_TYPE_HARDWARE) {
        /* the two fixed counters count user and kernel; user alone takes a configurable one */
        if (c == PERF_COUNT_HW_CPU_CYCLES) { e->value = a->exclude_kernel ? V_CFG0 : V_CYCLES; e->hw = a->exclude_kernel ? "CORE_ACTIVE_CYCLE" : NULL; return 0; }
        if (c == PERF_COUNT_HW_INSTRUCTIONS) { e->value = a->exclude_kernel ? V_CFG0 : V_INSTR; e->hw = a->exclude_kernel ? "INST_ALL" : NULL; return 0; }
        if (c < sizeof hardware / sizeof *hardware && hardware[c]) { e->value = V_CFG0; e->hw = hardware[c]; return 0; }
        return -1;
    }
    if (a->type == PERF_TYPE_HW_CACHE) {
        unsigned id = c & 0xff, op = (c >> 8) & 0xff, result = (c >> 16) & 0xff;
        if (result != PERF_COUNT_HW_CACHE_RESULT_MISS || op > 1) return -1;
        e->value = V_CFG0;
        if (id <= PERF_COUNT_HW_CACHE_L1I) e->hw = cache[id][op];
        else if (id == PERF_COUNT_HW_CACHE_DTLB && !op) e->hw = "dTLB-load-misses";
        else if (id == PERF_COUNT_HW_CACHE_ITLB && !op) e->hw = "iTLB-load-misses";
        return e->hw ? 0 : -1;
    }
    if (a->type == PERF_TYPE_RAW) { e->value = V_CFG0; e->raw = c; return 0; }   /* rNNN: Apple event number */
    return -1;
}

static int event_name(const struct event *e, char *out, size_t n) {
    /* one name per hardware event, or asking twice would take two counters */
    if (!e->hw && (e->raw == 0x8c || e->raw == 0x02)) return snprintf(out, n, "%s", e->raw == 0x8c ? "INST_ALL" : "CORE_ACTIVE_CYCLE");
    if (e->hw) return snprintf(out, n, "%s", e->hw);
    return snprintf(out, n, "r%llx", (unsigned long long)e->raw);
}

static long macperf_open(struct perf_event_attr *attr, int pid, int cpu) {
    struct event e = { .used = 1, .cpu = cpu, .read_format = attr->read_format };
    if (classify(attr, &e) || (attr->read_format & PERF_FORMAT_GROUP)) { errno = ENOENT; return -1; }
    if (e.value == V_CFG0) {
        /* macOS lets configurable counters count user code only. EACCES is what Linux says
         * when kernel counting is not allowed: perf then retries as "event:u" and says so. */
        if (attr->exclude_user) { errno = ENOENT; return -1; }
        if (!attr->exclude_kernel) { errno = EACCES; return -1; }
    }
    if (attr->sample_period) { errno = EOPNOTSUPP; return -1; }        /* sampling is perf-mac's job */
    for (int i = 0; pid > 0 && i < 4096; i++)
        if (events[i].used && events[i].pid > 0 && events[i].pid != pid) {
            fprintf(stderr, "perf: only one process can be counted at a time\n");
            exit(1);
        }
    e.pid = pid;
    int fd = open("/dev/null", O_RDONLY | O_CLOEXEC);
    if (fd < 0 || fd >= 4096) { errno = EMFILE; return -1; }
    static uint64_t ids;
    e.id = ++ids;
    events[fd] = e;
    if (pid > 0) { target = pid; system_wide = 0; }
    else if (pid == -1 && cpu >= 0) system_wide = 1;
    return fd;
}

long macperf_syscall(long n, ...) {
    va_list ap;
    va_start(ap, n);
    if (n == 241 /* __NR_perf_event_open */) {
        struct perf_event_attr *attr = va_arg(ap, struct perf_event_attr *);
        int pid = va_arg(ap, int), cpu = va_arg(ap, int);
        va_end(ap);
        return macperf_open(attr, pid, cpu);
    }
    va_end(ap);
    errno = ENOSYS;          /* Linux system call numbers mean nothing to XNU */
    return -1;
}

/* Ask perf-mac (which reads the CPU's event database) to place the events on counters. */
static int assign_counters(char *spec, size_t n) {
    char cmd[8192];
    extern char *macperf_front_end(void);
    int len = snprintf(cmd, sizeof cmd, "'%s' assign", macperf_front_end());
    for (int i = 0; i < nnames; i++) len += snprintf(cmd + len, sizeof cmd - len, " '%s'", names[i]);
    /* perf stat's SIGCHLD handler would take this helper's exit for the program's */
    struct sigaction ignore = { .sa_handler = SIG_DFL }, old;
    sigaction(SIGCHLD, &ignore, &old);
    FILE *p = popen(cmd, "r");
    if (p && !fgets(spec, (int)n, p)) spec[0] = 0;
    int status = p ? pclose(p) : -1;
    sigaction(SIGCHLD, &old, NULL);
    if (status || !spec[0]) return -1;
    spec[strcspn(spec, "\n")] = 0;
    /* "group:counter:selector,..." becomes the helper's "counter:selector,...;..." */
    char helper_spec[2048];
    int used = 0, last = 0;
    char *s = spec;
    ngroups = 1;
    for (int i = 0; i < nnames; i++) {
        int group, slot; unsigned long long selector;
        if (!s || sscanf(s, "%d:%d:%llu", &group, &slot, &selector) != 3) return -1;
        slots[i] = group * 8 + slot;
        if (group + 1 > ngroups) ngroups = group + 1;
        s = strchr(s, ',');
        if (s) s++;
    }
    for (last = 0; last < ngroups; last++) {
        s = spec;
        if (last) used += snprintf(helper_spec + used, sizeof helper_spec - used, ";");
        for (int i = 0, first = 1; i < nnames; i++) {
            int group, slot; unsigned long long selector;
            sscanf(s, "%d:%d:%llu", &group, &slot, &selector);
            if (group == last) { used += snprintf(helper_spec + used, sizeof helper_spec - used, "%s%d:%llu", first ? "" : ",", slot, selector); first = 0; }
            s = strchr(s, ',');
            if (s) s++;
        }
    }
    snprintf(spec, n, "%s", helper_spec);
    return 0;
}

int macperf_start(void) {
    if (running || dead) return running ? 0 : -1;
    nnames = 0;
    int any = 0;
    for (int fd = 0; fd < 4096; fd++) {
        struct event *e = &events[fd];
        if (!e->used) continue;
        any = 1;
        if (e->value != V_CFG0 && !e->hw && !e->raw) continue;
        if (!e->hw && !e->raw) continue;
        char name[64];
        event_name(e, name, sizeof name);
        int i = 0;
        while (i < nnames && strcmp(names[i], name)) i++;
        if (i == nnames) {
            if (nnames == MAXNAMES) { fprintf(stderr, "perf: too many hardware events\n"); exit(1); }
            strcpy(names[nnames++], name);
        }
    }
    if (!any) return 0;
    char spec[2048] = "", pidarg[16];
    if (nnames && assign_counters(spec, sizeof spec)) { fprintf(stderr, "perf: cannot place these events on the counters\n"); exit(1); }
    int in[2], out[2];
    if (pipe(in) || pipe(out)) return -1;
    helper = fork();
    if (!helper) {
        dup2(in[0], 0); dup2(out[1], 1);
        close(in[0]); close(in[1]); close(out[0]); close(out[1]);
        snprintf(pidarg, sizeof pidarg, "%d", target);
        if (system_wide) execl("/usr/bin/sudo", "sudo", "-n", HELPER, "-count", "-a", spec, (char *)NULL);
        else execl("/usr/bin/sudo", "sudo", "-n", HELPER, "-count", "-p", pidarg, spec, (char *)NULL);
        _exit(127);
    }
    close(in[0]); close(out[1]);
    fcntl(in[1], F_SETFD, FD_CLOEXEC); fcntl(out[0], F_SETFD, FD_CLOEXEC);
    to_helper = fdopen(in[1], "w");
    from_helper = fdopen(out[0], "r");
    char line[64];
    if (!fgets(line, sizeof line, from_helper) || strncmp(line, "READY", 5)) {
        fprintf(stderr, "perf: counting could not start (is the recorder installed? run install.sh)\n");
        dead = 1;
        exit(1);
    }
    signal(SIGPIPE, SIG_IGN);
    running = 1;
    return 0;
}

static uint64_t now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000ull + t.tv_nsec / 1000000; }

static void fetch(void) {
    static int warned;
    if (!running || (fetched_at && now_ms() - fetched_at < 30)) return;
    fputs("r\n", to_helper);
    fflush(to_helper);
    char line[4096];
    while (fgets(line, sizeof line, from_helper) && strncmp(line, "END", 3)) {
        char *s = line + 2, *end;
        if (line[0] == 'T') {
            elapsed = strtoull(s, &end, 10);
            if (strtol(end, NULL, 10) && !warned++) fprintf(stderr, "perf: WARNING: trace buffer wrapped, counts are low\n");
        } else if (line[0] == 'C') {
            unsigned c = (unsigned)strtoul(s, &end, 10);
            for (int v = 0; c < 256 && v < V_N; v++) totals[c][v] = strtoull(end, &end, 10);
        }
    }
    fetched_at = now_ms();
}

/* -> bytes written, or -1 if fd is not one of ours */
int macperf_read(int fd, void *buf, size_t size) {
    if (fd < 0 || fd >= 4096 || !events[fd].used) return -1;
    struct event *e = &events[fd];
    fetch();
    int column = e->value, running_column = V_TIME;
    if (e->hw || e->raw) {
        char name[64];
        event_name(e, name, sizeof name);
        column = -1;
        int group = 0;
        for (int i = 0; i < nnames; i++) if (!strcmp(names[i], name)) { column = V_CFG0 + slots[i]; group = slots[i] / 8; }
        running_column = V_RUN0 + group;
    }
    uint64_t v = 0, out[5];
    for (int c = 0; column >= 0 && c < 256; c++) if (e->cpu < 0 || e->cpu == c) v += totals[c][column];
    uint64_t enabled = elapsed, running = elapsed;
    if (ngroups > 1) {          /* the share of the followed threads' time this event was counted */
        enabled = running = 0;
        for (int c = 0; c < 256; c++) if (e->cpu < 0 || e->cpu == c) { enabled += totals[c][V_TIME]; running += totals[c][running_column]; }
    }
    int n = 0;
    out[n++] = v;
    if (e->read_format & PERF_FORMAT_TOTAL_TIME_ENABLED) out[n++] = enabled;
    if (e->read_format & PERF_FORMAT_TOTAL_TIME_RUNNING) out[n++] = running;
    if (e->read_format & PERF_FORMAT_ID) out[n++] = e->id;
    if (e->read_format & PERF_FORMAT_LOST) out[n++] = 0;
    memset(buf, 0, size);
    memcpy(buf, out, (size_t)n * 8 < size ? (size_t)n * 8 : size);
    return (int)size;
}

int macperf_ioctl(int fd, unsigned long request) {
    if (fd < 0 || fd >= 4096 || !events[fd].used) return -1;
    if (request == PERF_EVENT_IOC_ENABLE) return macperf_start();
    if (request == PERF_EVENT_IOC_DISABLE) { fetched_at = 0; fetch(); running = 0; }
    return 0;
}

void macperf_close(int fd) {
    if (fd >= 0 && fd < 4096) events[fd].used = 0;
}
