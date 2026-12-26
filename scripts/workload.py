"""Synchronized launch for short-lived benchmark binaries."""
import contextlib
import json
import os
from pathlib import Path
import signal
import subprocess as sp
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
BIN = ROOT / "bazel-bin"
ROLES = ("producer", "consumer")


def validate(path, pid=None):
    rows = []
    fields = {"timestamp", "pid", "syscall_count", "syscall_errors",
              "unmatched_exits", "start_failures"}
    for line in path.read_text().splitlines():
        r = json.loads(line)
        if set(r) != fields | {"syscall_duration_histogram"}:
            raise ValueError(f"{path}: unexpected fields")
        h = r["syscall_duration_histogram"]
        if not isinstance(h, list) or len(h) != 5 or any(
                type(x) is not int or x < 0 for x in h + [r[k] for k in fields]):
            raise ValueError(f"{path}: invalid counters")
        if pid is None:
            pid = r["pid"]
        if not pid or r["pid"] != pid or sum(h) != r["syscall_count"]:
            raise ValueError(f"{path}: inconsistent PID or histogram")
        rows.append(r)
    if not sum(r["syscall_count"] for r in rows):
        raise ValueError(f"{path}: no matched calls")
    return rows


@contextlib.contextmanager
def process(cmd, **kwargs):
    child = sp.Popen(cmd, **kwargs)
    try:
        yield child
    finally:
        if child.poll() is None:
            child.terminate()
            child.send_signal(signal.SIGCONT)  # Deliver pending TERM even at the gate.
            try:
                child.wait(timeout=3)
            except sp.TimeoutExpired:
                child.kill()
                child.wait(timeout=1)


def gated(stack, binary, cwd, *args, stdout=sp.DEVNULL):
    child = stack.enter_context(process([BIN/"observer/gate", binary, *args], cwd=cwd,
                                        stdout=stdout))
    _, status = os.waitpid(child.pid, os.WUNTRACED)
    if not os.WIFSTOPPED(status):
        raise RuntimeError(f"Gate failed: {binary}")
    return child


def attach(stack, args, output, log, check=lambda: None):
    command = (["sudo", "-n"] if os.getuid() else []) + args
    writer = stack.enter_context(output.open("xb"))
    diagnostic = stack.enter_context(log.open("xb"))
    # sudo with use_pty can put the shared foreground tty in raw mode (no ISIG).
    # Collectors never read input. Keep the controlling tty for sudo -n credentials.
    collector = stack.enter_context(process(command, stdin=sp.DEVNULL, stdout=writer, stderr=diagnostic))
    deadline = time.monotonic() + 10
    while collector.poll() is None and time.monotonic() < deadline:
        check()
        if b"Watching PID " in log.read_bytes():
            return collector
        time.sleep(.01)
    raise RuntimeError(f"Collector failed to attach: {log.read_text()[-1500:]}")


def release(children, collectors, update=lambda: None, stagger=False):
    deadline = time.monotonic() + 300
    for role in ROLES:
        children[role].send_signal(signal.SIGCONT)
        if role == "producer":
            if stagger:
                # The supplied CPU SHM mutex uses private futexes. Avoid concurrent access.
                while children[role].poll() is None:
                    if time.monotonic() >= deadline:
                        raise TimeoutError("Producer exceeded deadline")
                    update()
                    time.sleep(.1)
            else:
                time.sleep(.5)
    while True:
        update()
        statuses = [p.poll() for p in children.values()]
        if any(s not in (0, None) for s in statuses):
            raise RuntimeError(f"Workload failed: {statuses}")
        if any(c.poll() not in (None, 0) for c in collectors):
            raise RuntimeError("Collector failed during capture")
        if None not in statuses:
            return
        if time.monotonic() >= deadline:
            raise TimeoutError("Workload exceeded 300 s")
        time.sleep(.05)


def capture(workload, ipc, role, prefix, directory):
    results = ROOT/"results"
    results.mkdir(exist_ok=True)
    target = results/f"{workload}-{ipc}-{role}.json"
    if target.exists():
        validate(target)
        print(f"Keeping {target}")
        return
    with tempfile.TemporaryDirectory(dir=results) as tmp:
        output = Path(tmp)/"data"
        with contextlib.ExitStack() as stack:
            children = {r: gated(stack, BIN/workload/f"{prefix}-{ipc}-{r}",
                                 ROOT/workload/directory) for r in ROLES}
            pid = children[role].pid
            observer = attach(stack, [BIN/"observer/observer", str(pid)], output, Path(tmp)/"log")
            release(children, [observer], stagger=(workload, ipc) == ("cpu-intensive", "shm"))
            time.sleep(1.5)
            if observer.poll() is not None:
                raise RuntimeError("Observer stopped early")
        rows = validate(output, pid)
        os.link(output, target)  # Atomic, never replace an existing experiment.
        print(f"{target.name}: {len(rows)} intervals, {sum(r['syscall_count'] for r in rows)} calls")


if __name__ == "__main__":
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(143))
    capture(*sys.argv[1:])
