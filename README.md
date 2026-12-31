# perf for macOS (Apple Silicon)

    perf record [-e EVENT,...] [-c PERIOD] [-g] [-o FILE] -- ./program
    perf report | annotate | script | evlist | diff     # real Linux perf 6.12, in Docker
    perf stat [-e EVENT,...] ./program
    perf list

## Install

    ./install.sh               # builds, installs `perf` to ~/.local/bin
    ./install.sh --uninstall

The first install asks for your password once. It puts a root-owned recorder in
`/Library/macperf` and adds `/etc/sudoers.d/macperf`, so recording never asks again.
Any program running as you can then sample your own processes.

## Limits
- Tested on M2 Max, macOS 26.5.1 only. Uses Apple's private kperf framework.
- User-space only. No kernel samples, no `-a`, `-C`, `-p`, `-F`.
- Apple system binaries (/bin, /usr/bin) cannot be recorded.
- `cache-misses` means L1 data load misses, not last-level misses.
- `cycles` samples show where time goes, but their total includes interrupt overhead.
  Use `stat -e cycles` for totals.
- `stat` without root events does not count child processes.
- No `top`, `trace`, `probe`, `sched`, `lock`, `mem`, `c2c`.
- Ctrl-C ends the target and keeps what was recorded. Forked and exec'd children are followed.
