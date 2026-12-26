"""Live capture and source selection via real loopback requests."""
import json
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import time
import unittest
import urllib.request

from app import ROOT


class LiveTest(unittest.TestCase):
    def test_pair(self):
        """Stream paired live producer & consumer JSONL files over loopback HTTP."""
        with socket.socket() as sock:
            sock.bind(("127.0.0.1", 0))
            port = sock.getsockname()[1]
        with tempfile.TemporaryDirectory() as tmp:
            files = [Path(tmp) / name for name in ("producer", "consumer")]
            with subprocess.Popen([sys.executable, ROOT / "app.py", "--port", str(port),
                                   "--live", *files], stdout=subprocess.PIPE) as server:
                try:
                    self.assertIn(b"Dashboard", server.stdout.readline())

                    def read(index):
                        url = f"http://127.0.0.1:{port}/data?source={index}"
                        with urllib.request.urlopen(url, timeout=2) as response:
                            return json.load(response)["samples"]

                    for i, path in enumerate(files):
                        row = dict(pid=30+i, syscall_count=1,
                                   syscall_duration_histogram=[1, 0, 0, 0, 0])
                        path.write_text(json.dumps(row))
                    time.sleep(.35)
                    self.assertFalse(read(0))
                    for path in files:
                        with path.open("a") as out:
                            out.write("\n")
                    for _ in range(20):
                        if read(0) and read(1):
                            break
                        time.sleep(.1)
                    self.assertEqual([read(i)[0]["pid"] for i in range(2)], [30, 31])
                finally:
                    server.terminate()
