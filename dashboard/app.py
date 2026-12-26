"""Loopback-only viewer for trusted observer JSON Lines captures."""
import argparse
import collections
import http.server
import json
import math
import os
from pathlib import Path
import sys
import threading
import time
from urllib.parse import parse_qs, urlsplit

if __package__:
    from .lifecycle import Stop
    from .summary import snapshot, analyze, timeline
else:
    from lifecycle import Stop
    from summary import snapshot, analyze, timeline

ROOT = Path(__file__).resolve().parent
LIMIT = 600
MAX_LINE = 4 << 20


class Capture:
    def __init__(self, path):
        self.name = Path(path).name
        self.rows = collections.deque()
        self.timeline = collections.deque(maxlen=600)
        self.lock = threading.Lock()
        self.seq = self.invalid = self.size = 0
        # A pinned display retains one sample even after the history wraps.
        self.gap = None
        self.pin = None
        self.paused = False
        self.revision = 0
        self.hist = [0] * 5
        self.elapsed = self.calls = self.errors = 0

    def append(self, raw):
        try:
            row = json.loads(raw)
            if not isinstance(row, dict):
                raise ValueError
            hist = row["syscall_duration_histogram"]
            if len(hist) != 5 or not all(type(v) is int and v >= 0 for v in hist):
                raise ValueError
            count = int(row["syscall_count"])
            errors = int(row.get("syscall_errors", 0))
            elapsed = int(row.get("elapsed_ns", 10**9))
            if elapsed <= 0 or count < 0 or errors < 0:
                raise ValueError
            start = row.get("end_ns", 0) - elapsed
            gap = analyze(row, self.gap if self.gap is not None else start)
            point = timeline(row)
            encoded = json.dumps(row, separators=(",", ":"), allow_nan=False).encode()
        except (AttributeError, ValueError, KeyError, TypeError, RecursionError, OverflowError):
            self.gap = None
            self.invalid += 1
            return
        with self.lock:
            self.gap = gap
            self.seq += 1
            self.rows.append(encoded)
            if point:
                self.timeline.append(point)
            self.size += len(encoded)
            while len(self.rows) > LIMIT or self.size > 24 << 20:
                self.size -= len(self.rows.popleft())
            self.elapsed += elapsed
            self.calls += count
            self.errors += errors
            self.hist = [a + b for a, b in zip(self.hist, hist)]

    def read(self, stream, live=False):
        pending = b""
        oversized = False
        while True:
            part = stream.readline(MAX_LINE + 1)
            if not part and live:
                time.sleep(0.1)
                continue
            if len(part) + len(pending) > MAX_LINE:
                oversized = True
            if not oversized:
                pending += part
            if part.endswith(b"\n") or not part:
                if oversized:
                    self.gap = None
                    self.invalid += 1
                elif pending.strip():
                    self.append(pending)
                pending = b""
                oversized = False
            if not part:
                return

    def follow(self, path):
        while True:
            try:
                with path.open("rb") as stream:
                    self.read(stream, True)
            except FileNotFoundError:
                time.sleep(0.25)

    def select(self, seq, paused):
        with self.lock:
            if seq is None:
                self.pin = None
            elif not self.pin or seq != self.pin[0]:
                if not self.seq - len(self.rows) < seq <= self.seq:
                    raise IndexError
                self.pin = (seq, self.rows[seq - self.seq - 1])
            self.paused = paused
            self.revision += 1

    def cursor(self):
        with self.lock:
            return dict(revision=self.revision, paused=self.paused,
                        selected=self.pin[0] if self.pin else None)

    def packet(self, after):
        with self.lock:
            start = max(self.seq - len(self.rows), after)
            skipped = max(0, start - after)
            metadata = dict(seq=self.seq, skipped=skipped, invalid=self.invalid, retained=len(self.rows))
            rows = list(self.rows)[start - self.seq + len(self.rows):]
        return json.dumps(metadata).encode()[:-1] + b',"samples":[' + b','.join(rows) + b']}'

    def summary(self):
        with self.lock:
            return dict(name=self.name, count=self.calls, errors=self.errors,
                        elapsed=self.elapsed, hist=self.hist, samples=self.seq)


