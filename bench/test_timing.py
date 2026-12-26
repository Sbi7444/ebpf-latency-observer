"""Check the real unprivileged WSL replay against the dashboard input contract."""
import json
from pathlib import Path
import unittest
from dashboard.app import Capture


class TimingTest(unittest.TestCase):
    def test_recording(self):
        capture = Capture("wsl")
        with Path(__file__).with_name("wsl-timing.jsonl").open("rb") as stream:
            capture.read(stream)
        self.assertEqual(capture.seq, 6)
        self.assertFalse(capture.invalid)
        for row in json.loads(capture.packet(0))["samples"]:
            self.assertEqual(row["mode"], "userspace timing only")
            self.assertEqual(sum(row["syscall_duration_histogram"]), row["syscall_count"])
            self.assertEqual(row["syscall_count"], sum(sum(x["hist"]) for x in row["calls"]))
            self.assertTrue(row["syscall_errors"] and row["events"])
            for event in row["events"]:
                self.assertEqual(event["unknown_ns"], event["duration_ns"])
