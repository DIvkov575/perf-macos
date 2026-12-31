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
for name in ["ftrace", "kallsyms", "list", "record", "stat", "top", "kvm", "inject", "mem", "data", "c2c", "daemon"]:
    edit("Build", "perf-y += builtin-%s.o\n" % name, "")
edit("Build", "perf-bench-y += builtin-bench.o\n", "")
edit("Build", "perf-bench-y += bench/\n", "perf-bench-y += stubs.o\n")
edit("Build", "perf-test-y += tests/\n", "perf-test-y += stubs-test.o\n")
edit("Build", "perf-test-y += arch/\n", "")
edit("Build", "perf-$(CONFIG_LIBELF) += builtin-probe.o\n", "")
shutil.copy(port + "/stubs.c", perf + "stubs.c")
open(perf + "stubs-test.c", "w").write("int perf_test_stub_unused;\n")

# user stacks arrive already unwound, so libunwind/libdw are not needed
edit("builtin-report.c", "if (dwarf_callchain_users) {", "if (0 && dwarf_callchain_users) {")
# macOS rejects destroying a never-initialised static mutex; harmless
edit("util/mutex.c", "CHECK_ERR(pthread_mutex_destroy(&mtx->lock));", "pthread_mutex_destroy(&mtx->lock);")
