"""Unprivileged smoke test. Fake only the privileged collector, never workload data."""
import contextlib
import io
import json
import os
from pathlib import Path
import sys
import time
import unittest
from unittest.mock import patch

if __package__:
    from . import run
else:
    import run


class HarnessTest(unittest.TestCase):
    last_rows: list[dict] = []

    def test_driver(self):
        """Exercise the overhead benchmark driver (5 modes, real gettid workload + live HTTP dashboard)."""
        if not os.getuid():
            self.skipTest("Run as a normal user")
        collector = """
import time
while True:
    print('{"syscall_count":1,"syscall_duration_histogram":[1,0,0,0,0],"dropped":3}',flush=True)
    time.sleep(.5)
"""
        actual_child = run.child
        commands = []

        def intercept(cmd, **kwargs):
            if cmd[0] == "sudo":
                commands.append((Path(cmd[6]).name, cmd[8:]))
                cmd = [sys.executable, "-c", collector]
            return actual_child(cmd, **kwargs)

        out = io.StringIO()
        with patch.object(run, "child", intercept), contextlib.redirect_stdout(out), \
                patch.object(sys, "argv", ["run.py", "--seconds", "2", "--repeat", "1"]):
            run.main()
        rows = [json.loads(line) for line in out.getvalue().splitlines()]
        HarnessTest.last_rows = rows
        self.assertEqual(commands, [("observer", []), ("profiler", ["economy", "1000"]),
                                    ("profiler", ["profile", "1000"]),
                                    ("profiler", ["trace", "1000"]), ("profiler", ["trace", "1000"])])
        n = len(run.MODES)
        self.assertEqual([r["mode"] for r in rows[1:1+n]], run.MODES)
        for row in rows[1:1+n]:
            self.assertGreater(row["calls_s"], 0)
            self.assertEqual(row["samples"] * 256, row["calls"])
            self.assertLessEqual(row["p50_ns"], row["p99_ns"])
            self.assertLessEqual(row["p99_ns"], row["p999_ns"])
        for row in rows[2:1+n]:
            self.assertEqual(row["dropped"], 3 * row["records"])
        self.assertGreater(rows[n]["last_seq"], 1)
        self.assertEqual(rows[1+n]["throughput_loss_percent"], 0)


def main() -> int:
    print("\n")
    print("=== Overhead Benchmark Harness Test (bench/run.py) ===")
    print("Runs the real 2-thread gettid stress workload + live HTTP dashboard across")
    print("all 5 benchmark modes (with mocked BPF collector) and verifies all metrics.")
    print()

    suite = unittest.defaultTestLoader.loadTestsFromTestCase(HarnessTest)
    result = unittest.TestResult()
    t0 = time.monotonic()
    suite.run(result)
    elapsed = time.monotonic() - t0

    if result.failures or result.errors:
        for test, tb in result.failures + result.errors:
            print(f"--- {test} ---")
            print(tb)
        return 1

    sep = "+-----------+--------------+---------+---------+---------+---------+--------+"
    print(sep)
    print(f"| {'Mode':<9} | {'Throughput':>12} | {'p50 ns':>7} | {'p99 ns':>7} | {'p999 ns':>7} | {'Drops':>7} | {'Status':<6} |")
    print(sep)
    for row in HarnessTest.last_rows[1:1+len(run.MODES)]:
        cps = f"{row['calls_s'] / 1e6:.2f} M/s"
        drops = "-" if row.get("dropped") is None else str(row["dropped"])
        print(
            f"| {row['mode']:<9} | {cps:>12} | {row['p50_ns']:>7} | {row['p99_ns']:>7} | "
            f"{row['p999_ns']:>7} | {drops:>7} | {'OK':<6} |"
        )
    print(sep)
    print(f"Summary: {len(run.MODES)}/{len(run.MODES)} benchmark modes verified in {elapsed:.2f}s (PASS)")
    print("\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
