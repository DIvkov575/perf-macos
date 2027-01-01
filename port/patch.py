"""Edits applied to a pristine Linux v6.12 tools/perf. usage: patch.py LINUX_DIR PORT_DIR"""
import shutil
import sys

src, port = sys.argv[1], sys.argv[2]
perf = src + "/tools/perf/"


def edit(path, old, new):
    text = open(perf + path).read()
    assert old in text, "patch no longer applies: %s: %r" % (path, old)
    open(perf + path, "w").write(text.replace(old, new, 1))


# commands replaced by the macOS front end, or needing Linux kernel features
for name in ["ftrace", "kallsyms", "list", "record", "top", "kvm", "inject", "mem", "data", "c2c", "daemon"]:
    edit("Build", "perf-y += builtin-%s.o\n" % name, "")
edit("Build", "perf-bench-y += builtin-bench.o\n", "")
# tracepoint commands: only sched has its events emulated
for name in ["kmem", "kwork", "lock", "timechart"]:
    edit("Build", "perf-$(CONFIG_LIBTRACEEVENT) += builtin-%s.o\n" % name, "")
edit("Build", "  perf-$(CONFIG_TRACE) += builtin-trace.o\n", "")
edit("Build", "  perf-$(CONFIG_TRACE) += trace/beauty/\n", "")
edit("Build", "perf-bench-y += bench/\n", "perf-bench-y += stubs.o\n")
edit("Build", "perf-test-y += tests/\n", "perf-test-y += stubs-test.o\n")
edit("Build", "perf-test-y += arch/\n", "")
edit("Build", "perf-$(CONFIG_LIBELF) += builtin-probe.o\n", "")
shutil.copy(port + "/stubs.c", perf + "stubs.c")
shutil.copy(port + "/events.c", perf + "events.c")
edit("Build", "perf-bench-y += stubs.o\n", "perf-bench-y += stubs.o\nperf-bench-y += events.o\n")
open(perf + "stubs-test.c", "w").write("int perf_test_stub_unused;\n")

# user stacks arrive already unwound, so libunwind/libdw are not needed
edit("builtin-report.c", "if (dwarf_callchain_users) {", "if (0 && dwarf_callchain_users) {")
# macOS rejects destroying a never-initialised static mutex; harmless
edit("util/mutex.c", "CHECK_ERR(pthread_mutex_destroy(&mtx->lock));", "pthread_mutex_destroy(&mtx->lock);")

# perf stat: counters are served by events.c
lib = src + "/tools/lib/perf/evsel.c"
text = open(lib).read()
for old, new in [
    ("static int\nsys_perf_event_open(", "int macperf_read(int fd, void *buf, size_t size);\nint macperf_ioctl(int fd, unsigned long request);\nvoid macperf_close(int fd);\n\nstatic int\nsys_perf_event_open("),
    ("\t\t\tclose(*fd);\n", "\t\t\tmacperf_close(*fd);\n\t\t\tclose(*fd);\n"),
    ("if (readn(*fd, buf.values, size) <= 0)", "if (macperf_read(*fd, buf.values, size) <= 0)"),
    ("return ioctl(*fd, ioc, arg);", "return macperf_ioctl(*fd, ioc);"),
]:
    assert old in text, "patch no longer applies: lib/perf/evsel.c: %r" % old
    text = text.replace(old, new, 1)
open(lib, "w").write(text)
edit("util/evlist.c", "int evlist__start_workload(struct evlist *evlist)\n{\n",
     "int macperf_start(void);\nint evlist__start_workload(struct evlist *evlist)\n{\n\tif (evlist->workload.cork_fd > 0 && macperf_start())\n\t\treturn -1;\n")
# there is no /proc: a process is one entry, the helper follows its threads
edit("util/thread_map.c", "\tsprintf(name, \"/proc/%d/task\", pid);",
     "\tif (kill(pid, 0))\n\t\treturn NULL;\n\tthreads = thread_map__alloc(1);\n\tif (threads) {\n\t\tperf_thread_map__set_pid(threads, 0, pid);\n\t\tthreads->nr = 1;\n\t\trefcount_set(&threads->refcnt, 1);\n\t}\n\treturn threads;\n\tsprintf(name, \"/proc/%d/task\", pid);")
