# eBPF Latency Observer architecture

## Data path

1. **Identity and instrumentation.** Both `observer` and `profiler` resolve PID
   namespace identity against `/proc/self/ns/pid`, then cache `host_tgid` and
   `leader->start_boottime` to skip namespace resolution on steady-state syscall
   hits and detect TGID reuse. `observer` reuses `syscall_start` thread slots
   in place (`*start = 0`) and cleans up exiting threads in `sched_process_exit`.
   `profiler` uses `pidfd_open` to stop cleanly on process exit and distinguishes
   reused TIDs via `start_boottime`. Loader and target must share a PID namespace.
2. **Accounting.** Scheduler hooks track previous and next tasks, wakeups,
   migrations, and process/thread forks (`--tree` in `profile` mode registers new
   same-namespace descendants in a 4096-entry `family` map). Thread state sits in
   a 4096-entry hash map (`tracking_failures` records overflows). Per-CPU counters
   avoid shared writes on each event, and a preallocated 1024-entry `PERCPU_ARRAY`
   (`profiles`) stores per-syscall histograms and counts (`economy` mode uses a
   lockless `fast_cpu` per-CPU entry cache and unloads wakeup/migration hooks).
   Optional hooks track block requests (`--block-io`, 8192 pending requests) and
   `(dev, ino, type)` resource I/O (`--resources`, 1024 keys, x86-64).
3. **Correlation.** At entry, reset the call's three charged durations.
   A switch out closes execution. Preemption or a runnable previous state
   begins ready time. Other switch-outs begin non-runnable time. A wakeup
   ends that interval and starts ready time. Switch-in closes ready time.
   Clip the first span at entry. Exit adds the open running portion. Subtract
   known portions from elapsed time for unknown time. A missing wakeup leaves
   the blocked-to-running gap uncharged. Inconsistent over-allocation makes
   the entire call unknown. The intervals measure scheduler residency, which
   can include interrupts and instrumentation. They cannot identify a lock,
   disk, socket or definitive cause. Undetected missing transitions can bias
   attribution. Events lost after accounting affect timeline completeness.
4. **Transport.** `profile` and `economy` modes reserve no ring records. `slow`
   reserves only threshold crossings (`SLOW`). `trace` sends scheduler transitions
   and `SLOW` records (with optional `BPF_F_USER_STACK` stack IDs in a 1024-entry
   `BPF_MAP_TYPE_STACK_TRACE`) through a 4 MiB `BPF_MAP_TYPE_RINGBUF` using
   `BPF_RB_NO_WAKEUP`. Kernel-side budgeting caps emitted transitions per interval
   at `--keep` (default 2048, max 65536), incrementing `throttled` without reserving
   ring space; user space drains every ~50 ms and retains the top 16 longest slow
   calls (`slow_retained` vs `slow_received`). `dropped` reports genuine loss
   (`ring_lost + invalid`), while `throttled` and `skipped` expose intentional
   budgeting alongside `complete_until_ns`.
5. **Collection.** C sums per-CPU totals and subtracts prior values. CPU
   percent is 100 times delta execution divided by monotonic wall time and
   may exceed 100 across threads. Running snapshots include open time.
   Completed waits are booked on their ending transition. Concurrent map
   reads are approximate, especially near interval boundaries. Event and
   aggregate windows can differ slightly. Thread counters and per-call peaks
   are cumulative. Histograms, counts and totals for syscall types are deltas.
   Log bin zero includes 0 and 1 ns. Bin k covers [2^k, 2^(k+1)) ns,
   saturating at 31. Five benchmark buckets retain their original boundaries.
6. **Presentation.** Python tails complete lines on background threads and
   serves bounded histories over loopback. JavaScript renders the selected
   interval at the chosen cadence. Unknown activity stays gray. Each file
   retains its latest 600 intervals or 24 MiB. IPC totals span the full file.
   Use [the benchmark instructions](bench/README.md) to quantify observer
   impact separately from application behavior.
