"""Run as an ordinary user after sudo -v. Only the two BPF binaries use sudo."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time

root = Path(__file__).resolve().parents[1]
bin_dir = root / "bazel-bin/observer"
if not os.getuid():
    sys.exit("Run this script as a normal user after sudo -v")

print("\n")
print("=== Live Kernel eBPF Verification (observer + profiler) ===")
print("Runs real privileged eBPF programs on the live Linux kernel and verifies")
print("captured syscall counts, errors, scheduler transitions, and zero drops.")
print()

print("[1/2] Core Observer (observer.bpf.c via smoke test)")
print("      Runs a target with intentional close(-1) errors (>200), pre-attach")
print("      unmatched exits, and 20ms sleeps to confirm kernel counters work.")
subprocess.run(["sudo", "-n", bin_dir / "smoke"], check=True)
print("      -> PASSED core observer kernel check.")
print()

print("[2/2] Extended Profiler (profiler.bpf.c — trace + scheduler)")
print("      Runs a 2-thread workload with CPU migrations, close(-1) errors,")
print("      8 MiB page faults, pipe writev/read I/O, and 20ms sleeps.")
work = """
import os, time, threading
cpus = sorted(os.sched_getaffinity(0))[:2]
def worker():
    for i in range(60):
        os.sched_setaffinity(0, {cpus[i % len(cpus)]})
        try:
            os.close(-1)
        except OSError:
            pass
        time.sleep(.02)
input()
pages = bytearray(8 * 1024 * 1024)
rx, tx = os.pipe()
assert os.writev(tx, [b"abc", b"xyz"]) == 6
assert os.read(rx, 6) == b"abcxyz"
os.close(rx)
os.close(tx)
thread = threading.Thread(target=worker)
thread.start()
worker()
thread.join()
"""
with tempfile.TemporaryFile() as out, subprocess.Popen(
        [sys.executable, "-c", work], stdin=subprocess.PIPE, text=True) as target:
    with subprocess.Popen(["sudo", "-n", "timeout", "12", bin_dir / "profiler",
                           str(target.pid), "trace", "1000"], stdout=out) as collector:
        for _ in range(100):
            if collector.poll() is not None or os.fstat(out.fileno()).st_size:
                break
            time.sleep(.05)
        target.communicate("\n", timeout=5)
        assert not target.returncode and collector.wait(timeout=12) == 0
    out.seek(0)
    rows = [json.loads(line) for line in out]

total_syscalls = sum(r["syscall_count"] for r in rows)
total_errors = sum(r["syscall_errors"] for r in rows)
total_csw = sum(r["context_switches"] for r in rows)
total_mig = sum(r["cpu_migrations"] for r in rows)
minor_faults = sum(r["minor_faults"] or 0 for r in rows)
read_bytes = sum(r["read_bytes"] for r in rows)
write_bytes = sum(r["write_bytes"] for r in rows)

assert len(rows) >= 2
assert total_errors >= 120
assert total_csw >= 120
if len(os.sched_getaffinity(0)) > 1:
    assert total_mig > 0
if any(r["minor_faults"] is not None for r in rows):
    assert minor_faults > 0
assert read_bytes >= 6
assert write_bytes >= 6
assert any(c["name"] == "writev" and c["bytes"] == 6 for r in rows for c in r["calls"])
events = [e for r in rows for e in r["events"]]
assert {"thread_start", "thread_exit", "wakeup", "running", "blocked", "slow"} <= {e["type"] for e in events}
slow = [e for e in events if e["type"] == "slow"]
assert any(e["blocked_ns"] > 10000000 for e in slow)
for e in slow:
    assert sum(e[k] for k in ("run_ns", "ready_ns", "blocked_ns", "unknown_ns")) == e["duration_ns"]
for row in rows:
    assert row["syscall_count"] == sum(row["syscall_duration_histogram"])
    assert row["syscall_count"] == sum(sum(c["hist"]) for c in row["calls"])
    assert not row["tracking_failures"] and not row["dropped"]

sep = "+--------------------------+--------------+"
print()
print(sep)
print(f"| {'Live Kernel Metric':<24} | {'Captured':>12} |")
print(sep)
for label, val in (
    ("Samples (intervals)", f"{len(rows)}"),
    ("Total syscalls", f"{total_syscalls:,}"),
    ("Syscall errors (>=120)", f"{total_errors:,}"),
    ("Context switches (>=120)", f"{total_csw:,}"),
    ("CPU migrations", f"{total_mig:,}"),
    ("Minor page faults", f"{minor_faults:,}"),
    ("Read / Write bytes", f"{read_bytes:,} / {write_bytes:,}"),
    ("Retained slow calls", f"{len(slow):,}"),
    ("Dropped / Failures", "0 / 0"),
):
    print(f"| {label:<24} | {val:>12} |")
print(sep)
print("Result: PASSED all live observer and profiler kernel checks.")
print("\n")
