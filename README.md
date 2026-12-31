# perf for macOS (Apple Silicon)

The real Linux `perf` (v6.12), built as a native macOS binary, with a recorder written on
Apple's `kperf`. No virtual machine.

    ./install.sh               # builds and installs `perf` to ~/.local/bin
    ./install.sh --uninstall

    perf record [-e EVENTS -c PERIOD | -F HZ] [-g] [-p PID | -a] [-C CPUS] [-o FILE] [-- ./program]
    perf report | annotate | script | diff | evlist    # Linux perf's own code and screens
    perf stat [-e EVENTS] [-d] [-r N] [-p PID | -a] [-x SEP] [-o FILE] [-- ./program]
    perf top [-p PID] [-d SECONDS] [-g]
    perf list

`record` with no `-e` samples `cpu-clock` at 4000 Hz. `tests/run.sh` checks the installed tool.

The first install asks for your password once. It puts a root-owned recorder in
`/Library/macperf` and adds `/etc/sudoers.d/macperf`, so recording never asks again.
Any program running as you can then sample your own processes, including ones already running.

## What is Linux perf and what is not
- Linux perf, unchanged in behaviour: `report`, `annotate`, `script`, `diff`, `evlist`, `config`, `version`.
- Written for macOS: `record`, `stat`, `top`, `list`. Option names follow Linux. An option that
  is not implemented is an error. `top` is a refreshing text view, not Linux's screen.

## Missing
- `trace`, `sched`, `lock`, `mem`, `c2c`, `kmem`, `kvm`, `probe`, `ftrace`, `inject`, `data`, `bench`, `test`.
- Kernel samples and stacks, tracepoints, context-switch and other kernel events.
- DWARF and LBR call graphs (frame pointers only).
- `-F` with hardware events (use `-c`), and more than 8 hardware events at once.

## Limits
- Tested on M2 Max, macOS 26.5.1. Uses Apple's private kperf interface.
- `-p` and `-a` cover only your own processes.
- Apple system binaries (/bin, /usr/bin) cannot be launched under `record`.
- `cache-misses` means L1 data load misses, not last-level misses.
- Hardware `cycles` samples show where time goes, but their total includes interrupt overhead.
- `stat` counts `cycles`, `instructions`, `task-clock` and `page-faults` exactly, for the one
  process only. Other events are counted in steps of one period and include child processes.
- Symbols are cached in `~/.cache/macperf-symbols`.
- `port/compat` holds stand-ins for Linux headers. `elf.h` there is from glibc (LGPL).
  `perf` itself is GPLv2 and is fetched at build time.
