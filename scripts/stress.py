"""Capture one bounded native scenario with all threads under one profiler."""
import argparse
import contextlib
import errno
import http.server
import json
import os
import signal
import subprocess
import sys
import tempfile
import time
from pathlib import Path
from workload import BIN, ROOT, gated, attach

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("scenario", choices="bursts slow cpu scheduler multiple backpressure memory mixed demo".split(),
                    help="demo cycles through slow, cpu, bursts, scheduler, backpressure and mixed")
parser.add_argument("--seconds", type=int, default=5, choices=range(1, 121), metavar="1-120")
view = parser.add_mutually_exclusive_group()
view.add_argument("--view", action="store_true", help="serve a replay after capture")
view.add_argument("--live", action="store_true", help="serve the dashboard and desktop overlay during capture")
parser.add_argument("--no-open", action="store_true", help="with --live, do not open the overlay or browser")
parser.add_argument("--mode", choices=["trace", "slow", "profile"], default="trace")
parser.add_argument("--port", type=int, default=8767)
args = parser.parse_args()
if args.live:
    sys.path.insert(0, str(ROOT))
    from dashboard.app import Capture, Handler
    from dashboard.lifecycle import Stop, serving
    from monitor import launch
    stop = Stop()
    check = stop.check
else:
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(143))
    check = lambda *_: None


def follow(stream, cap, pid):
    """Forward complete JSON lines from the growing trace to the live dashboard."""
    while True:
        offset = stream.tell()
        line = stream.readline()
        if not line.endswith(b"\n"):
            stream.seek(offset)
            return
        if json.loads(line)["pid"] != pid:
            raise ValueError("Wrong target PID")
        cap.append(line)


def wait(proc, seconds, poll=lambda: None, overlay=None):
    deadline = time.monotonic() + seconds
    while proc.poll() is None:
        check(overlay)
        poll()
        if time.monotonic() >= deadline:
            raise TimeoutError(f"PID {proc.pid} exceeded {seconds} s")
        time.sleep(.1)
    return proc.returncode


def capture(session):
    subprocess.run(["bazel", "build", "//bench:stress", "//observer:gate", "//observer:profiler"],
                   check=True, cwd=ROOT)
    (ROOT/"captures").mkdir(exist_ok=True)
    folder = Path(tempfile.mkdtemp(dir=ROOT/"captures", prefix=args.scenario+"-"))
    trace = folder/"trace.jsonl"
    with contextlib.ExitStack() as stack:
        output = stack.enter_context((folder/"delivery.json").open("xb"))
        target = gated(stack, BIN/"bench/stress", ROOT, args.scenario, str(args.seconds), stdout=output)
        profiler = attach(stack, [BIN/"observer/profiler", str(target.pid), args.mode, "1000"],
                          trace, folder/"collector.log", check=check)
        poll, overlay, server = (lambda: None), None, None
        if args.live:
            try:
                server = http.server.ThreadingHTTPServer(("127.0.0.1", args.port), Handler)
            except OSError as err:
                if err.errno != errno.EADDRINUSE:
                    raise
                server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
            session.enter_context(server)
            cap = Capture(f"{args.scenario} PID {target.pid}")
            server.captures, server.live, server.paired = [cap], True, False
            session.enter_context(serving(server))
            print(f"Live dashboard http://127.0.0.1:{server.server_port}/", flush=True)
            if not args.no_open:
                overlay = launch(session, server.server_port)
            stream = stack.enter_context(trace.open("rb"))
            poll = lambda: follow(stream, cap, target.pid)
        target.send_signal(signal.SIGCONT)
        if wait(target, args.seconds+10, poll, overlay) or wait(profiler, 5, poll, overlay):
            sys.exit("Capture failed. See " + str(folder))
        poll()
    rows = [json.loads(line) for line in trace.read_text().splitlines()]
    if not rows or any(r["pid"] != target.pid for r in rows):
        sys.exit("Missing or incorrect PID")
    summary = json.loads((folder/"delivery.json").read_text())
    summary["seconds"] = args.seconds
    for key in ("slow_count", "context_switches", "dropped", "ring_lost", "invalid",
                "throttled", "skipped", "blocked_ms", "runnable_delay_ms", "minor_faults"):
        values = [r.get(key) for r in rows if r.get(key) is not None]
        summary[key] = round(sum(values), 3) if values else None
    (folder/"summary.json").write_text(json.dumps(summary)+"\n")
    print((folder/"delivery.json").read_text().strip(), trace, flush=True)
    return trace, server, overlay


try:
    with contextlib.ExitStack() as session:
        trace, server, overlay = capture(session)
        if args.live:
            server.live = False
            server.finished = True
            print("Replay ready. Ctrl+C or close the overlay to exit.", flush=True)
            while True:
                check(overlay)
                time.sleep(.1)
except KeyboardInterrupt:
    sys.exit(0)
except (RuntimeError, ValueError, OSError, subprocess.SubprocessError) as exc:
    sys.exit(str(exc))
if args.view:
    os.execl(sys.executable, sys.executable, "-B", ROOT/"dashboard/app.py", trace, "--port", str(args.port))
