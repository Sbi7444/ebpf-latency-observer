# eBPF Latency Observer — Experimental Report

## 1. Workload results (18 Experiments)

All 18 [recorded captures](results/) passed `python3 -B scripts/matrix.py`. Across **576** one-second samples, the core `observer` recorded **151,406 matched syscalls, 44 negative returns, 0 unmatched exits, and 0 start failures**. Every histogram sums to its interval `syscall_count`. Negative returns include expected startup probes (such as missing dynamic-linker or configuration paths) and do not indicate workload failure.

Each cell reports **producer / consumer** matched syscalls from separate synchronized executions:

| Workload | Shared memory (`shm`) | UNIX socket (`unix`) | TCP loopback (`net`) |
|---|---:|---:|---:|
| Market data | 45 / 40 | 149 / 139 | 148 / 139 |
| CPU intensive | 40 / 40 | 54 / 48 | 10,043 / 10,039 |
| I/O intensive | 19,931 / 30,062 | 10,137 / 30,107 | 10,136 / 30,109 |

### Core Analysis Questions

1. **Which IPC mechanism makes the most system calls?**
   TCP loopback (`net`) leads overall because the `cpu-intensive` TCP variant transmits and receives each of 10,000 integers via individual socket calls (**10,043 / 10,039** syscalls), whereas `cpu-intensive/unix-sock` batches vectors through `writev`/`readv` (**54 / 48** syscalls). This combines transport semantics with application batching. In `market-data`, UNIX and TCP sockets are nearly identical (**149 / 139** vs **148 / 139**). In `io-intensive`, `shm` produces more producer calls (**19,931** vs **10,137** / **10,136**) because the producer additionally blocks/wakes on condition variables when the shared buffer fills.
