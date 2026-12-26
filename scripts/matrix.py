"""Validate the 18 benchmark combinations. --run fills only absent files."""
from itertools import product
import subprocess
import sys
from workload import ROOT, ROLES, validate

print("\n")
print("=== Benchmark Results Matrix Validation ===")
print("Checks all 18 workload x IPC x role captures in results/ (JSON schema,")
print("histogram sums, non-empty samples, and >=10,000 TCP calls on cpu-intensive/net).")
print()

SEP = "+------------------------------+---------+----------+--------+--------+--------+"
print(SEP)
print(f"| {'Experiment':<28} | {'Samples':>7} | {'Syscalls':>8} | {'Errors':>6} | {'>=1ms':>6} | {'Status':<6} |")
print(SEP)

cases = product(("market-data", "io-intensive", "cpu-intensive"), ("shm", "unix", "net"), ROLES)
complete = 0
total_samples = 0
total_syscalls = 0
total_errors = 0

for workload, ipc, role in cases:
    path = ROOT / "results" / f"{workload}-{ipc}-{role}.json"
    if "--run" in sys.argv and not path.exists():
        subprocess.run([ROOT / "run.sh", workload, ipc, role, "--sync"], cwd=ROOT, check=True)
    if not path.exists():
        print(f"| {path.stem:<28} | {'-':>7} | {'-':>8} | {'-':>6} | {'-':>6} | {'MISS':<6} |", flush=True)
        continue
    rows = validate(path)
    calls = sum(r["syscall_count"] for r in rows)
    errors = sum(r.get("syscall_errors", 0) for r in rows)
    slow = sum(r["syscall_duration_histogram"][3] + r["syscall_duration_histogram"][4] for r in rows)
    if (workload, ipc) == ("cpu-intensive", "net") and calls < 10000:
        raise ValueError(f"{path}: fewer calls than 10,000 individual TCP transfers")
    samples_str = f"{len(rows)}s"
    print(f"| {path.stem:<28} | {samples_str:>7} | {calls:>8,} | {errors:>6,} | {slow:>6,} | {'OK':<6} |", flush=True)
    complete += 1
    total_samples += len(rows)
    total_syscalls += calls
    total_errors += errors

print(SEP)
print(
    f"Summary: {complete}/18 validated | "
    f"{total_samples} samples | {total_syscalls:,} syscalls | {total_errors:,} errors"
)
print("\n")
sys.exit(complete != 18)
