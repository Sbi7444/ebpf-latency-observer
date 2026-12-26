"""Run both benchmark processes with independent eBPF streams on one clock."""
import argparse
import contextlib
import errno
import http.server
import json
import os
from pathlib import Path
import shutil
import subprocess as sp
import sys
import tempfile
import time

from workload import ROOT, BIN, ROLES, gated, attach, release, process
sys.path.insert(0, str(ROOT))
from dashboard.app import Capture, Handler
from dashboard.lifecycle import Stop, desktop, serving


def launch(session, port):
    url = f"http://127.0.0.1:{port}/"
    ps = shutil.which("powershell.exe")
    if ps:
        local = ROOT.name + "/ObserverDesktop/overlay.ps1"
        path = Path(os.getenv("OBSERVER_OVERLAY", "/mnt/c/Users/seby7/OneDrive/Documente/ChatGPT/" + local))
        if path.is_file():
            win = sp.check_output(["wslpath", "-w", path], text=True, timeout=3).strip()
            return session.enter_context(desktop(win, port))
        cmd = [ps, "-NoProfile", "-Command", f"Start-Process '{url}'"]
    elif os.getenv("DISPLAY") or os.getenv("WAYLAND_DISPLAY"):
        cmd = [sys.executable, "-m", "webbrowser", url]
    else:
        return None
    session.enter_context(process(cmd, stdin=sp.DEVNULL, stdout=sp.DEVNULL, start_new_session=True))


def monitor(args):
    stop = Stop()
    with contextlib.ExitStack() as session:
        try:
            server = http.server.ThreadingHTTPServer(("127.0.0.1", args.port), Handler)
        except OSError as err:
            if err.errno != errno.EADDRINUSE:
                raise
            server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        session.enter_context(server)
        caps = {r: Capture(f"{args.workload}-{args.ipc}-{r}") for r in ROLES}
        server.captures = sorted(caps.values(), key=lambda c: not c.name.endswith(args.role))
        server.live = True
        server.paired = True
        base = ROOT/"captures"
        base.mkdir(exist_ok=True)
        folder = Path(tempfile.mkdtemp(dir=base, prefix=f"{args.workload}-{args.ipc}-"))
        print("Capture directory", folder, flush=True)
        with contextlib.ExitStack() as stack:
            children = {r: gated(stack, BIN/args.workload/f"{args.prefix}-{args.ipc}-{r}",
                                 ROOT/args.workload/args.directory) for r in ROLES}
            collectors, streams = {}, {}
            for r, child in children.items():
                print(r, child.pid, flush=True)
                output = folder/f"{r}.jsonl"
                cmd = [BIN/"observer/profiler", str(child.pid), args.mode, str(args.threshold_us)]
                collectors[r] = attach(stack, cmd, output, folder/f"{r}.log", check=stop.check)
                streams[r] = stack.enter_context(output.open("rb"))

            def update():
                stop.check(overlay)
                for r, stream in streams.items():
                    while True:
                        offset = stream.tell()
                        line = stream.readline()
                        if not line.endswith(b"\n"):
                            stream.seek(offset)
                            break
                        if json.loads(line)["pid"] != children[r].pid:
                            raise ValueError("Wrong target PID")
                        caps[r].append(line)

            session.enter_context(serving(server))
            print(f"Live dashboard http://127.0.0.1:{server.server_port}/", flush=True)
            overlay = None
            if not args.no_open and not args.capture_only:
                overlay = launch(session, server.server_port)
            stop.check(overlay)
            release(children, collectors.values(), update,
                    stagger=(args.workload, args.ipc) == ("cpu-intensive", "shm"))
            for collector in collectors.values():
                deadline = time.monotonic() + 5
                while collector.poll() is None:
                    stop.check(overlay)
                    if time.monotonic() >= deadline:
                        raise TimeoutError("Profiler failed to finish")
                    time.sleep(.05)
                if collector.returncode:
                    raise RuntimeError("Profiler failed. See capture logs.")
            update()
            for r, cap in caps.items():
                if cap.invalid or not cap.calls:
                    raise RuntimeError(f"Incomplete {r} capture")
                print(r, cap.calls, "calls", cap.seq, "samples", flush=True)
        server.live = False
        server.finished = True
        if args.keep_replay:
            print("Replay ready. Ctrl+C or close the overlay to exit.", flush=True)
            while True:
                stop.check(overlay)
                time.sleep(.1)
        else:
            print("Capture complete. Use --keep-replay to stay in replay.", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ["workload", "ipc", "role", "prefix", "directory"]:
        parser.add_argument(name)
    parser.add_argument("--mode", choices=["trace", "slow", "profile"], default="trace")
    parser.add_argument("--port", type=int, default=8767)
    parser.add_argument("--no-open", action="store_true")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--capture-only", action="store_true")
    mode.add_argument("--keep-replay", action="store_true", help="keep serving replay after capture")
    parser.add_argument("--threshold-us", type=int, default=1000)
    try:
        monitor(parser.parse_args())
    except KeyboardInterrupt:
        pass
    except (RuntimeError, ValueError, OSError, sp.SubprocessError) as exc:
        sys.exit(str(exc))
