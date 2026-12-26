import http.server
import json
import threading
import unittest
import urllib.request
from app import Capture, Handler, LIMIT


class SyncTest(unittest.TestCase):
    def test_follow_pause_and_resume(self):
        """Verify live pause/seek pins the displayed sample while background capture continues."""
        cap = Capture("example")
        def add(count):
            cap.append(json.dumps(dict(syscall_count=count, syscall_duration_histogram=[count,0,0,0,0])))
        add(42)
        add(43)
        with http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
            server.live = True
            server.captures = [cap, Capture("other")]
            threading.Thread(target=server.serve_forever, daemon=True).start()
            url = f"http://127.0.0.1:{server.server_port}/"
            def get(path):
                with urllib.request.urlopen(url + path, timeout=2) as res:
                    return json.load(res)
            def select(seq):
                request = urllib.request.Request(url+"cursor", json.dumps(dict(
                    source=0, selected=seq, paused=seq is not None)).encode(),
                    headers={"X-Observer": "1"})
                with urllib.request.urlopen(request, timeout=2) as res:
                    self.assertEqual(res.status, 204)
            try:
                select(1)
                self.assertEqual(get("peek")["rate"], "42")
                self.assertFalse(get("cursor?source=1")["paused"])
                select(2)
                for _ in range(LIMIT+1):
                    add(99)
                self.assertGreater(get("data")["seq"], 2)
                self.assertEqual(get("peek")["rate"], "43")
                self.assertTrue(get("peek")["paused"])
                select(None)
                self.assertFalse(get("peek")["paused"])
                self.assertEqual(get("peek")["rate"], "99")
            finally:
                server.shutdown()
