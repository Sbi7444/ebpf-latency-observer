from io import BytesIO
import json
import unittest

from app import Capture, LIMIT, synthetic


class ReplayTests(unittest.TestCase):
    def test_baseline(self):
        """Parse baseline observer JSON, aggregate histograms, and count invalid lines."""
        capture = Capture("results/market-data-shm-consumer.json")
        line = b'{"pid":11,"timestamp":123,"syscall_count":7,"syscall_errors":2,"syscall_duration_histogram":[4,0,3,0,0]}'
        capture.read(BytesIO(line + b"\ninvalid\n" + line))
        self.assertEqual(capture.summary()["hist"], [8, 0, 6, 0, 0])
        self.assertEqual(capture.summary()["elapsed"], 2*10**9)
        self.assertEqual(capture.summary()["errors"], 4)
        served = json.loads(capture.packet(1))["samples"]
        # The server adds the latency grade and leaves measured fields untouched.
        self.assertEqual(served[0].pop("latency")["basis"], "no attribution")
        self.assertEqual(served, [json.loads(line)])
        self.assertEqual(capture.invalid, 1)

    def test_bounded_history(self):
        """Keep server memory bounded to the latest 600 samples while tracking total counts."""
        capture = Capture("test")
        for _ in range(LIMIT + 3):
            capture.append(b'{"syscall_count":1,"syscall_duration_histogram":[0,0,0,1,0]}')
        result = json.loads(capture.packet(0))
        self.assertEqual(result["skipped"], 3)
        self.assertEqual(len(result["samples"]), LIMIT)
        self.assertEqual(capture.summary()["count"], LIMIT + 3)
        self.assertEqual(json.loads(capture.packet(result["seq"]))["samples"], [])

    def test_synthetic_decomposition(self):
        """Check synthetic demo mode sums syscall buckets and scheduler breakdowns consistently."""
        for row in json.loads(synthetic().packet(0))["samples"]:
            self.assertEqual(row["mode"], "synthetic")
            self.assertEqual(sum(row["syscall_duration_histogram"]), row["syscall_count"])
            self.assertEqual(sum(sum(c["hist"]) for c in row["calls"]), row["syscall_count"])
            e = row["events"][-1]
            self.assertEqual(e["duration_ns"], sum(e[k] for k in ("run_ns", "ready_ns", "blocked_ns", "unknown_ns")))
