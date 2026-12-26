import json
import unittest
from app import Capture, synthetic
from summary import snapshot


class OverlayTest(unittest.TestCase):
    def test_synthetic_and_empty(self):
        """Check overlay /peek state for empty waiting captures and synthetic demo mode."""
        self.assertEqual(snapshot(Capture("empty"), True)["state"], "Waiting")
        demo = snapshot(synthetic(), False)
        self.assertEqual(demo["state"], "Synthetic")
        self.assertIn("range", demo["label"])

    def test_feed_and_baseline(self):
        """Check overlay /peek p99 formatting, progress, and drop alerts on feed & baseline data."""
        cap = Capture("feed")
        row = dict(pid=4, syscall_count=100, syscall_errors=0,
                   syscall_duration_histogram=[0, 0, 0, 99, 1])
        cap.append(json.dumps(row))
        self.assertEqual(snapshot(cap, False)["value"], "1–10 ms")
        row.update(feed=dict(row=500, rows=10000, symbol="ACET", price=4343,
                             p99_ns=82100, **{"pass": 1}), dropped=2)
        cap.append(json.dumps(row))
        result = snapshot(cap, True)
        self.assertEqual(result["value"], "82.1 µs")
        self.assertEqual(result["progress"], .05)
        self.assertEqual(result["state"], "Live")
        self.assertTrue(result["alert"])
