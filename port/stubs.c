/* Commands that are not the Linux implementation in this port. record, stat and list are
 * handed to the macOS front end, which sits next to this binary. */
#include <libgen.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#define BINUTILS "/opt/homebrew/opt/binutils/bin"
#include "builtin.h"
#include "util/record.h"
#include "util/stat.h"
#include "util/util.h"
#include <subcmd/parse-options.h>

/* normally provided by builtin-record.c and builtin-stat.c */
static struct option no_record_options[] = { OPT_END() };
struct option *record_options = no_record_options;
void test_attr__init(void) {}
void test_attr__open(struct perf_event_attr *attr, pid_t pid, struct perf_cpu cpu, int fd, int group_fd, unsigned long flags) {
    (void)attr; (void)pid; (void)cpu; (void)fd; (void)group_fd; (void)flags;
}

/* perf disassembles and looks up source lines with GNU objdump and addr2line */
static char *original_path;
__attribute__((constructor)) static void add_binutils_to_path(void) {
    const char *old = getenv("PATH");
    char *joined = NULL;
    original_path = strdup(old ? old : "/usr/bin:/bin");
    asprintf(&joined, "%s:%s", BINUTILS, original_path);
    setenv("PATH", joined, 1);
    free(joined);
}
static int native(int argc, const char **argv) {
    setenv("PATH", original_path, 1);      /* the profiled program sees your PATH */
    char self[PATH_MAX], real[PATH_MAX], tool[PATH_MAX + 32];
    uint32_t n = sizeof self;
    if (_NSGetExecutablePath(self, &n) || !realpath(self, real)) return 1;
    snprintf(tool, sizeof tool, "%s/perf-mac", dirname(real));
    char **a = calloc(argc + 2, sizeof *a);
    a[0] = tool;
    for (int i = 0; i < argc; i++) a[i + 1] = (char *)argv[i];
    execv(tool, a);
    perror(tool);
    return 1;
}
int cmd_record(int argc, const char **argv) { return native(argc, argv); }
int cmd_list(int argc, const char **argv) { return native(argc, argv); }
int cmd_top(int argc, const char **argv) { return native(argc, argv); }
int cmd_trace(int argc, const char **argv) { return native(argc, argv); }
/* `perf sched record ...`: builtin-sched.c passes the words after "sched" */
int macperf_sched_record(int argc, const char **argv) {
    const char **a = calloc(argc + 2, sizeof *a);
    a[0] = "sched";
    for (int i = 0; i < argc; i++) a[i + 1] = argv[i];
    return native(argc + 1, a);
}
static int no(const char **argv) {
    fprintf(stderr, "perf: '%s' needs Linux kernel features and is not available on macOS\n", argv[0]);
    return 1;
}
#define NO(f) int f(int argc, const char **argv) { (void)argc; return no(argv); }

NO(cmd_ftrace) NO(cmd_kallsyms) NO(cmd_kvm) NO(cmd_inject) NO(cmd_mem)
NO(cmd_data) NO(cmd_kmem) NO(cmd_kwork) NO(cmd_lock) NO(cmd_timechart) NO(cmd_c2c) NO(cmd_daemon) NO(cmd_bench) NO(cmd_test) NO(cmd_probe)

/* generated together with Linux's `trace`, which is not built */
static const char *no_errno_names(int err) { (void)err; return "?"; }
typedef const char *arch_syscalls__strerrno_t(int err);
arch_syscalls__strerrno_t *arch_syscalls__strerrno_function(const char *arch) { (void)arch; return no_errno_names; }

/* events.c runs "perf-mac assign" through this */
char *macperf_front_end(void) {
    static char path[2048];
    uint32_t size = sizeof path - 16;
    char real[2048];
    if (_NSGetExecutablePath(path, &size) || !realpath(path, real)) return "perf-mac";
    snprintf(path, sizeof path, "%s", real);
    char *slash = strrchr(path, '/');
    strcpy(slash ? slash + 1 : path, "perf-mac");
    return path;
}