edit("util/thread_map.c", "#include <stdio.h>", "#include <signal.h>\n#include <stdio.h>")

# perf stat -p LIST: one entry per process (the helper follows its threads)
path = perf + "util/thread_map.c"
text = open(path).read()
a = text.index('static struct perf_thread_map *thread_map__new_by_pid_str(')
b = text.index('out:\n\tstrlist__delete(slist);', a)
body = text[a:b]
x = body.index('\t\tsprintf(name, "/proc/%d/task", pid);')
y = body.rindex('\t}')
body = body[:x] + """\t\tif (kill(pid, 0))
\t\t\tgoto out_free_threads;
\t\tnt = perf_thread_map__realloc(threads, total_tasks + 1);
\t\tif (nt == NULL)
\t\t\tgoto out_free_threads;
\t\tthreads = nt;
\t\tperf_thread_map__set_pid(threads, j++, pid);
\t\tthreads->nr = ++total_tasks;
""" + body[y:]
end = text.index('\n}\n', b) + 3
tail = text[b:end]
tail = tail[:tail.index('out_free_namelist:')] + tail[tail.index('out_free_threads:'):]
open(path, "w").write(text[:a] + body + tail + text[end:])
edit("util/cpumap.c", "static void set_max_cpu_num(void)\n{\n", "static void set_max_cpu_num(void)\n{\n\tif (sysconf(_SC_NPROCESSORS_CONF) > 0) {\n\t\tmax_cpu_num.cpu = max_present_cpu_num.cpu = sysconf(_SC_NPROCESSORS_CONF);\n\t\treturn;\n\t}\n")

# no /sys: declare the one core PMU, or hardware events given with -e are silently dropped
edit("util/pmus.c", "\tfd = perf_pmu__event_source_devices_fd();\n\tif (fd < 0)\n\t\treturn;\n",
     "\tfd = perf_pmu__event_source_devices_fd();\n\tif (fd < 0) {\n\t\tif (list_empty(&core_pmus))\n\t\t\tperf_pmu__create_placeholder_core_pmu(&core_pmus);\n\t\tread_sysfs_core_pmus = read_sysfs_all_pmus = true;\n\t\treturn;\n\t}\n")

# CPU topology without /sys: one socket, one die, and each CPU is its own core
edit("util/cpumap.c", "static int cpu__get_topology_int(int cpu, const char *name, int *value)\n{\n",
     "static int cpu__get_topology_int(int cpu, const char *name, int *value)\n{\n\t*value = !strcmp(name, \"core_id\") ? cpu : 0;\n\treturn 0;\n")
# no CPU ID register access: say so quietly instead of warning
edit("arch/arm64/util/header.c", "char *get_cpuid_str(struct perf_pmu *pmu)\n{\n", "char *get_cpuid_str(struct perf_pmu *pmu)\n{\n\treturn strdup(\"0x0000000061000000\");\n")

edit("arch/arm64/util/Build", "perf-util-$(CONFIG_LIBTRACEEVENT) += kvm-stat.o\n", "")

# trace: system calls, implemented by perf-mac
edit("perf.c", "\t{ \"kvm\",\tcmd_kvm,\t0 },\n", "\t{ \"kvm\",\tcmd_kvm,\t0 },\n\t{ \"trace\",\tcmd_trace,\t0 },\n")
edit("perf.c", "defined(HAVE_LIBTRACEEVENT) && (defined(HAVE_LIBAUDIT_SUPPORT)", "0 && (defined(HAVE_LIBAUDIT_SUPPORT)")
edit("perf.c", "\tif (strstarts(cmd, \"trace\")) {", "\tif (0 && strstarts(cmd, \"trace\")) {")

# sched: record is ours; latency, map, timehist, script and replay are Linux's
edit("builtin-sched.c", "\tif (!strcmp(argv[0], \"script\")) {", "\tif (strlen(argv[0]) > 2 && strstarts(\"record\", argv[0])) {\n\t\treturn macperf_sched_record(argc, argv);\n\t} else if (!strcmp(argv[0], \"script\")) {")
edit("builtin-sched.c", "#include \"builtin.h\"\n", "#include \"builtin.h\"\nint macperf_sched_record(int argc, const char **argv);\n#include \"mac-sem.h\"\n")
shutil.copy(port + "/mac-sem.h", perf + "mac-sem.h")
