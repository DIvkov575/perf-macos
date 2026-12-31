# perf for macOS (Apple Silicon)

The real Linux `perf` (v6.12), built as a native macOS binary, with a recorder written on
Apple's `kperf`. No virtual machine.

    ./install.sh               # builds and installs `perf` to ~/.local/bin
    ./install.sh --uninstall

    perf record [-e EVENT,...] [-c PERIOD] [-g] [-o FILE] -- ./program
    perf report | annotate | script | diff | evlist    # Linux perf's own code and screens
    perf stat [-e EVENT,...] ./program
    perf list

The first install asks for your password once. It puts a root-owned recorder in
`/Library/macperf` and adds `/etc/sudoers.d/macperf`, so recording never asks again.
Any program running as you can then sample your own processes.

## What is Linux perf and what is not
- Linux perf, unchanged in behaviour: `report`, `annotate`, `script`, `diff`, `evlist`, `config`, `version`.
- Written for macOS, with fewer options and different output: `record`, `stat`, `list`.

## Limits
- Tested on M2 Max, macOS 26.5.1. Uses Apple's private kperf interface.
- User space only. No kernel samples, no `-a`, `-C`, `-p`, `-F`.
- Apple system binaries (/bin, /usr/bin) cannot be recorded.
- `cache-misses` means L1 data load misses, not last-level misses.
- `cycles` samples show where time goes, but their total includes interrupt overhead.
- `stat` without cache or branch events does not count child processes.
- No `top`, `trace`, `probe`, `sched`, `lock`, `mem`, `c2c`.
- `port/compat` holds stand-ins for Linux headers. `elf.h` there is from glibc (LGPL).
  `perf` itself is GPLv2 and is fetched at build time.
