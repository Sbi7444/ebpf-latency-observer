"""Repeat the same gated Linux workload with different observer configurations."""
import argparse
import contextlib
import json
import os
from pathlib import Path
import platform
import pwd
import signal
import socket
import statistics
import subprocess as sp
import sys
import tempfile
import time
import urllib.request

ROOT = Path(__file__).resolve().parents[1]
MODES = ["none", "baseline", "economy", "profile", "trace", "dashboard"]


def identity(user):
    if os.getuid():
        if user:
            raise SystemExit("--user is for root launches only")
        return {}
    account = pwd.getpwnam(user or os.environ.get("SUDO_USER", "root"))
    if not account.pw_uid:
        raise SystemExit("Pass --user <non-root login> to isolate workload and dashboard")
    return dict(user=account.pw_uid, group=account.pw_gid, extra_groups=[],
                env=dict(os.environ, HOME=account.pw_dir, USER=account.pw_name))


@contextlib.contextmanager
def child(cmd, **kwargs):
    proc = sp.Popen(cmd, **kwargs)
    try:
        yield proc
    finally:
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=3)
            except sp.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=1)
                raise RuntimeError(f"Failed to stop {cmd}")


def wait_ready(proc, check):
    limit = time.monotonic() + 8
    while proc.poll() is None:
        if check():
            return
        if time.monotonic() >= limit:
            break
        time.sleep(0.05)
    raise RuntimeError(f"No data from {proc.args}, exit={proc.poll()}")


def dashboard_port():
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


def poll(port, seq):
    url = f"http://127.0.0.1:{port}/data?source=0&after={seq}"
    with urllib.request.urlopen(url, timeout=1) as response:
        return json.load(response)["seq"]


def run_trial(folder, mode, args, user):
    capture = folder / "sample.jsonl"
    observer = dashboard = None
    seq = polls = 0
    with contextlib.ExitStack() as stack:
        spawn = lambda *a, **kw: stack.enter_context(child(*a, **kw))
        work = spawn([folder / "bin/probe", str(args.seconds)], stdin=sp.PIPE,
                     stdout=sp.PIPE, **user)
        if mode != "none":
            binary = "observer" if mode == "baseline" else "profiler"
            cmd = ["timeout", "-k", "2", str(args.seconds + 25),
                   ROOT / "bazel-bin/observer" / binary, str(work.pid)]
            if mode != "baseline":
                submode = mode if mode in ("profile", "economy") else "trace"
                cmd.extend([submode, "1000"])
            if os.getuid():
                cmd = ["sudo", "-n"] + cmd
            output = stack.enter_context(capture.open("wb"))
            capture.chmod(0o644)
            observer = spawn(cmd, stdin=sp.DEVNULL, stdout=output)
            wait_ready(observer, lambda: b"\n" in capture.read_bytes())

        if mode == "dashboard":
            port = dashboard_port()
            dashboard = spawn([sys.executable, ROOT / "dashboard/app.py",
                               "--live", capture, "--port", str(port)],
                              stdout=sp.DEVNULL, **user)

            def ready():
                try:
                    return poll(port, 0) > 0
                except OSError:
                    return False

            wait_ready(dashboard, ready)

        work.stdin.write(b"g")
        work.stdin.close()
        limit = time.monotonic() + args.seconds + 5
        while work.poll() is None:
            if time.monotonic() > limit:
                raise RuntimeError("Workload stalled")
            if dashboard:
                seq = poll(port, seq)
                polls += 1
            time.sleep(0.25)

        if work.returncode or (observer and observer.poll() not in (None, 0)):
            raise RuntimeError(f"{mode} did not complete")
        row = json.loads(work.stdout.read())
        work.stdout.close()
        row["calls_s"] = round(row["calls"] * 1e9 / row["wall_ns"])
        row["mode"] = mode
        if dashboard:
            if dashboard.poll() is not None or not seq:
                raise RuntimeError("No dashboard samples")
            row.update(polls=polls, last_seq=seq)

    if observer:
        # A stop during serialization can leave a partial trailing line.
        lines = capture.read_bytes().split(b"\n")[:-1]
        records = [json.loads(line) for line in lines]
        if len(records) < 2:
            raise RuntimeError("No complete observer interval after readiness")
        row["records"] = len(records)
        drops = [r["dropped"] for r in records if "dropped" in r]
        row["dropped"] = sum(drops) if drops else None
        row["reported_calls"] = sum(r.get("syscall_count", 0) for r in records)
        if mode != "baseline" and not row["reported_calls"]:
            raise RuntimeError("No attributed syscalls in advanced mode")
    return row


def emit(**record):
    print(json.dumps(record), flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--modes", nargs="+", choices=MODES, default=MODES)
    parser.add_argument("--seconds", type=int, default=3, choices=range(2, 61))
    parser.add_argument("--repeat", type=int, default=3)
    parser.add_argument("--user")
    args = parser.parse_args()
    if args.repeat < 1:
        parser.error("repeat must be positive")
    user = identity(args.user)
    rows = []
    os.chdir(ROOT)
    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        folder.chmod(0o711)
        bindir = folder / "bin"
        bindir.mkdir()
        if user:
            os.chown(bindir, user["user"], user["group"])
        sp.run(["gcc", "-O2", "-Wall", "-Wextra", "-Werror", "-pthread",
                "bench/probe.c", "-o", bindir / "probe"], check=True, **user)
        emit(kernel=platform.release(), arch=platform.machine(),
             cpus=len(os.sched_getaffinity(0)), seconds=args.seconds,
             threads=2, threshold_us=1000, repeat=args.repeat,
             compiler=sp.check_output(["gcc", "-dumpfullversion"], **user).decode().strip())
        for trial in range(args.repeat):
            i = trial % len(args.modes)
            for mode in args.modes[i:] + args.modes[:i]:
                row = run_trial(folder, mode, args, user)
                emit(trial=trial + 1, **row)
                rows.append(row)
    medians = {mode: statistics.median(r["calls_s"] for r in rows if r["mode"] == mode)
               for mode in args.modes}
    for mode, value in medians.items():
        loss = round(100 * (1 - value / medians["none"]), 2) if "none" in medians else None
        emit(mode=mode, median_calls_s=value, throughput_loss_percent=loss)


if __name__ == "__main__":
    signal.signal(signal.SIGINT, signal.default_int_handler)
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(143))
    try:
        main()
    except KeyboardInterrupt:
        pass
