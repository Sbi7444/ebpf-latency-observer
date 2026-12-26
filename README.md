# eBPF Latency Observer

How much time does a Linux process spend waiting on system calls? This C and eBPF profiler records syscall latency and scheduler activity, then visualizes them in a browser.

## Try it in 30 seconds

Download [demo.html](demo.html) using **Download raw file** and open it in a browser. No installation, network access or administrator privileges are required. The demo replays recorded Linux data and never inspects your computer.

1. Choose `market-data-unix-consumer.json` and press **Play**.
2. Drag the timeline to inspect one second of activity in **Latency**.
3. Open **IPC comparison** to compare shared memory, UNIX sockets and TCP across the workloads.

The [benchmark report](REPORT.md) covers 18 captures, 576 one-second samples and 151,406 matched syscalls. For live profiling on Linux, see [Quick Start](#quick-start). Rebuild the offline demo with `python3 dashboard/export_demo.py`.

## How it works

* **Core collector (`observer`)**: attaches to a Linux PID in C using eBPF and `libbpf`, times every syscall (`sys_enter` / `sys_exit`), aggregates 5-bucket duration histograms per CPU, and emits one JSON line per interval in the benchmark format.
* **Extended profiler (`profiler`)**: adds per-syscall latency breakdowns (32-bin log histograms), per-thread scheduler residency accounting (`run_ns`, `ready_ns`, `blocked_ns`), context switches, CPU migrations, page faults, folded/procfs RSS, slow-call ring-buffer evidence, selective user-space stack traces, device/inode I/O attribution, block I/O latency, and descendant tracking.
* **Visualization (`dashboard/`)**: unprivileged Python 3 loopback server and browser UI supporting live streaming, paired producer/consumer timeline alignment, replay, continuous latency grading, and an always-on-top retractable Windows desktop overlay (`overlay.ps1`).

Related documents: [Measured results & analysis](REPORT.md) · [Architecture](ARCHITECTURE.md) · [Viewer controls](dashboard/README.md) · [Benchmarks](bench/README.md)

---

## Quick Start

From Ubuntu (native Linux or WSL2 with readable `/sys/kernel/btf/vmlinux`):

```bash
bazel build //...
bash tests/check.sh
sudo -v
./run.sh market-data unix producer --ui --keep-replay --threshold-us 1000
```

Open the printed loopback URL (default `http://127.0.0.1:8767/`) if not opened automatically. To replay a saved capture without privileges:

```bash
python3 -B dashboard/app.py bench/market-unix/{producer,consumer}.jsonl --port 8772
```

---

## System Architecture

```text
  Kernel Space (eBPF / BTF)                        User Space (C / Python / JS / WPF)
+-----------------------------------+            +----------------------------------------+
| raw_syscalls / tp_btf/sys_enter   |            | observer (main.c)                      |
| raw_syscalls / tp_btf/sys_exit    |  per-CPU   |  - aggregates PERCPU_ARRAY stats       |
| sched_switch / wakeup / migrate   | ---------> |  - prints benchmark JSONL             |
| sched_process_fork / exit         |   maps     |                                        |
| block_rq_issue / block_rq_complete|            | profiler (profiler.c)                  |
|                                   |  4 MiB     |  - drains ringbuf (slow/trace)         |
| bpf_get_stackid (slow calls)      | ---------> |  - resolves ELF/VMA user stacks        |
| resource inode lookup (fdt->file) |  ringbuf   |  - emits enriched JSONL + diag log     |
+-----------------------------------+            +-------------------+--------------------+
                                                                     | JSONL file / pipe
                                                                     v
                                                 +----------------------------------------+
                                                 | dashboard/app.py (ThreadingHTTPServer) |
                                                 |  - grades latency, bounds 600 samples  |
                                                 |  - serves /data, /peek, /pair, /cursor |
                                                 +---------+--------------------+---------+
                                                           |                    |
                                                           v                    v
                                                 Browser UI (view.js)   Windows Overlay
                                                 & /overlay.html        (overlay.ps1/xaml)
```

### Responsibilities

* **Kernel space (`observer/observer.bpf.c`, `observer/profiler.bpf.c`, `observer/emit.h`)**: Filters events by PID namespace + cached host TGID + `start_boottime`; records entry timestamps, per-CPU syscall histograms, scheduler state transitions, task fault deltas, folded RSS, optional block request timings, optional resource inode/dev counters, and optional `BPF_F_USER_STACK` IDs; enforces per-interval transition budgets (`keep`) before reserving space in the 4 MiB `BPF_MAP_TYPE_RINGBUF`.
* **User space collectors (`observer/main.c`, `observer/profiler.c`)**: Load and configure CO-RE skeletons via `libbpf`; monitor target lifetime via `pidfd_open`; aggregate per-CPU maps and compute interval deltas; consume ring-buffer batches without per-event wakeups; resolve user-space symbols from `/proc/<PID>/maps` and ELF `.symtab`/`.dynsym`; optionally read `/proc/<PID>/smaps_rollup` (`--rss`).
* **Presentation (`dashboard/`)**: Python 3 tails append-only JSONL files, aligns paired `producer.jsonl` / `consumer.jsonl` streams by `CLOCK_MONOTONIC`, grades latency continuously, and serves a dependency-free browser UI and Windows WPF companion.

### Technologies Used

| Technology | Role | Rationale |
|---|---|---|
| C + eBPF (`clang -target bpf -mcpu=v3`) | In-kernel probes and collectors | Uses `libbpf` to avoid `ptrace` context-switch overhead (`809.75x` vs `2.29x`–`2.74x` slowdown). |
| `libbpf` + CO-RE (`vmlinux.h`, `tp_btf`) | Kernel portability and skeleton loading | Typed BTF tracepoint arguments, zero kernel-header dependency at runtime, safe per-CPU/hash/ringbuf map access. |
| Bazel (`MODULE.bazel`) | Reproducible multi-target build | Generates `vmlinux.h`, `names.h`, BPF skeletons, and compiles workloads/collectors consistently. |
| Python 3 stdlib | HTTP server, test runners, plotting, comparison | Zero third-party Python dependencies; portable across WSL2 and fresh Ubuntu VMs. |
| Vanilla JS + SVG + WPF/PowerShell | Browser dashboard and desktop overlay | Real-time charting and transparent always-on-top Windows rendering without external JS/GUI toolkits. |

---

## Repository Structure

```text
.
├── ARCHITECTURE.md        # Low-level kernel-to-UI data path and accounting invariants
├── REPORT.md              # Verified measurements, 18-run matrix, overhead & extended results
├── run.sh                 # Course workload launcher (--sync and --ui modes)
├── observer/              # eBPF programs, C collectors, shared headers, Bazel rules
│   ├── observer.bpf.c     # Core syscall observer
│   ├── main.c             # Core reader + CLI options/logging
│   ├── profiler.bpf.c     # Extended scheduler/syscall/memory/resource/block/tree BPF
│   ├── profiler.c         # Extended collector, CLI, ringbuf consumer, /proc smaps_rollup
│   ├── emit.h             # 4 MiB ring buffer, transition budget, stack ID capture
│   ├── symbols.inc        # /proc/<PID>/maps + ELF64 symbol resolver
│   └── gate.c             # SIGSTOP exec wrapper for race-free startup attachment
├── market-data/           # Official market-data workload (shm, unix-sock, net-sock)
├── cpu-intensive/         # Official CPU workload (shm, unix-sock, net-sock)
├── io-intensive/          # Official I/O workload (shm, unix-sock, net-sock)
├── example/               # Minimal ~30-line starter eBPF syscall counter
├── dashboard/             # Python loopback HTTP server, web UI, Windows WPF overlay
├── scripts/               # matrix.py, monitor.py, workload.py, stress.py, plot.py, compare_tools.py
├── bench/                 # Overhead probe, stress binary, correlation join, saved captures
├── results/               # 18 validated benchmark JSON captures
└── tests/                 # Native mock tests, live kernel checks, paired test, bonus.sh
```

---

## Prerequisites, Compatibility & Build

### Fresh Ubuntu Setup (24.04 / 26.04)

```bash
sudo apt update
sudo apt install -y build-essential clang llvm libbpf-dev bpftool python3 curl git

# Optional comparison & JS syntax tools:
sudo apt install -y strace bpftrace nodejs

# Install Bazelisk as /usr/local/bin/bazel (pinned version in .bazelversion):
ARCH=$(dpkg --print-architecture)
sudo curl -fL -o /usr/local/bin/bazel \
  "https://github.com/bazelbuild/bazelisk/releases/latest/download/bazelisk-linux-${ARCH}"
sudo chmod +x /usr/local/bin/bazel
```

Verify toolchain and kernel BTF support:

```bash
bazel version
clang --version
bpftool version
ls -l /sys/kernel/btf/vmlinux
```

### WSL2 vs. Native Linux Compatibility

* **Tested environment**: Ubuntu on WSL2 (`6.18.58.1-microsoft-standard-WSL2`, x86-64, 22 logical CPUs, GCC 13.3.0, Clang 18.1, `bpftrace` v0.20.2, `strace` 6.8).
* **Kernel requirements**:
  * `observer` requires `tracepoint/raw_syscalls/sys_enter`, `sys_exit`, `sched_process_exit`, and `/sys/kernel/btf/vmlinux`.
  * `profiler` additionally requires `pidfd_open(2)`, `tp_btf` scheduling/syscall tracepoints, `BPF_MAP_TYPE_RINGBUF`, and `-mcpu=v3` BPF bytecode support.
  * Slow-call FD capture (`regs->di`) and `--resources` target **x86-64** (`HAS_X86_FD`).
  * WSL2 lacks matching `linux-tools-$(uname -r)` for `perf`, so `perf trace` comparisons fall back to `/usr/lib/linux-tools/*/perf` when installed; `bpftrace` in WSL2 lacks `/lib/modules/.../build` headers for `tracepoint:*` filters and therefore uses `rawtracepoint:sys_enter`/`sys_exit` with `comm` filtering.
  * WSL2 executes inside a child PID namespace; both collectors resolve `/proc/self/ns/pid` so target PIDs match inside the same namespace.

### Build

```bash
bazel build //...
```

Build only the observers:

```bash
bazel build //observer/...
```

---

## Reproducing the workload matrix

Each workload (`market-data`, `cpu-intensive`, `io-intensive`) has three IPC variants (`shm`, `unix`, `net`) and two roles (`producer`, `consumer`).

### Benchmark runner (`run.sh`)

```bash
# Syntax: ./run.sh <market-data|cpu-intensive|io-intensive> <shm|unix|net> [consumer|producer]
./run.sh market-data shm consumer
./run.sh market-data unix producer
./run.sh cpu-intensive net consumer
./run.sh io-intensive unix consumer
```

> **Note**: `./run.sh WORKLOAD IPC ROLE` without `--sync` starts the producer and attaches asynchronously; very short workloads (`market-data/shm`) can exit before `observer` attaches, and it overwrites `results/<workload>-<ipc>-<role>.json`. Use `--sync` to attach via `observer/gate` (`SIGSTOP` before `execv`) without overwriting existing files:

```bash
./run.sh market-data shm consumer --sync
./run.sh cpu-intensive shm consumer --sync   # Staggers consumer after producer (private mutex)
```

All 18 workload × IPC × role commands:

```bash
sudo -v
for w in market-data cpu-intensive io-intensive; do
  for ipc in shm unix net; do
    for role in producer consumer; do
      ./run.sh "$w" "$ipc" "$role" --sync
    done
  done
done
```

Validate all 18 saved `results/*.json` files (checks schema, non-empty counts, histogram sum parity, and `>=10,000` TCP calls on `cpu-intensive/net`):

```bash
python3 -B scripts/matrix.py
python3 -B scripts/matrix.py --run   # Generates only missing files via --sync
```

Manual execution (run from the variant directory because workloads open relative input files):

```bash
cd market-data/shm
../../bazel-bin/market-data/md-shm-producer &
../../bazel-bin/market-data/md-shm-consumer &
sudo ../../bazel-bin/observer/observer "$(pgrep -n md-shm-consumer)"
```

---

## Paired Monitoring, Dashboard & Windows Overlay

### Live Paired Monitoring (`--ui`)

Monitors both producer and consumer simultaneously with independent `profiler` processes aligned on `CLOCK_MONOTONIC`:

```bash
sudo -v
./run.sh market-data unix producer --ui --keep-replay --threshold-us 1000
./run.sh io-intensive unix consumer --ui --port 8767
```

`run.sh ... --ui` options:

| Flag | Default | Description |
|---|---|---|
| `--mode trace\|slow\|profile` | `trace` | Profiler collection mode for both processes. |
| `--threshold-us N` | `1000` | Slow-call alert threshold in microseconds. |
| `--port N` | `8767` | Preferred loopback HTTP port (falls back to an ephemeral free port if busy). |
| `--no-open` | off | Do not launch the browser or Windows overlay automatically. |
| `--capture-only` | off | Capture to `captures/<workload>-<ipc>-*/` and exit without launching UI. |
| `--keep-replay` | off | Keep serving Replay mode after both processes exit. |

### Standalone Dashboard (`dashboard/app.py`)

```bash
python3 -B dashboard/app.py results/*.json --port 8765          # Replay core captures
python3 -B dashboard/app.py bench/market-unix/{producer,consumer}.jsonl --port 8772
python3 -B dashboard/app.py --live /tmp/profiler.jsonl --port 8766
python3 -B dashboard/app.py --demo --port 8772                  # Explicit synthetic demo
```

Optional latency color threshold override (microseconds, 5 increasing values per metric):

```bash
export OBSERVER_THRESHOLDS='{"syscall":[100,1000,4000,16000,64000],"runnable":[50,500,2000,8000,32000],"delivery":[100,1000,5000,20000,100000]}'
```

### Windows Desktop Overlay (`dashboard/overlay.ps1`)

On Windows (PowerShell 5.1, WPF):

```powershell
Set-Location //wsl.localhost/Ubuntu/home/seby7/Proiect_EBF/dashboard
.\Observer.cmd                    # Runs separate 10k-row UNIX feed + dashboard + overlay
.\Observer.cmd --pid 1234         # Attaches profiler to an existing Linux PID
.\Observer.cmd --check --port 8772
.\overlay.ps1 -Port 8772 -Source 0
```

To deploy to another Windows machine, copy `dashboard/Observer.cmd`, `dashboard/overlay.ps1`, and `dashboard/overlay.xaml` into a local Windows folder, update the WSL checkout path in `Observer.cmd`, and export `OBSERVER_OVERLAY=/mnt/c/.../overlay.ps1` in Ubuntu.

---

## Collection Modes & Complete CLI Reference

### Core Collector (`bazel-bin/observer/observer`)

```text
observer PID [-i|--interval-ms 50..60000] [-d|--seconds|--duration 1..86400]
             [-o|--output FILE] [--log-file FILE] [-q|--quiet] [-v|--verbose]
```

| Flag | Default | Description |
|---|---|---|
| `PID` | required | Target TGID in the current PID namespace. |
| `-i`, `--interval-ms N` | `1000` | Sampling interval in ms (`50..60000`). |
| `-d`, `--seconds`, `--duration N` | target lifetime | Stop cleanly after `1..86400` seconds. |
| `-o`, `--output FILE` | `stdout` | Write JSONL records directly to `FILE`. |
| `--log-file FILE` | `stderr` | Append diagnostics and `libbpf` logs to `FILE`. |
| `-q`, `--quiet` | off | Suppress informational startup messages (errors only). |
| `-v`, `--verbose` | off | Enable `LIBBPF_DEBUG` and per-interval diagnostic counts. |

Example:

```bash
sudo bazel-bin/observer/observer "$PID" -i 250 -d 5 -o /tmp/obs.jsonl --log-file /tmp/obs.log -v
```

### Extended Profiler (`bazel-bin/observer/profiler`)

```text
profiler PID profile|economy|slow|trace [threshold_us]
             [-i|--interval-ms 50..60000] [-d|--seconds|--duration 1..86400]
             [-o|--output FILE] [--log-file FILE] [--keep 1..65536]
             [--sample-every 1|2|4|...|1024] [--tree] [--rss] [--resources]
             [--block-io] [--stacks|--no-stacks] [-q|--quiet] [-v|--verbose]
```

#### Collection Modes

| Mode | Ring Buffer | Scheduler Transitions | Syscall Timing | Use Case |
|---|---|---|---|---|
| `economy` | Off | `sched_switch` + lifecycle only (`wake`/`migrate` unloaded); lockless per-CPU syscall entry cache | Samples `1/16` syscalls by default (`--sample-every`) while keeping exact counts, errors, and I/O bytes | Lowest overhead (`28.22%` loss on `gettid` stress vs `45.00%` baseline). |
| `profile` | Off | Full per-thread CPU, runnable, blocked, migration counters | 100% exact syscall timing & 32-bin histograms | Exact histograms/CPU accounting with zero ring-buffer traffic; required by `--tree`. |
| `slow` | `SLOW` only | Full aggregates; omits transition markers from ring buffer | 100% exact + slow-call decomposition (`run_ns`/`ready_ns`/`blocked_ns`) | High-switch workloads where full transition timelines would be throttled. |
| `trace` | Transitions + `SLOW` | Full aggregates + up to `--keep` transition events per interval | 100% exact + slow calls + per-thread timeline lanes | Deep latency root-cause investigation and UI execution lanes. |

#### Profiler Arguments

| Argument | Default | Description |
|---|---|---|
| `[threshold_us]` | `1000` | Slow syscall threshold in microseconds (`1..1000000000`). |
| `-i`, `--interval-ms N` | `1000` | Interval cadence in ms (`50..60000`). |
| `-d`, `--seconds`, `--duration N` | target exit | Bounded capture duration (`1..86400` s). |
| `-o`, `--output FILE` | `stdout` | Write JSONL output to `FILE`. |
| `--log-file FILE` | `stderr` | Append diagnostics and `libbpf` debug output to `FILE`. |
| `--keep N` | `2048` | Kernel-enforced transition budget per interval (`1..65536`). |
| `--sample-every N` | `1` (`16` in `economy`) | Power of 2 (`1..1024`) timing stride; scales duration histograms while keeping exact `syscall_count`, `syscall_errors`, and I/O bytes. |
| `--tree` | off | Follow new same-namespace descendants forked after attach (`profile` mode only). |
| `--rss` | off | Sample `/proc/<PID>/smaps_rollup` `Rss:` (`rss_bytes`) once per interval alongside BPF `rss_estimate_bytes`. |
| `--resources` | off | Account read/write ops & bytes by `(dev, ino, type)` (x86-64; disallowed in `economy`). |
| `--block-io` | off | Attach `block_rq_issue`/`block_rq_complete` and emit `block_io` counts and total latency. |
| `--stacks` / `--no-stacks` | on in `slow`/`trace` | Capture/suppress selective user-space stack traces on `SLOW` events. |
| `-q`/`--quiet`, `-v`/`--verbose` | normal | Diagnostic verbosity level. |

---

## Stress Scenarios & Extended Feature Commands

### Eight Native Stress Scenarios & Live 6-Phase Demo

```bash
sudo -v
python3 -B scripts/stress.py demo --seconds 75 --live        # 6 phases: slow, cpu, bursts, scheduler, backpressure, mixed
python3 -B scripts/stress.py scheduler --seconds 5 --mode slow --view --port 8772
```

Supported scenarios for `python3 -B scripts/stress.py SCENARIO`:
`bursts` (128-packet bursts), `slow` (blocked consumer), `cpu` (4 pinned worker threads), `scheduler` (`sched_yield` contention), `multiple` (4 receiver threads), `backpressure` (4 KiB `SO_SNDBUF`), `memory` (32 MiB page faults), `mixed` (compute + waits), and `demo` (all 6 phases sequentially). Add `--live --no-open` for headless live serving or `--view` for post-capture replay.

### Enabling & Testing Individual Extended Features

```bash
sudo -v

# 1. User-space stack traces on slow syscalls (compile target with -fno-omit-frame-pointer)
sudo bazel-bin/observer/profiler "$PID" slow 1000 --stacks -o /tmp/stacks.jsonl

# 2. Block I/O latency (test with direct I/O so writes bypass page cache)
(sleep 0.5; exec dd if=/dev/zero of=/tmp/blktest bs=4096 count=64 oflag=direct status=none) & pid=$!
sudo bazel-bin/observer/profiler "$pid" profile -i 100 --block-io > /tmp/block.jsonl

# 3. Resource-level I/O attribution (file, socket, pipe dev/inode)
sudo bazel-bin/observer/profiler "$PID" profile -i 200 --resources > /tmp/res.jsonl

# 4. Exact RSS from smaps_rollup alongside BPF estimate
sudo bazel-bin/observer/profiler "$PID" profile -i 200 --rss > /tmp/rss.jsonl

# 5. Process-tree monitoring (descendants forked after attach)
sudo bazel-bin/observer/profiler "$PID" profile -i 200 --tree > /tmp/tree.jsonl

# 6. Application-level latency & queue-depth correlation
(sleep 1; exec bazel-bin/bench/stress slow 2 /tmp/deliveries.txt) & pid=$!
sudo bazel-bin/observer/profiler "$pid" profile -i 200 > /tmp/kernel.jsonl
wait "$pid"
python3 -B bench/correlate.py /tmp/kernel.jsonl /tmp/deliveries.txt > /tmp/joined.jsonl

# 7. Automated live extended verification suite (tests RSS, block I/O, tree, resources, correlation)
sudo bash tests/bonus.sh
```

---

## Profiler feature reference

| # | Feature | Implementation | What It Measures | How to Enable | How to Test | Status & Limitations |
|---|---|---|---|---|---|---|
| 1 | CPU time & CPU % | `observer/profiler.bpf.c` (`sw`, `advance`), `profiler.c` | Per-thread and process `cpu_time_ms`, `cpu_percent` from `sched_switch` | Any `profiler` mode | `python3 -B tests/live.py` | **Full**. Includes open running span at interval read. |
| 2 | Context switches & CPU migrations | `observer/profiler.bpf.c` (`sw`, `move_cpu`) | `context_switches`, `cpu_migrations` via `sched_switch` & `sched_migrate_task` | `profile`, `slow`, `trace` (`economy` unloads `move_cpu`) | `python3 -B tests/live.py` | **Full**. |
| 3 | Runnable delay | `observer/profiler.bpf.c` (`wake`, `first_wake`, `sw`) | `runnable_delay_ms`, `runnable_delay_histogram_us` | `profile`, `slow`, `trace` | `python3 -B scripts/stress.py cpu --seconds 2` | **Full**. Preemption or wakeup-to-switch-in latency. |
| 4 | Off-CPU split (runnable vs blocked) | `observer/profiler.h` (`advance`, `explain`) | `off_cpu_time_ms`, `blocked_ms`, `off_cpu_histogram_us` | `profile`, `slow`, `trace` | `python3 -B tests/live.py` | **Full**. Unobserved gaps remain `unknown_ns`. |
| 5 | Page faults (minor / major) | `observer/profiler.bpf.c` (`memory`) | `minor_faults`, `major_faults` from BTF `task_struct` on switch-out/exit | Automatic (`HAS_TASK_FAULTS`) | `python3 -B scripts/stress.py memory --seconds 2` | **Restricted**. Needs BTF `min_flt`/`maj_flt`; no fault duration histogram; returns `null` if no deschedule/exit occurred. |
| 6 | RSS memory | `observer/profiler.bpf.c` (`rss_estimate_bytes`), `profiler.c` (`--rss`) | `rss_estimate_bytes` (folded `mm->rss_stat`) and exact `rss_bytes` (`/proc/PID/smaps_rollup`) | Automatic estimate; `--rss` for exact | `sudo bash tests/bonus.sh` | **Restricted**. BPF estimate omits per-CPU residuals; `--rss` reads `/proc` once per interval. |
| 7 | Resource-level I/O (file, socket, pipe) | `observer/profiler.bpf.c` (`identify`, `account_resource`), `profiler.c` | `read_ops`/`bytes`, `write_ops`/`bytes`, and `resources[]` per `(dev, ino, type)` | Automatic syscall totals; `--resources` for per-inode | `sudo bash tests/bonus.sh` | **Restricted**. `--resources` is x86-64 only (`regs->di`), capped at 1024 keys, excludes `mmap`, disallowed in `economy`. |
| 8 | Block I/O latency | `observer/profiler.bpf.c` (`obs_block_issue`, `obs_block_done`) | `block_io.completed`, `total_ns`, `insert_errors` | `--block-io` | `sudo bash tests/bonus.sh` | **Restricted**. Attributes by issuing task (`8192` pending map); excludes async writeback workers; no per-device breakdown. |
| 9 | Thread lifecycle events | `observer/profiler.bpf.c` (`created`, `terminated`), `emit.h` | `thread_start`, `thread_exit` events + `threads[]` | `trace` mode | `python3 -B tests/live.py` | **Full**. Up to 4096 tracked threads (`start_boottime` handles TID reuse). |
| 10 | Per-syscall breakdown | `observer/profiler.bpf.c` (`profiles` `PERCPU_ARRAY`), `profile.inc` | Per-syscall `count`, `errors`, `total_ns`, `max_ns`, `bytes`, 32-bin log `hist` | Any `profiler` mode | `python3 -B tests/live.py` | **Full**. Covers syscall IDs `0..1023`. |
| 11 | Top N slowest syscalls | `observer/transport.h` (`TOP 16`) | Retains top 16 slowest calls per interval (`slow_received`, `slow_retained`) | `slow`, `trace` | `python3 -B tests/live.py` | **Full**. Independent of transition budget. |
| 12 | User-space stack traces | `observer/emit.h`, `observer/symbols.inc`, `dashboard/view.js` | `BPF_F_USER_STACK` IDs + resolved ELF `.symtab`/`.dynsym` frames on `SLOW` events | Automatic in `slow`/`trace` or `--stacks` (`--no-stacks` off) | `profiler PID slow --stacks` | **Restricted**. Requires frame pointers (`-fno-omit-frame-pointer`); stripped binaries show hex + module offset; `stack_failures` counts failures. |
| 13 | Multi-process / process tree | `scripts/monitor.py` (paired), `profiler.bpf.c` (`--tree`) | Paired producer+consumer UI; `--tree` aggregates root + new descendants | `./run.sh ... --ui` or `profiler PID profile --tree` | `python3 -B tests/paired.py` and `sudo bash tests/bonus.sh` | **Restricted**. `--tree` works in `profile` mode only, excludes pre-existing children, same PID namespace only (`4096` family limit). |
| 14 | Logging levels & log file | `observer/main.c`, `observer/profiler.c` | `-q`/`--quiet`, `-v`/`--verbose`, `--log-file FILE` (routes `libbpf` logs) | CLI flags on both binaries | Tested in CLI checks & `tests/workload.py` | **Full**. |
| 15 | CLI options (interval, output, duration) | `observer/main.c`, `observer/profiler.c` | `-i`/`--interval-ms`, `-d`/`--seconds`/`--duration`, `-o`/`--output`, `--keep`, `--sample-every` | CLI flags on both binaries | Run with `-i 100 -d 1 -o out.jsonl` | **Full**. Preserves positional `observer PID` interface. |
| 16 | Ring buffer transport | `observer/emit.h`, `observer/transport.h`, `events.inc` | 4 MiB `BPF_MAP_TYPE_RINGBUF`, kernel transition budget, separated `dropped` vs `throttled`/`skipped` | `slow`, `trace` | `bash tests/check.sh` (`events`), `tests/live.py` | **Full**. |
| 17 | Latency alerts & evidence | `observer/profiler.h` (`explain`), `dashboard/summary.py`, `view.js` | `slow_count`, `run_ns`/`ready_ns`/`blocked_ns`/`unknown_ns`, deterministic confidence & continuous color scale | `[threshold_us]` + `OBSERVER_THRESHOLDS` | `python3 -B -m unittest dashboard.test_gradient dashboard.test_analysis` | **Full**. |
| 18 | Observer overhead benchmark | `bench/probe.c`, `bench/run.py`, `bench/test_run.py` | Throughput loss %, p50/p99/p99.9, CPU %, peak KiB, drop counts | `sudo -v && python3 -B bench/run.py` | `python3 -B -m unittest bench.test_run` | **Full**. Stress microbenchmark (`gettid` + periodic sleep). |
| 19 | Plotting script for `results/*.json` | `scripts/plot.py`, `bench/results-summary.svg` | Stacked 5-bucket duration histograms + rate/CPU/tail sparklines SVG | `python3 -B scripts/plot.py -o out.svg` | `python3 -B scripts/plot.py -o bench/results-summary.svg` | **Full**. |
| 20 | New stress scenarios | `bench/stress.c`, `scripts/stress.py` | 8 stress modes + 6-phase `demo` with delivery verification | `python3 -B scripts/stress.py SCENARIO` | `python3 -B scripts/stress.py bursts --seconds 2` | **Full** (uses C busy threads rather than external `stress-ng`). |
| 21 | Application-level correlation | `bench/stress.c`, `bench/correlate.py`, `bench/feed.c` | Joins per-message `(end_ns, delay_ns, queue_depth)` to profiler intervals; 10k feed p99 | Pass log path to `bench/stress`, then `bench/correlate.py` | `sudo bash tests/bonus.sh` | **Restricted**. Custom experimental workload (`bench/stress`), not unmodified course binaries; CLI JSONL join only. |
| 22 | Comparison with existing tools | `scripts/compare_tools.py`, `bench/tool-comparison.json` | Wall time, slowdown factor, reported calls/errors vs `strace -c`, `bpftrace`, `perf trace` | `python3 -B scripts/compare_tools.py` | `python3 -B scripts/compare_tools.py --calls 200000 --repeat 3` | **Full** (WSL2 `perf` and `bpftrace` constraints documented). |

---

## Benchmarks, Tool Comparison & Plotting

### Overhead Benchmark

```bash
sudo -v
python3 -B bench/run.py --seconds 3 --repeat 5 > bench/overhead-optimized.jsonl
```

### Tool Comparison (`strace -c`, `perf trace`, `bpftrace`)

```bash
sudo -v
python3 -B scripts/compare_tools.py --calls 200000 --repeat 3 -o bench/tool-comparison.json
```

### Plot Generation

```bash
python3 -B scripts/plot.py -o bench/results-summary.svg
python3 -B scripts/plot.py results/io-intensive-*.json -o /tmp/io.svg --title "I/O Intensive IPC"
```

---

## Recommended Demonstration Sequence

1. **Verify build & live kernel probes**:
   ```bash
   bash tests/check.sh
   sudo -v
   python3 -B tests/live.py
   ```
2. **Demonstrate real paired producer/consumer capture & slow-call explanation** (UNIX socket startup gap puts `accept` at the top with `blocked_ns` attribution and user-space stack frames):
   ```bash
   ./run.sh market-data unix producer --ui --keep-replay --threshold-us 1000
   ```
3. **Demonstrate live 6-phase stress transitions with dashboard + Windows overlay**:
   ```bash
   python3 -B scripts/stress.py demo --seconds 75 --live
   ```
4. **Demonstrate extended kernel subsystems end-to-end**:
   ```bash
   sudo bash tests/bonus.sh
   ```
5. **Show official 18-run validation and SVG plot**:
   ```bash
   python3 -B scripts/matrix.py
   python3 -B scripts/plot.py -o /tmp/results.svg
   ```

---

## Verification & Test Commands

```bash
bash tests/check.sh                                        # Bazel build + 9 C/mock tests
sudo -v
python3 -B tests/live.py                                   # Live observer + profiler kernel checks
python3 -B tests/paired.py                                 # Paired UI, occupied port, teardown, TTY check
sudo bash tests/bonus.sh                                   # Block I/O, RSS, resources, tree, correlation
python3 -B -m unittest discover dashboard -v               # Dashboard & gradient unit tests (skips Chrome if unset)
CHROME='/mnt/c/Program Files/Google/Chrome/Application/chrome.exe' python3 -B -m unittest discover dashboard -v
node --check dashboard/view.js                             # JS syntax check
python3 -B -m unittest bench.test_feed bench.test_timing bench.test_run
python3 -B scripts/matrix.py                               # Validate all 18 recorded captures
```

Windows PowerShell overlay behavior test (while a live server runs, e.g. `bash bench/live.sh 8773`):

```powershell
.\test_overlay.ps1 -Port 8773
```

---

## Troubleshooting

* **`sudo: a password is required` in scripts**: Automated runners use `sudo -n`. Run `sudo -v` first in the same shell/session to cache credentials.
* **Port already in use (`8765` / `8767`)**: `scripts/monitor.py` and `scripts/stress.py` automatically fall back to a free loopback port (`0`) and print `Live dashboard http://127.0.0.1:<port>/`. Pass `--port N` to choose another port manually.
* **Missing `/sys/kernel/btf/vmlinux` or `tp_btf` attach failure**: The host kernel must be built with `CONFIG_DEBUG_INFO_BTF=y`. Under WSL2, verify with `ls /sys/kernel/btf/vmlinux`.
* **`perf` version mismatch on WSL2**: Ubuntu's `perf` wrapper checks `uname -r`; `scripts/compare_tools.py` automatically falls back to `/usr/lib/linux-tools/*/perf` if present.
* **Windows overlay does not launch or blocks script execution**: Copy `dashboard/Observer.cmd`, `overlay.ps1`, and `overlay.xaml` to a local Windows folder (not a UNC `\\wsl.localhost` path) and point `OBSERVER_OVERLAY` to its `/mnt/c/...` path.

---

## Known Limitations

* Does not claim cross-kernel portability beyond tested x86-64 Ubuntu/WSL2 (`6.18.58.1-microsoft-standard-WSL2`) with BTF and pidfds.
* `--resources` and slow-call `fd` capture depend on x86-64 `pt_regs->di` (`HAS_X86_FD`), track only the first 1024 `(dev, ino, type)` keys, ignore `mmap` I/O, and can misattribute concurrent descriptor replacement (`dup2`/close).
* `--block-io` correlates by `struct request *` issued by matching tasks; asynchronous kernel flush workers and requests pending at detach are excluded, and no per-device breakdown is emitted.
* User-space stack resolution (`--stacks`) depends on frame pointers (`-fno-omit-frame-pointer`) and unstripped ELF symbol tables; `--tree` runs only in `profile` mode and excludes descendants created before attach.
* Scheduler spans measure residency (which can include interrupts and instrumentation) and cannot name specific locks or remote peers without application probes (`bench/correlate.py`).
