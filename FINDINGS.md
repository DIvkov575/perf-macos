# `perf` on macOS: findings (2026-12-31)

Machine: M2 Max (T6020), macOS 26.5.1, kernel xnu-12377.121.6, Xcode 16.2.
Source read: apple-oss-distributions/xnu at xnu-12377.1.9, torvalds/linux HEAD.

## Verdict
Most of `stat`, `record`, `report`, `annotate`, `list`, `script` and `top` looks achievable.
The key step, sampling on hardware events, is verified on this machine (run as root, 2026-12-31).
Cache-miss and branch-mispredict sampling both put samples in the right function, with user
stacks and a hardware-captured PC on every sample.

## Measured
| run | expected samples | got in target function |
|---|---|---|
| 20M cache-missing loads, period 10000 | 2000 | 1999, 1971 |
| same, period 40000 | 500 | 501 |
| about 50M mispredicts, period 2000 | 25000 | 24958, 24975 |
| same, period 20000 | 2500 | 2498 |

## Traps found while testing
- Set the period BEFORE `kpc_set_counting`. Set afterwards, the kernel reports the new value
  but the whole run uses the previous session's period. Silent and wrong.
- `kperf.action.count` only grows. Read it first, do not set it to 1 blindly.
- Use the `_NONSPEC` events. They gave a captured PC. Speculative `L1D_CACHE_MISS_LD` gave none
  and put only 52% of samples in the target.

## What the kernel source shows
- Sampling on counter overflow: `kpc_pmi_handler` calls `kperf_sample` (osfmk/kern/kpc_common.c).
  `kpc_set_period` and `kpc_set_actionid` configure it, and kperf.framework exports both.
- Precise PC: counters 5 to 7 capture the PC in hardware (osfmk/arm64/kpc.c).
- Event allowlist: release kernels allow only known events (osfmk/arm64/cpc_arm64_events.c).
  It applies to the sysctl path, root included. The M2 Max list has about 59 entries, including L1D load/store misses, TLB misses and branch mispredicts.
- Kernel-mode counting is off for configurable counters on release kernels
  (`kpc_allows_counting_system`). So no `:k` for cache or branch events.
- Access needs root (or the process that owns ktrace).

## Per feature
| perf feature | Status | How |
|---|---|---|
| record -e, -c | works | kpc period + kperf action |
| record -g | works | kperf user stack sampler |
| record -F | build it | adjust period in userspace |
| -a, -C | likely | drop pid filter, filter by CPU id |
| stat -r, -I, -x, -d, -A, groups | build it | userspace only |
| multiplexing | build it, less accurate | rotate configs from userspace |
| stat child processes | open | follow new pids, not tested |
| list | build it | kpep database, filtered by the allowlist |
| report, --sort, --stdio, TUI | port or route 1 | perf userspace |
| annotate | needs port | Mach-O loader and a disassembler |
| script, diff | port or route 1 | perf userspace reading perf.data |
| top | build or port | live reading of the trace buffer |
| test, bench | partial | only the parts that do not need Linux |
| :u | yes | config bit EL0 |
| :k on PMU events | no | blocked by release kernel |
| record -b, -j | no | found no branch-record sampler in kperf |
| record -d, mem, c2c | no | found no data-address sampler in kperf |
| sched | possible | kdebug scheduler events, needs a converter |
| trace, probe, ftrace, lock | unknown | DTrace might cover parts, SIP limits it, not tested |
| kmem, kvm | no | Linux kernel features |

## Port size for real tools/perf
- About 356k lines of C.
- 67 C files mention /proc, 47 sysfs, 49 files use the ELF API, 34 perf_event_open call sites.
- First build: GNU Make 4 and GNU coreutils needed, then fails mostly on missing Linux headers
  (`asm/types.h` 308 times, also elf.h, endian.h, sys/epoll.h, linux/perf_event.h). 15 objects built.
- Symbol loading is ELF only. Mach-O, dSYM and the dyld shared cache need a new loader.

## Three routes
1. **Own recorder, real `perf report` in a Linux container.** Recorder writes `perf.data` plus a
   `/tmp/perf-<pid>.map` symbol file. Real report UI with no port. Function names only, no annotate.
   Untested idea, and the cheapest.
2. **Own recorder and a perf-like CLI.** Same flags and layout, our code. Not identical.
3. **Port tools/perf.** Identical UI. Largest job. GPLv2.

Do 1 first: route 3 needs the same recorder.

## Tools on this machine
- `xctrace` is killed at launch (exit 137), even `xctrace version`. Xcode 16.2 Instruments CLI is unusable here.
- `atos` hangs.
- `sample` works.

## Run the test
`pmitest [miss|miss-spec|branch] [period]`, as root. It takes over the system trace and counter
facility while it runs and resets it on exit. Do not run it beside Instruments.

## Current state
The working tool is `./perf`, see README.md. pmitest was the experiment that proved sampling.
