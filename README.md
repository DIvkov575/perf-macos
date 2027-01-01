# perf for macOS (Apple Silicon)

The real Linux `perf` (v6.12), built as a native macOS binary, with a recorder written on
Apple's `kperf`. No virtual machine.

    ./install.sh               # builds and installs `perf` to ~/.local/bin
    ./install.sh --uninstall

    perf record [-e EVENTS -c PERIOD | -F HZ] [-g] [-p PID | -a] [-C CPUS] [-o FILE] [-- ./program]
    perf report | annotate | script | diff | evlist    # Linux perf's own code and screens
    perf stat ...                                      # Linux perf's own code, options and output
    perf top [-a] [-p PID] [-d SECONDS] [-F HZ] [-g] [-z] [--stdio]
    perf sched record [--] ./program
    perf sched latency | timehist | map | script | replay   # Linux perf's own code
    perf trace [-s] [-p PID] [-e NAMES] [-o FILE] [-- ./program]
    perf list

`record` with no `-e` samples `cpu-clock` at 4000 Hz. `tests/run.sh` checks the installed tool.

The first install asks for your password once. It puts a root-owned recorder in
`/Library/macperf` and adds `/etc/sudoers.d/macperf`, so recording never asks again.
Any program running as you can then sample your own processes, including ones already running.

## What is Linux perf and what is not
- Linux perf's own code: `report`, `annotate`, `script`, `diff`, `evlist`, `config`, `version`, `stat`, and every `sched` subcommand except `record`.
  For `stat`, `port/events.c` stands in for `perf_event_open`, on top of exact per-thread counting
  at every context switch. For `sched`, `sched record` writes macOS scheduler events as Linux's
  `sched:sched_switch`, `sched_wakeup` and `sched_stat_runtime` tracepoints (libtraceevent 1.8.7).
- Written for macOS, printing in Linux perf's layouts: `record`, `sched record`, `top`, `trace`,
  `list`. The layouts were copied from Linux perf's source; they have not been compared side by
  side with a Linux machine. Option names follow Linux. An option that is not implemented is an
  error.
- `trace` shows BSD system calls. macOS logs the first four arguments; any others show as `...`.
  Flags and pointers are numbers, not names. Paths are the ones the kernel looked up, which can
  differ from the text passed in when a symlink is involved.
- `top` samples without pause. Older samples lose 1/8 of their weight per refresh, as in Linux;
  `-z` shows only the latest interval. Keys: arrows, page up and down, `q`. It cannot annotate
  or zoom.

## Missing
- `lock`, `mem`, `c2c`, `kmem`, `kwork`, `timechart`, `kvm`, `probe`, `ftrace`, `inject`, `data`, `bench`, `test`.
- Kernel samples and stacks, tracepoints, context-switch and other kernel events.
- DWARF and LBR call graphs (frame pointers only).

## Limits
- Tested on M2 Max, macOS 26.5.1. Uses Apple's private kperf interface.
- `-p` and `-a` cover only your own processes. `trace` hides setuid children, except one that
  exits within about 10 ms. `stat` counts them, as a total only.
- Apple system binaries (/bin, /usr/bin) cannot be launched under `record`.
- Sampled time inside the kernel is shown as `[k]` at one unnamed address: macOS does not say
  where in the kernel it was. Functions without a symbol are shown as addresses.
- `cache-misses` means L1 data load misses, not last-level misses.
- Hardware `cycles` samples show where time goes, but their total includes interrupt overhead.
- `stat`: more hardware events than counters take turns, and Linux scales them and prints the
  share of time each was counted. `cycles` and `instructions` are always exact. One `-p`
  process at a time. Raw events are `rNNN` with the Apple event number. Hardware events other
  than cycles and instructions can only count user code; perf labels them `:u`, as on Linux. Do not run two `perf` measurements at once.
- `sched`: covers the whole machine, but only your processes are named. Others are `other`, with
  made-up thread numbers, as are processes that live under about 10 ms. Priorities are macOS's
  (higher is more urgent). A wakeup's `target_cpu` is -1: macOS does not log it.
- Symbols are cached in `~/.cache/macperf-symbols`.
- `port/compat` holds stand-ins for Linux headers. `elf.h` there is from glibc (LGPL).
  `perf` itself is GPLv2 and is fetched at build time.
