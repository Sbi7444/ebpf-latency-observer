# Measuring observer overhead

Run from the repository root on Linux after building both collectors.

```bash
bazel build //observer/...
python3 -B bench/run.py --modes none --seconds 2 --repeat 3
python3 -B bench/test_run.py
sudo -v
mkdir -p captures
python3 -B bench/run.py --seconds 3 --repeat 3 > "$(mktemp captures/overhead.XXXXXX)"
```

The smoke test (`bench/test_run.py`) substitutes synthetic JSON for the privileged collector, exercises the real C workload, HTTP dashboard and comparison logic, and prints an ASCII comparison table across all five modes. Its synthetic observations are excluded from benchmark results.

The full run needs permission to attach BPF programs. When invoked with `sudo`, the runner uses the original user's UID and primary GID for compilation, the workload and the dashboard. For a direct root shell use `python3 bench/run.py --user <linux-user>`. Running as a regular user with noninteractive `sudo` access to the timed collectors also works. No changes to `sudo` configuration are needed for a direct root launch.

## Reading the results

* Modes rotate in order across repetitions. `none` is the reference. `baseline` loads the core collector. `profile` and `trace` run Profiler with a 1 ms threshold. `dashboard` adds live Python ingestion and a 4 Hz loopback client to trace. This includes JSON encoding, transport and decoding. It excludes browser layout and paint.
* Two threads synchronize after collector readiness. Each issues `gettid` through the syscall interface and sleeps for 2 ms after each 32,768 calls. This stresses syscall hooks and provides predictable slow calls. It does not measure market feed throughput. Leave the machine otherwise quiet and rerun on the course VM before generalizing from WSL.
* Throughput counts only `gettid` operations. Elapsed time spans barrier release through worker joins. The summary compares median calls per second with the median unobserved trial. Positive loss means less throughput. Kernel, compiler, available CPU count and trial duration are recorded with every run.
* `p50`, `p99` and `p999` (99.9%) are nearest-rank wall-clock timings in ns for the first `gettid` in each 256-call batch, including clock overhead. At most 1,048,576 samples per worker are retained. The `samples` field exposes coverage. The sleep is excluded from these percentiles and included in throughput.
* CPU percent is measured by the workload's process CPU clock and can exceed 100. Peak KiB comes from its own `getrusage` before sorting. Neither metric includes the collector. No performance metrics are read from `procfs`.
* The runner waits for an initial JSON line before releasing the workload. `reported_calls` and `dropped` sum complete collector records including startup and excluding any incomplete final interval. Unavailable loss is null. Collector windows differ from the workload timer. The baseline can miss the final partial interval when stopped. Advanced modes require nonzero reported calls.

## Real replay without BPF privileges

```bash
python3 dashboard/app.py bench/wsl-timing.jsonl
```

This six-sample WSL2 recording comes from a distinct user-space timing
exercise. Each iteration calls `gettid` 256 times, deliberately calls `close(-1)`
once and requests a `clock_nanosleep` of 2 to 13 ms depending on the interval.
The timestamps include clock and syscall wrapper overhead. Only these explicit
calls are counted. The process CPU clock supplies CPU percent. Scheduler
attribution is unknown for the entire duration. This recording is unsuitable
for measuring observer overhead or comparing official workloads.

```bash
cc -O2 -Wall -Wextra -Werror bench/timing.c -o bazel-bin/observer/timing
bazel-bin/observer/timing 30 > /tmp/timing.jsonl
python3 dashboard/app.py /tmp/timing.jsonl
python3 -B -m unittest bench.test_timing
```

## Watch real Linux calls live

From the repository root run `bash bench/live.sh` and open
http://127.0.0.1:8766/. Pass another port if needed, e.g. `bash bench/live.sh 8767`.
The workload runs for five minutes and the viewer stays open for inspection.
Ctrl+C stops the viewer and removes its temporary files. Calls are timed in
user space. The failed `close(-1)` calls are deliberate. Select a `clock_nanosleep`
to inspect its elapsed time. Scheduler attribution needs a privileged `profiler` trace.

## Filter experiment

`filter-before.jsonl` and `filter-after.jsonl` are three rotated trials of
`python3 -B bench/run.py --modes none profile trace` during CPU SHM work.
The candidate replaced `current_matches()` and `current_thread()` with a single
`bpf_get_current_task_btf()` result passed to `matches()` and `lookup()` in both
syscall hooks. Median trace loss increased from 34.08% to 36.19% against
each run’s own control. The effect could be noise. The candidate was removed.
