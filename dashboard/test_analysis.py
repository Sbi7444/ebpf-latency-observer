import unittest
from summary import analyze
class Analysis(unittest.TestCase):
    def test_loss_and_unknown(self):
        """Verify latency analyzer flags blocking, event drops, and unknown time honestly."""
        e = dict(type="slow", ts=12000000, duration_ns=10000000, run_ns=1,
                 ready_ns=0, blocked_ns=9999999, unknown_ns=0)
        row = dict(events=[e], end_ns=14000000, syscall_count=1,
                   syscall_duration_histogram=[0, 0, 0, 0, 1])
        analyze(row, 0)
        # A successful call that mostly waited is expected blocking, not a critical issue.
        self.assertEqual((e["dominant"], e["confidence"]), ("Blocking", "high"))
        self.assertEqual(row["latency"]["basis"], "blocking expected")
        self.assertLessEqual(row["latency"]["score"], .25)
        analyze(row, 3000000)
        self.assertEqual(e["confidence"], "limited")
        row["dropped"] = 1
        self.assertEqual(analyze(row, 0), row["end_ns"])
        self.assertTrue(e["gap"])
        e["run_ns"] = -1
        analyze(row, 0)
        self.assertEqual((e["dominant"], e["coverage"]), ("Unknown", 0))
        self.assertEqual(row["latency"]["basis"], "no attribution")
        self.assertLessEqual(row["latency"]["score"], .5)
