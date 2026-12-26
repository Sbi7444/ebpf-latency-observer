"""Continuous latency grading shared by the dashboard and both overlays."""
import json
import os
import subprocess
import sys
import unittest

from app import Capture
from summary import GRAY, STOPS, grade, position, shade, snapshot, thresholds


def slow(run=0, ready=0, blocked=0, unknown=0, ret=0):
    return dict(type="slow", ts=10**9, tid=1, cpu=0, id=0, ret=ret, run_ns=run, ready_ns=ready,
                blocked_ns=blocked, unknown_ns=unknown, duration_ns=run+ready+blocked+unknown)


def row(p99_bucket, events=(), mode="trace", **extra):
    hist = [0] * 32
    hist[p99_bucket] = 100
    return dict(pid=7, mode=mode, end_ns=2*10**9, elapsed_ns=10**9, syscall_count=100,
                syscall_duration_histogram=[100, 0, 0, 0, 0], slow_count=len(events),
                calls=[dict(id=0, name="read", count=100, errors=0, total_ns=1, max_ns=1, hist=hist)],
                events=list(events), **extra)


class Gradient(unittest.TestCase):
    def test_stops_and_interpolation(self):
        """Verify logarithmic latency scale, color stops, and midpoint RGB interpolation."""
        self.assertEqual([shade(i/4) for i in range(5)], STOPS)
        self.assertEqual(shade(None), GRAY)
        self.assertEqual(shade(-1), STOPS[0])
        self.assertEqual(shade(2), STOPS[-1])
        # Halfway from green to yellow is the channel average.
        self.assertEqual(shade(.125), "#80AB29")
        # Logarithmic between thresholds: 10^2.5 µs sits halfway from 100 µs to 1 ms.
        self.assertAlmostEqual(position(10**5.5, "syscall"), .125)
        self.assertEqual(position(1, "syscall"), 0)
        self.assertEqual(position(10**12, "syscall"), 1)
        values = [position(10**(3+k/10), "runnable") for k in range(60)]
        self.assertEqual(values, sorted(values))
        self.assertGreater(len(set(values)), 30)

    def test_blocking_needs_evidence(self):
        """Cap expected blocking at yellow while escalating failed calls and unattributed tails."""
        # p99 of 2^25 ns is far above the red threshold, but the slow calls only waited.
        waiting = grade(row(24, [slow(run=20_000, blocked=30_000_000)]))
        self.assertLessEqual(waiting["score"], .25)
        self.assertEqual(waiting["basis"], "blocking expected")
        # The same wait counts when the call failed.
        failed = grade(row(24, [slow(run=20_000, blocked=30_000_000, ret=-110)]))
        self.assertGreater(failed["score"], .75)
        # Baseline histograms cannot separate waiting from work.
        baseline = grade(dict(syscall_count=1, syscall_duration_histogram=[0, 0, 0, 0, 1]))
        self.assertEqual((baseline["score"], baseline["basis"]), (.5, "no attribution"))

    def test_runnable_delay_is_latency(self):
        """Escalate runnable delay severity independently from raw syscall p99 tail color."""
        level = grade(row(20, [slow(run=1_000_000, ready=20_000_000, blocked=10_000_000)]))
        self.assertEqual(level["metric"], "Runnable delay")
        self.assertGreater(level["score"], .75)
        # The p99 chart keeps its own color, which stays below the overall grade.
        self.assertNotEqual(level["tail"], level["color"])

    def test_unavailable_is_gray(self):
        """Return gray and unavailable severity when a sample has zero syscall observations."""
        level = grade(dict(syscall_count=0, syscall_duration_histogram=[0]*5))
        self.assertEqual((level["score"], level["color"], level["tail"]), (None, GRAY, GRAY))
        self.assertEqual(level["severity"], "unavailable")

    def test_quiet_trace_is_measured(self):
        """Grade low-latency profiler traces as normal green with no warning basis."""
        level = grade(row(9))
        self.assertEqual((level["basis"], level["severity"]), ("", "normal"))
        self.assertEqual(level["color"], STOPS[0])

    def test_capture_and_snapshot_carry_grade(self):
        """Propagate server latency grade and tint to stored samples, /peek, and 10k feed."""
        cap = Capture("graded")
        cap.append(json.dumps(row(24, [slow(ready=40_000_000)])))
        stored = json.loads(cap.packet(0))["samples"][0]["latency"]
        peek = snapshot(cap, True)
        self.assertEqual(stored["color"], STOPS[-1])
        self.assertEqual((peek["color"], peek["severity"], peek["metric"]),
                         (STOPS[-1], "critical", "Runnable delay"))
        self.assertEqual(peek["tint"], stored["tail"])
        feed = dict(pid=1, syscall_count=1, syscall_duration_histogram=[1, 0, 0, 0, 0],
                    feed=dict(p99_ns=80_000, row=1, rows=2, symbol="A", price=1, **{"pass": 1}))
        cap.append(json.dumps(feed))
        self.assertEqual(snapshot(cap, True)["metric"], "Delivery p99")
        capped = row(9, throttled=100, skipped=5, dropped=0)
        cap.append(json.dumps(capped))
        peek_capped = snapshot(cap, True)
        self.assertEqual((peek_capped["lost"], peek_capped["capped"], peek_capped["alert"]), (0, 105, False))
        dropped = row(9, dropped=2, throttled=0)
        cap.append(json.dumps(dropped))
        peek_dropped = snapshot(cap, True)
        self.assertEqual((peek_dropped["lost"], peek_dropped["alert"], peek_dropped["severity"]), (2, True, "normal"))

    def test_configurable_thresholds(self):
        """Validate custom OBSERVER_THRESHOLDS JSON overrides and reject malformed configs."""
        self.assertEqual(thresholds('{"runnable":[1,2,3,4,5]}')["runnable"], [1, 2, 3, 4, 5])
        for bad in ('{"runnable":[5,4,3,2,1]}', '{"other":[1,2,3,4,5]}', '{"syscall":[1,2]}', '[]'):
            with self.assertRaises(ValueError):
                thresholds(bad)
        env = dict(os.environ, OBSERVER_THRESHOLDS='{"syscall":[1,2,3,4,5]}')
        out = subprocess.run([sys.executable, "-B", "-c", "import summary; print(summary.position(5000, 'syscall'))"],
                             cwd=os.path.dirname(__file__), env=env, capture_output=True, text=True, check=True)
        self.assertEqual(out.stdout.strip(), "1.0")