def synthetic():
    source = Capture("Synthetic market feed")
    for n in range(1, 61):
        end = n * 10**9
        count = int(12500 + 3200*math.sin(n/4) + 850*math.sin(n))
        delay = int(6 + 4*math.cos(n/3)) * 10**6
        duration = delay + 2500000
        start = end - duration - 1000000
        events = [dict(ts=start+t, tid=801, cpu=cpu, type=kind)
                  for t, cpu, kind in [(0, 2, "running"), (1000000, 2, "blocked"),
                                       (1000000+delay, 2, "wakeup"),
                                       (1200000+delay, 3, "migrate"),
                                       (2000000+delay, 3, "running")]]
        events.append(dict(ts=start+duration, tid=801, cpu=3, type="slow", id=0,
                           ret=128, duration_ns=duration, run_ns=1500000,
                           ready_ns=1000000, blocked_ns=delay, unknown_ns=0))
        calls = []
        for number, name, size, ns in [(0, "read", count, 1700), (1, "write", count//2, 3500)]:
            hist = [0] * 32
            hist[ns.bit_length()-1] = size
            if not number:
                hist[duration.bit_length()-1] += 1
            calls.append(dict(id=number, name=name, count=sum(hist), errors=0,
                              total_ns=size*ns+(0 if number else duration),
                              max_ns=ns if number else 12500000, hist=hist))
        source.append(json.dumps(dict(
            timestamp=1700000000+n, end_ns=end, elapsed_ns=10**9, pid=800,
            mode="synthetic", syscall_count=count+count//2+1, syscall_errors=0,
            syscall_duration_histogram=[count+count//2, 0, 0, int(duration<10**7),
                                        int(duration>=10**7)],
            cpu_percent=18+7*math.sin(n/2), context_switches=110+n, cpu_migrations=1,
            slow_count=1, dropped=0, tracking_failures=0, events=events, calls=calls,
            threads=[dict(tid=801, state="running", cpu=3, run_ns=n*150000000,
                          ready_ns=n*1000000, blocked_ns=n*849000000,
                          switches=n*100, migrations=n, errors=0),
                     dict(tid=800, state="blocked", cpu=1)])))
    return source


class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_POST(self):
        # A custom header keeps unrelated sites from submitting form posts.
        if self.path != "/cursor" or self.headers.get("X-Observer") != "1":
            return self.send_error(403)
        try:
            length = int(self.headers.get("Content-Length", "0"))
            if not 0 < length <= 512:
                raise ValueError
            req = json.loads(self.rfile.read(length))
            index, seq, paused = req["source"], req["selected"], req["paused"]
            if type(index) is not int or index < 0 or type(paused) is not bool:
                raise ValueError
            if (seq is not None and type(seq) is not int) or (paused and seq is None):
                raise ValueError
            cap = self.server.captures[index]
            cap.select(seq, paused)
        except (AttributeError, ValueError, KeyError, TypeError, IndexError):
            return self.send_error(400)
        self.send_response(204)
        self.end_headers()

    def do_GET(self):
        url = urlsplit(self.path)
        captures = self.server.captures
        mime = "application/json"
        if url.path == "/pair":
            tracks = []
            if getattr(self.server, "paired", False):
                for cap in captures:
                    with cap.lock:
                        tracks.append(dict(name=cap.name, points=list(cap.timeline)))
            body = json.dumps(tracks).encode()
        elif url.path == "/sources":
            body = json.dumps(dict(live=self.server.live, paired=getattr(self.server, "paired", False),
                                   files=[item.summary() for item in captures])).encode()
        elif url.path in ("/data", "/peek", "/cursor"):
            params = parse_qs(url.query)
            try:
                index = int(params.get("source", ["0"])[0])
                after = int(params.get("after", ["0"])[0])
                if index < 0 or after < 0:
                    raise ValueError
                if url.path == "/cursor":
                    body = json.dumps(captures[index].cursor()).encode()
                elif url.path == "/peek":
                    body = json.dumps(snapshot(captures[index], self.server.live)).encode()
                else:
                    body = captures[index].packet(after)
                    if getattr(self.server, "finished", False):
                        body = body[:-1] + b',"finished":true}'
            except (ValueError, IndexError):
                return self.send_error(400)
        elif url.path in ("/", "/view.js", "/style.css", "/overlay.html"):
            mime = {"/": "text/html", "/overlay.html": "text/html", "/view.js": "text/javascript", "/style.css": "text/css"}[url.path]
            body = (ROOT / (url.path[1:] or "index.html")).read_bytes()
        else:
            return self.send_error(404)
        self.send_response(200)
        self.send_header("Content-Type", mime + "; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.end_headers()
        try:
            self.wfile.write(body)
        except (BrokenPipeError, ConnectionResetError):
            pass


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("files", nargs="*", type=Path)
    parser.add_argument("--port", type=int, default=8765)
    options = parser.add_mutually_exclusive_group()
    options.add_argument("--live", action="store_true", help="follow append-only captures")
    options.add_argument("--demo", action="store_true", help="show synthetic data")
    args = parser.parse_args()
    if args.demo and args.files or not args.demo and not args.files:
        parser.error("Choose --demo, --live FILE [FILE ...], or FILE [FILE ...]")
    stop = Stop()
    server = http.server.ThreadingHTTPServer(("127.0.0.1", args.port), Handler)
    server.live = args.live
    server.paired = (len(args.files) == 2 and args.files[0].parent == args.files[1].parent
                     and {f.name for f in args.files} == {"producer.jsonl", "consumer.jsonl"})
    server.captures = [synthetic()] if args.demo else []
    for path in args.files:
        cap = Capture(path)
        if args.live and str(path) == "-":
            cap.name = "Standard input"
            # Keep the daemon reader off sys.stdin's shutdown-time buffer lock.
            stream = os.fdopen(os.dup(sys.stdin.fileno()), "rb")
            threading.Thread(target=cap.read, args=(stream,), daemon=True).start()
        elif args.live:
            threading.Thread(target=cap.follow, args=(path,), daemon=True).start()
        else:
            with path.open("rb") as stream:
                cap.read(stream)
        server.captures.append(cap)
    mode = "Live" if args.live else "Replay"
    print(f"{mode} Dashboard at http://127.0.0.1:{server.server_port}/", flush=True)
    try:
        server.timeout = .1
        while not stop.requested:
            server.handle_request()
    finally:
        server.server_close()


if __name__ == "__main__":
    main()
