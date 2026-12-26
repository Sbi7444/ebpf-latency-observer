"""Run a local collector, eBPF Latency Observer server and Windows desktop overlay together."""
import argparse
import contextlib
import http.server
import os
from pathlib import Path
import signal
import subprocess
import tempfile
import threading
import time

from app import Capture, Handler, ROOT
from lifecycle import Stop, desktop, serving

REPO = ROOT.parent


@contextlib.contextmanager
def collector(pid):
    with tempfile.TemporaryDirectory(prefix="observer-") as work, contextlib.ExitStack() as stack:
        if pid is None:
            binary = Path(work) / "feed"
            subprocess.run(["cc", "-O2", REPO / "bench/feed.c", "-o", binary], check=True)
            data = stack.enter_context((REPO / "market-data/updates__10k.txt").open("rb"))
            cmd = [binary, "10000", "0"]
        else:
            if pid <= 0:
                raise SystemExit("Supply a positive Linux PID")
            os.kill(pid, 0)
            subprocess.run(["bazel", "build", "//observer:profiler"], cwd=REPO, check=True)
            subprocess.run(["sudo", "-v"], check=True)
            data = subprocess.DEVNULL
            cmd = ["sudo", "-n", REPO / "bazel-bin/observer/profiler", str(pid), "trace", "1000"]
        proc = subprocess.Popen(cmd, stdin=data, stdout=subprocess.PIPE, start_new_session=pid is None)
        try:
            yield proc
        finally:
            # Close our collector only. The monitored PID belongs to the user.
            if pid is None:
                # The feed forks its own producer. Both belong to this session.
                with contextlib.suppress(ProcessLookupError):
                    os.killpg(proc.pid, signal.SIGTERM)
            elif proc.poll() is None:
                proc.terminate()
            try:
                proc.wait(timeout=4)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=1)
            proc.stdout.close()


def run(args):
    stop = Stop()
    with http.server.ThreadingHTTPServer(("127.0.0.1", args.port), Handler) as server:
        server.live = True
        cap = Capture("10k market example" if args.pid is None else f"Profiler PID {args.pid}")
        server.captures = [cap]
        with collector(args.pid) as proc:
            reader = threading.Thread(target=cap.read, args=(proc.stdout,), daemon=True)
            reader.start()
            deadline = time.monotonic() + 10
            while not cap.seq:
                stop.check()
                if not reader.is_alive() or time.monotonic() >= deadline:
                    raise SystemExit("No samples from collector. Check its diagnostics above.")
                time.sleep(.05)
            with serving(server), contextlib.ExitStack() as stack:
                print(f"Live dashboard http://127.0.0.1:{server.server_port}/", flush=True)
                overlay = None
                if args.overlay:
                    overlay = stack.enter_context(desktop(args.overlay, server.server_port, args.check))
                while reader.is_alive():
                    stop.check(overlay)
                    reader.join(.1)
                if proc.wait(timeout=2):
                    raise RuntimeError("Collector failed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pid", type=int, help="trace this existing WSL process instead of running the example")
    parser.add_argument("--port", type=int, default=8767)
    parser.add_argument("--overlay", help="absolute local Windows path to overlay.ps1")
    parser.add_argument("--check", action="store_true", help="exercise the desktop renderer and exit")
    try:
        run(parser.parse_args())
    except KeyboardInterrupt:
        pass
    except (OSError, RuntimeError, subprocess.SubprocessError) as error:
        raise SystemExit(f"eBPF Latency Observer: {error}") from error
