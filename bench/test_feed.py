import json
from pathlib import Path
import subprocess
import tempfile
import unittest
from dashboard.app import Capture

ROOT = Path(__file__).resolve().parents[1]


class FeedTest(unittest.TestCase):
    def test_two_passes(self):
        path = ROOT / "market-data/updates__10k.txt"
        lines = path.read_text().splitlines()
        self.assertEqual(len(lines), 10000)
        cap = Capture(path)
        with tempfile.TemporaryDirectory() as tmp, path.open("rb") as stream:
            binary = Path(tmp) / "feed"
            subprocess.run(["cc", "-Wall", "-Wextra", "-Werror", "-O2",
                            ROOT / "bench/feed.c", "-o", binary], check=True)
            with subprocess.Popen([binary, "0", "2"], stdin=stream, stdout=subprocess.PIPE) as proc:
                cap.read(proc.stdout)
                self.assertEqual(proc.wait(), 0)
        self.assertEqual((cap.seq, cap.invalid, cap.calls), (200, 0, 20000))
        for i, row in enumerate(json.loads(cap.packet(0))["samples"]):
            f = row["feed"]
            self.assertEqual(f["pass"], 1 + i // 100)
            self.assertEqual(f["row"], 100 * (1 + i % 100))
            self.assertEqual(lines[f["row"]-1], f'{f["symbol"]} {f["price"]}')
            self.assertGreaterEqual(f["p99_ns"], f["median_ns"])
            self.assertEqual(sum(row["calls"][0]["hist"]), 100)
