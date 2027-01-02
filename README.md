# perf for macOS: what is missing or unfaithful

Compared with Linux perf v6.12. The comparison is against Linux's source and documentation, not
a running Linux machine. Tested only on an M2 Max with macOS 26.5.1. Install: `./install.sh`.

`report`, `annotate`, `script`, `diff`, `evlist`, `stat` and `sched` (except `sched record`) are
Linux's code. `record`, `sched record`, `top`, `trace` and `list` are rewrites.

## Missing commands
`lock`, `kmem`, `kwork`, `timechart`, `mem`, `c2c`, `kvm`, `probe`, `ftrace`, `inject`, `data`,
`bench`, `test`, `kallsyms`, `daemon`.

## All commands
- No kernel symbols, kernel call stacks, tracepoints (other than the three `sched` ones) or probes.
- No DWARF or LBR call graphs. Frame pointers only.
- Configurable counters count user code only, so most events are marked `:u`. `:k` does not work.
- Only your own processes can be targeted. Apple's binaries in /bin and /usr/bin cannot be
  launched under `record`.
- Do not run two measurements at once.

## record
- The default event is `cycles:u`, not `cycles`: time in the kernel is not sampled. Sampling the
  counter that includes the kernel crashed macOS (kernel panic), because macOS uses it itself.
  Use `-e cpu-clock` to see kernel time.
- `-F` with hardware events, the default included, is approximate: the period is adjusted every
  100 ms, so a core going from idle to busy gets a burst. Each sample carries its true weight.
- No precise sampling (`:P`, `:p`). Samples can land a few instructions late.
- `cpu-clock` shows kernel time as `[k]` at one unnamed address.
- The caller of a leaf function is added from the link register, only when the function makes no
  call and saves no frame.
- Options not implemented: `--filter` `--exclude-perf` `-t` `--tid` `-u` `--uid` `-r` `--realtime` `--no-buffering` `-i` `--no-inherit` `--strict-freq` `-m` `--mmap-pages` `-v` `--verbose` `-s` `--stat` `-d` `--data` `--phys-data` `--data-page-size` `--code-page-size` `-T` `--timestamp` `-P` `--period` `--sample-cpu` `--sample-identifier` `-n` `--no-samples` `-R` `--raw-samples` `-B` `--no-buildid` `-N` `--no-buildid-cache` `-G` `--cgroup` `-b` `--branch-any` `-j` `--branch-filter` `-W` `--weight` `--namespaces` `--all-cgroups` `--transaction` `--per-thread` `-D` `--delay` `-I` `--intr-regs` `--user-regs` `--running-time` `-k` `--clockid` `-S` `--snapshot` `--aux-sample` `--proc-map-timeout` `--switch-events` `--vmlinux` `--buildid-all` `--buildid-mmap` `--aio` `--affinity` `--mmap-flush` `-z` `--compression-level` `--all-kernel` `--all-user` `--kernel-callchains` `--user-callchains` `--timestamp-filename` `--timestamp-boundary` `--switch-output` `--switch-output-event` `--switch-max-files` `--dry-run` `--synth` `--tail-synthesize` `--overwrite` `--kcore` `--max-size` `--num-thread-synthesize` `--pfm-events` `--control` `--threads` `--debuginfod` `--off-cpu` `--setup-filter`

## top
- The default event is `cpu-clock`, not `cycles`. No `-e`.
- A rewrite of the screen: no annotate, zoom, filter or help. Keys are arrows, page up/down, `q`.
- It rebuilds the report once per refresh from the samples so far.
- Options not implemented: `-c` `--count` `-C` `--cpu` `-e` `--event` `--filter` `-E` `--entries` `-f` `--count-filter` `--group-sort-idx` `-i` `--inherit` `-k` `--vmlinux` `--ignore-vmlinux` `--kallsyms` `-m` `--mmap-pages` `-t` `--tid` `-u` `--uid` `-r` `--realtime` `--sym-annotate` `-K` `--hide_kernel_symbols` `-U` `--hide_user_symbols` `--demangle-kernel` `-D` `--dump-symtab` `-v` `--verbose` `-s` `--sort` `--fields` `--show-nr-samples` `--show-total-period` `--dsos` `--comms` `--symbols` `-M` `--disassembler-style` `--addr2line` `--objdump` `--prefix` `--prefix-strip` `--source` `--asm-raw` `--call-graph` `--children` `--max-stack` `--ignore-callees` `--percent-limit` `--percentage` `-w` `--column-widths` `--proc-map-timeout` `-b` `--branch-any` `-j` `--branch-filter` `--branch-history` `--raw-trace` `-H` `--hierarchy` `--overwrite` `--force` `--num-thread-synthesize` `--namespaces` `-G` `--cgroup` `--all-cgroups` `--switch-on` `--switch-off` `--show-on-off-events` `--stitch-lbr` `--pfm-events`

## trace
- BSD system calls only. No Mach traps, page faults or other events.
- Only the first 4 arguments are logged; the rest show as `...`.
- Flags and pointers are numbers, not names. Zero arguments are left out.
- Paths are the ones the kernel looked up, which can differ from the text passed in (symlinks).
- A very short program can show `?` or its parent's name.
- Options not implemented: `-a` `--all-cpus` `--event` `--filter` `-D` `--delay` `-t` `--tid` `-u` `--uid` `-G` `--cgroup` `--filter-pids` `-v` `--verbose` `--no-inherit` `-m` `--mmap-pages` `-C` `--cpu` `--duration` `--sched` `--failure` `-i` `--input` `-T` `--time` `--comm` `-S` `--with-summary` `--errno-summary` `--tool_stats` `-f` `--force` `-F` `--pf` `--syscalls` `--call-graph` `--kernel-syscall-graph` `--max-events` `--switch-on` `--switch-off` `--show-on-off-events` `--max-stack` `--min-stack` `--print-sample` `--proc-map-timeout` `--sort-events` `--libtraceevent_print` `--map-dump`

## stat (Linux's code, emulated counters)
- Event groups (`-e '{a,b}'`) do not work.
- `-p` takes one process at a time.
- `cycles:u` and `instructions:u` use a different counter from `cycles` and `instructions`.
- More events than counters take turns and are scaled estimates, as on Linux.
- Events by name: only the generic names. Other CPU events need the raw form `rNNN`.
- `ref-cycles`, `bus-cycles`, stalled-cycle events and uncore events do not exist here.
- `cache-misses` and `cache-references`: misses means L1 data load misses; references is not there.
- Setuid programs started by your command are counted in the totals.

## sched
- `sched record` takes only `-o` and `-q`.
- Other users' processes show as `other` with made-up thread numbers, and so can programs that
  live under about 10 ms. Thread numbers of 900000 and up are renumbered.
- `target_cpu` of a wakeup is -1: macOS does not log it.
- Priorities are macOS's (higher is more urgent).
- `prev_state` is translated from macOS thread states: only R, S, D and X appear.

## list
- Shows fewer events and sections than Linux. No tracepoints, metrics or PMU listings.
- Takes no filter argument. Options not implemented: `-d` `--desc` `--no-desc` `-v` `--long-desc` `--debug` `--details` `--deprecated` `--unit` `-j` `--json` `-o` `--output`