2. **Why does shared memory (`shm`) behave differently?**
   Once `shm_open` and `mmap` establish a shared mapping, ordinary user-space loads and stores transfer payloads without entering the kernel per message. Syscalls remain only for startup/mapping, synchronization (`futex` under contention), and downstream persistence (e.g., the `io-intensive` consumer's `write` and `fsync` calls, totaling **30,062** calls).
3. **How does the syscall duration histogram change between `cpu-intensive` and `io-intensive`?**
   Summed across roles and IPC mechanisms:

| Workload | <10 µs | 10–<100 µs | 100 µs–<1 ms | 1–<10 ms | ≥10 ms |
|---|---:|---:|---:|---:|---:|
| Market data | 606 | 31 | 18 | 3 | 2 |
| CPU intensive | 20,180 | 73 | 7 | 1 | 3 |
| I/O intensive | 65,125 | 25,347 | 533 | 39,095 | 382 |

   In `cpu-intensive`, Collatz computation executes in user space outside syscall brackets, so **20,180 of 20,264** calls finish under 10 µs and only **4** reach ≥1 ms. In `io-intensive`, frequent file writes and explicit `fsync` flushes shift **39,477 of 130,482** calls (30.3%) to ≥1 ms. Aggregate buckets alone cannot separate synchronization waits from storage latency; `profiler` slow-call attribution and `--block-io` address this gap.

### Capture Boundary Caveats

* Short workloads (`market-data`) can exit before asynchronous `observer` attachment finishes. `run.sh ... --sync` (`scripts/workload.py` + `observer/gate.c`) stops the child at `SIGSTOP` before `execv`, attaches to the surviving PID, and resumes execution. An excluded [partial TCP run](bench/partial/cpu-intensive-net-consumer.json) captured only 8,297 calls vs. 10,039 under `--sync`.
* `cpu-intensive/shm` uses a process-private `pthread_mutex_t` across processes. Concurrent execution stalled after 2,240 consumed items while the consumer slept in `futex`; synchronized runs let the producer finish before releasing the consumer, so those totals measure sequential access rather than concurrent lock contention.
* Each matrix cell represents one deterministic run without multi-trial replication; the supplied workloads and input files were left unmodified.

---

## 2. Kernel-Level & Paired Profiler Findings

The saved [UNIX pair capture](bench/market-unix/) (`./run.sh market-data unix consumer --ui --threshold-us 1 --capture-only`) illustrates cross-process correlation on `CLOCK_MONOTONIC`:

* **Producer (PID 53960)**: 2.022 ms CPU time, 2 context switches, 0.014 ms runnable delay, 501.136 ms blocked. Its slowest call (`accept`) took **501,162,028 ns** (16,552 ns on-CPU, 9,353 ns runnable, 501,136,123 ns blocked, 0 unknown), directly matching the runner's 500 ms launch stagger before starting the consumer.
* **Consumer (PID 53961)**: 60 minor page faults, 0 major faults, `rss_estimate_bytes` = 1,413,120 B, 104 successful reads (5,600 B), and 1 write (2,490 B). A retained `recvfrom` on FD 3 returned 32 B.

---

## 3. Event Loss vs. Intentional Event Budgeting

Previous stress experiments under heavy context switching (`scheduler`, 2 s) reported **1,168,783** "dropped" events for `582,986` context switches in `trace` mode (`bench/stress.jsonl`). Inspecting the raw records established that **0 events were lost in the kernel ring buffer** (`ring_lost = 0`, `invalid = 0`): all 1,168,783 were intentional user-space `KEEP = 2048` per-interval retention skips (`skipped`) mixed into the `dropped` counter.

Commit `61df63a` separated genuine data loss (`dropped = ring_lost + invalid`) from intentional budgeting (`throttled` in BPF before `bpf_ringbuf_reserve`, plus `skipped` in user space), added `complete_until_ns` to bound timeline certainty, and made `--keep 1..65536` configurable. Repeated 3-second `scheduler` trials (`bench/stress`) measured:

| Configuration (3 s `scheduler`, 3 trials) | Context switches | `dropped` (`ring_lost + invalid`) | `skipped` | `throttled` | Retained events | Collector CPU (user / sys s) |
|---|---:|---:|---:|---:|---:|---:|
| Before (`KEEP=2048` user-space skip) | 835,879–856,744 | 1,675,636–1,717,482 | 1,675,636–1,717,482 | 0 | 6,192 | 0.02–0.04 / 0.07–0.10 |
| After (kernel budget, `--keep 2048`) | 862,729–863,792 | **0** | **0** | 1,729,289–1,731,508 | 6,192 | 0.00–0.02 / 0.07–0.09 |
| After (`--keep 65536`, 3 trials) | 844,676–873,131 | **0** | **0** | 1,502,857–1,560,026 | 196,656 | 0.03–0.05 / 0.08–0.09 |
| After (`profile` mode, 3 trials) | 826,013–849,741 | **0** | **0** | 0 | 0 | 0.00–0.01 / 0.09–0.13 |

Aggregate counters (`context_switches`, `cpu_time_ms`, `runnable_delay_ms`, `blocked_ms`, `syscall_count`, histograms) remain 100% exact when transitions are budgeted.

Other bounded two-second stress baselines recorded in [bench/stress.jsonl](bench/stress.jsonl) (with `bench/slow-scheduler.json` showing 581,773 switches and 0 drops in `slow` mode):

| Scenario | Delivered | Key Observation |
|---|---:|---|
| `bursts` | 12,672 | 128-packet batches, max delivery 0.321 ms, 0 dropped |
| `slow` | 1,165 | Max delivery 588.881 ms, 2,332 slow calls |
| `cpu` | 400 | 7,792 ms cumulative runnable delay on 1 pinned CPU |
| `multiple` | 3,234 | 4 consumer threads, 6,479 switches |
| `backpressure` | 957 | 4 KiB `SO_SNDBUF`, max delivery 26.143 ms |
| `memory` | 3,236 | 32 MiB touched, 8,260 minor faults |
| `mixed` | 3,257 | Compute + timed waits, 9,749 switches |

---

## 4. Observer Overhead Optimization Results

### Methodology & Environment

* **Host**: Ubuntu on WSL2 (`6.18.58.1-microsoft-standard-WSL2`, x86-64, 22 logical CPUs, GCC 13.3.0, Clang 18.1).
* **Harness**: `python3 -B bench/run.py --seconds 3 --repeat 5` (3 trials in earlier series). Two synchronized threads issue `SYS_gettid` continuously and sleep 2 ms every 32,768 calls; modes rotate across trials.
* **Metrics**: Throughput (`calls/s` and loss % relative to each series' unobserved `none` median), batch-head nearest-rank latency percentiles (`p50`, `p99`, `p99.9` including clock overhead), workload process CPU %, and peak RSS (`getrusage`).

### Measured Throughput & Latency

Comparing pre-optimization ([bench/overhead-final.jsonl](bench/overhead-final.jsonl), 3 trials) against post-optimization ([bench/overhead-optimized.jsonl](bench/overhead-optimized.jsonl), 5 trials; [overhead.jsonl](overhead.jsonl) also archived for earlier 3-trial baseline):

| Mode | Pre-opt calls/s | Optimized calls/s | Pre-opt loss % | Optimized loss % | Range across 5 opt. trials |
|---|---:|---:|---:|---:|---:|
| `none` | 14,221,281 | 13,658,494 | 0.00% | 0.00% | 691,444 calls/s |
| `baseline` (`observer`) | 5,433,812 | 7,511,559 | 61.79% | **45.00%** | 461,264 calls/s |
| `economy` (1/16 timed) | — | 9,804,043 | — | **28.22%** | 1,134,106 calls/s |
| `profile` | 7,217,420 | 8,335,612 | 49.25% | **38.97%** | 771,944 calls/s |
| `trace` | 7,512,719 | 8,097,579 | 47.17% | **40.71%** | 893,802 calls/s |
| `dashboard` | 8,207,008 | 8,052,124 | 42.29% | **41.05%** | 367,985 calls/s |

Latency percentiles (ns), CPU %, and peak workload KiB (**pre-opt → optimized**):

| Mode | p50 (ns) | p99 (ns) | p99.9 (ns) | CPU % | Peak KiB | Drops |
|---|---:|---:|---:|---:|---:|---:|
| `none` | 85 → 86 | 212 → 238 | 729 → 1,027 | 108.60 → 112.35 | 24,652 → 24,836 | n/a |
| `baseline` | 255 → **188** | 617 → **486** | 2,132 → **1,753** | 160.79 → **150.68** | 24,476 → 24,836 | n/a |
| `economy` | **127** | **357** | **1,482** | **135.54** | 24,836 | **0** |
| `profile` | 176 → **168** | 439 → 435 | 1,740 → **1,557** | 148.54 → **145.83** | 24,476 → 24,836 | 0 → 0 |
| `trace` | 174 → **168** | 432 → **417** | 1,698 → **1,574** | 145.28 → 146.86 | 24,476 → 24,836 | 0 → 0 |
| `dashboard` | 176 → **169** | 408 → 444 | 1,647 → 1,646 | 146.27 → 147.38 | 24,476 → 24,836 | 0 → 0 |

### What Improved Overhead & Tradeoffs

1. **Core `observer` (`-16.79` pp loss, 255 → 188 ns p50)**: Caches resolved `host_tgid` + `leader->start_boottime` after the first namespace check, and reuses `syscall_start` hash entries (`*slot = now` / `*start = 0`) instead of allocating and deleting map elements on every syscall. Exactness is preserved.
2. **Exact `profiler` (`profile`/`trace`)**: Replaced `BPF_MAP_TYPE_PERCPU_HASH` (`profiles`) with a preallocated `BPF_MAP_TYPE_PERCPU_ARRAY`, eliminated `bpf_get_current_task_btf()` on steady-state `sys_enter`/`sys_exit` hits via `host_tgid` + `threads` key lookup, and compiled BPF with `-mcpu=v3`.
3. **`economy` mode (`28.22%` loss, 127 ns p50)**: Uses a lockless per-CPU entry cache (`fast_cpu`), unloads `sched_wakeup`/`sched_wakeup_new`/`sched_migrate_task` programs at load time, and times `1/16` syscalls (`--sample-every`, scaling duration histograms by the stride) while still counting **100% of syscalls, errors, and I/O bytes**. Tradeoff: sampled latency histograms can miss short bursts of rare slow syscalls, and wakeup/migration transitions are omitted.
4. **Measurement caveats**: This `gettid` tight loop is a worst-case syscall-frequency microbenchmark (~13.6M calls/s); real application workloads with user-space computation or blocking I/O incur lower relative loss.

---

## 5. Comparison with Existing Linux Tracing Tools

Measured via `python3 -B scripts/compare_tools.py --calls 200000 --repeat 3 -o bench/tool-comparison.json` on a single-threaded C loop executing 200,000 `gettid` calls, 196 failing `close(-1)` calls, and 98 pipe `write`/`read` pairs (**200,294** loop syscalls + ~7 runtime syscalls = **200,301** total):

| Tool | Median wall (ms) | Slowdown vs. none | Throughput (calls/s) | Reported calls | Reported errors | Measurement Semantics |
|---|---:|---:|---:|---:|---:|---|
| Unobserved (`none`) | 16.03 | 1.00× | 12,498,622 | — | — | Native execution without tracing |
| `profiler` (`economy`) | 28.52 | **1.78×** | 7,024,074 | 200,301 | 196 | In-kernel BPF per-CPU counts + 1/16 sampled timing |
| `profiler` (`profile`) | 36.77 | **2.29×** | 5,446,878 | 200,301 | 196 | In-kernel BPF exact 32-bin timing + scheduler accounting |
| `observer` (core) | 43.86 | **2.74×** | 4,566,645 | 200,301 | 196 | In-kernel BPF exact 5-bucket histogram |
| `bpftrace` (rawtracepoint) | 52.41 | 3.27× | 3,821,906 | 200,301 | 196 | Global `@start[tid]` hash + `hist()`, filtered by `comm` |
| `perf trace --summary` | 624.39 | 38.96× | 320,786 | 198,251 | 196 | Ring-buffer event stream to user space (dropped ~2,050 events) |
| `strace -c` | 12,976.40 | 809.75× | 15,435 | 200,331 | 197 | `ptrace` process stop/resume at every syscall entry and exit |

Semantic notes from WSL2 verification:
* `bpftrace` (`v0.20.2`) `pid` predicates match the root PID namespace rather than WSL2's child namespace and `tracepoint:*` lacked `/lib/modules/.../build/include/linux/kconfig.h`, so the comparison used `rawtracepoint:sys_enter`/`sys_exit` filtered by `comm`.
* `perf` matched via `/usr/lib/linux-tools/6.8.0-155-generic/perf` because WSL2 lacks `linux-tools-6.18.58.1-microsoft-standard-WSL2`.

---

## 6. Extended Feature Experimental Evidence

All kernel extended subsystems were exercised on live WSL2 (`6.18.58.1`) via `tests/live.py`, `tests/paired.py`, `tests/bonus.sh`, and dedicated verification scripts:

* **User-space stack traces (`--stacks`, commit `548a275`)**: Captured 4 slow `nanosleep` stacks (`-fno-omit-frame-pointer`) and resolved ELF `.symtab`/`.dynsym` frames down to `clock_nanosleep+0x5a (libc.so.6)` → `__nanosleep+0x17` → `inner_slow_sleep+0x39` → `middle_handler+0xd` → `outer_dispatch+0x17` → `main+0x17`. Stripped libraries fall back cleanly to hex + VMA offset (`0x... (libc.so.6+0x2a1ca)`).
* **Block I/O latency (`--block-io`, commit `713d5a2`)**: `dd if=/dev/zero of=/tmp/test bs=4096 count=64 oflag=direct` recorded **66** completions totaling **18,175,041 ns** (~275 µs/request); verified again inside `tests/bonus.sh`. Excludes async writeback workers and requests in flight at detach.
* **Resource-level I/O (`--resources`, commit `fa43b35`)**: With `--sample-every 4` in `tests/bonus.sh`, accurately attributed `file` (262,144 B `dd`), `pipe` (77 B), and `socket` (99 B) write bytes to `(dev, ino, type)` keys. Restricted to x86-64, capped at 1024 keys, and excludes `mmap`.
* **RSS memory (`--rss`, commit `532108a`)**: A Python process holding a 32 MiB `bytearray` reported three consecutive **44,007,424 B** `smaps_rollup` samples at 200 ms, then `null` after exit (`tests/bonus.sh` asserts `>= 32 MiB`). Uses `/proc/<PID>/smaps_rollup` only as an opt-in override for BPF `rss_estimate_bytes` (which omits per-CPU residuals).
* **Process tree (`--tree`, commit `63ae4f4`)**: Nested `fork()` test in `tests/bonus.sh` reported `tree: {"descendants": 2, "insert_errors": 0}` and attributed grandchild file/pipe/socket I/O into the root summary. Restricted to `profile` mode and same-namespace descendants forked after attach.
* **Application-level correlation (`bench/correlate.py`, commit `678fbb6`)**: Joined all **597** deliveries of a 1 s `stress slow` run (`200 ms` intervals) cleanly (`sum(messages) == received`, `max_delivery_ns == 289.846 ms`, peak `max_queue_depth == 136`, then `24` during drain; also re-verified inside `tests/bonus.sh`).
* **Plotting (`scripts/plot.py`, commit `7db0315`)**: Generated [bench/results-summary.svg](bench/results-summary.svg) across all 18 `results/*.json` captures.

---

## 7. Validation Summary & Limitations

* **Passed on current `main`**: `bash tests/check.sh` (both Bazel builds + 9 C/mock tests), `python3 -B tests/live.py` (630 syscalls, 123 errors, 321 switches, 120 migrations, 2,060 minor faults, 0 drops/failures), `sudo bash tests/bonus.sh` (`passed extended metrics`), `python3 -B tests/paired.py` (occupied port, paired clock alignment, persisted captures, zero leaked processes), `python3 -B -m unittest bench.test_feed bench.test_timing bench.test_run` (3/3), `python3 -B -m unittest discover dashboard -v` (15 passed, 1 skipped when `CHROME` unset; 16/16 passed earlier with Windows Chrome), `node --check dashboard/view.js`, and `python3 -B scripts/matrix.py` (18/18).
* **Not verified in this pass**: The course reference VM (all live tests ran on WSL2 `6.18.58.1` x86-64) and `dashboard/test_overlay.ps1` (reported previously as passing 4/5 runs and failing 1 pin assertion; requires interactive Windows cursor movement).
* **Future improvements**: Per-device histograms for block I/O (including async `kworker` attribution via `bio` tracking), rendering `bench/correlate.py` `application` metrics in the dashboard UI, and native DWARF/ORC stack unwinding when frame pointers are omitted.
