"""Normal-user integration test after sudo -v. Optional Windows rendering."""
import json
import os
from pathlib import Path
import signal
import socket
import subprocess as sp
import sys
import tempfile
import termios
import time
from urllib.parse import urlsplit
from urllib.request import urlopen

root = Path(__file__).resolve().parents[1]
if os.getuid() == 0:
    sys.exit("Run this test as your ordinary user after sudo -v")


def fetch(route):
    with urlopen(url + route, timeout=3) as response:
        return json.load(response)


results: list[tuple[str, str, str]] = []
t0 = time.monotonic()

with socket.socket() as busy:
    busy.bind(("127.0.0.1", 0))
    busy.listen()
    port = busy.getsockname()[1]
    cmd = ["./run.sh", "market-data", "unix", "--ui", "--no-open", "--port", str(port),
           "--threshold-us", "1"]
    tty = termios.tcgetattr(0) if os.isatty(0) else None
    completed = sp.run(cmd, cwd=root, capture_output=True, text=True, timeout=60, check=True)
    assert "Capture complete" in completed.stdout and "Replay ready" not in completed.stdout
    results.append(("live_autostop", "Default --ui mode exits automatically after workload completion.", "PASS"))

    # A launcher may pass SIG_IGN to Python. Replay must still accept SIGINT.
    cmd = ["env", "--ignore-signal=INT", *cmd, "--keep-replay"]
    with tempfile.TemporaryFile(mode="w+") as errlog:
        with sp.Popen(cmd, cwd=root, stdout=sp.PIPE, stderr=errlog, text=True) as server:
            try:
                pids = []
                for line in server.stdout:
                    if line.startswith("Capture directory "):
                        folder = Path(line.strip().split(" ", 2)[2])
                    if line.startswith("Live dashboard "):
                        url = line.split()[-1]
                        if tty:
                            assert termios.tcgetattr(0) == tty, "Collector changed terminal settings"
                    if line.startswith(("producer ", "consumer ")) and "calls" not in line:
                        pids.append(int(line.split()[1]))
                    if "Replay ready" in line:
                        break
                else:
                    errlog.seek(0)
                    raise RuntimeError(f"UI failed to enter replay\n{errlog.read()}")
                if tty:
                    assert termios.tcgetattr(0) == tty
                assert len(set(pids)) == 2 and url != f"http://127.0.0.1:{port}/"
                actual_port = urlsplit(url).port
                results.append((
                    "port_fallback",
                    f"Occupied port {port} rebinds cleanly to free port {actual_port} (2 PIDs).",
                    "PASS",
                ))

                assert fetch("sources")["paired"] and not fetch("sources")["live"]
                tracks = fetch("pair")
                assert [t["points"][-1]["pid"] for t in tracks] == pids[::-1]
                assert fetch("peek")["pid"] == pids[1] and fetch("peek")["state"] == "Replay"
                results.append((
                    "paired_replay",
                    f"Verify /sources, /pair, and /peek in Replay (PIDs {pids[0]}, {pids[1]}).",
                    "PASS",
                ))

                totals = {}
                for i, role in enumerate(["consumer", "producer"]):
                    packet = fetch(f"data?source={i}")
                    assert packet["finished"] and not packet["invalid"]
                    calls = sum(r["syscall_count"] for r in packet["samples"])
                    assert calls >= 100
                    assert (folder / f"{role}.jsonl").is_file()
                    totals[role] = calls
                results.append((
                    "data_integrity",
                    f"Both JSONL streams valid (producer={totals['producer']}, consumer={totals['consumer']} calls).",
                    "PASS",
                ))

                if len(sys.argv) > 1:
                    time.sleep(2)
                    sp.run(["powershell.exe", "-NoProfile", "-STA", "-File", sys.argv[1],
                            "-Port", url.rstrip("/").rsplit(":", 1)[1], "-Check"], timeout=15, check=True)
                    results.append((
                        "overlay_render",
                        "Verify optional Windows WPF overlay offscreen rendering (-Check).",
                        "PASS",
                    ))

                server.send_signal(signal.SIGINT)
                assert server.wait(timeout=5) == 0
                with socket.socket() as released:
                    released.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
                    released.bind(("127.0.0.1", actual_port))
                results.append((
                    "sigint_teardown",
                    f"SIGINT stops --keep-replay cleanly and releases port {actual_port}.",
                    "PASS",
                ))

                for role in ("producer", "consumer"):
                    rows = (folder / f"{role}.jsonl").read_text().splitlines()
                    assert sum(json.loads(r)["syscall_count"] for r in rows) >= 100
            finally:
                if server.poll() is None:
                    server.terminate()
                    try:
                        server.wait(timeout=5)
                    except sp.TimeoutExpired:
                        server.kill()
    if tty:
        assert termios.tcgetattr(0) == tty
    for pid in pids:
        try:
            os.kill(pid, 0)
        except ProcessLookupError:
            continue
        raise AssertionError("Workload survived shutdown")
    results.append((
        "process_cleanup",
        "Persisted JSONL files intact, TTY restored, and zero orphan PIDs.",
        "PASS",
    ))

elapsed = time.monotonic() - t0
name_w = max(len("Check"), *(len(r[0]) for r in results))
desc_w = max(len("What it verifies"), *(len(r[1]) for r in results))
sep = f"+-{'-' * name_w}-+-{'-' * desc_w}-+--------+"

print("\n")
print("=== Paired Live Capture & Replay Integration Test (tests/paired.py) ===")
print("Runs ./run.sh market-data unix --ui with an occupied port, verifies")
print("dual-process capture, HTTP replay endpoints, SIGINT teardown, and cleanup.")
print()
print(sep)
print(f"| {'Check':<{name_w}} | {'What it verifies':<{desc_w}} | {'Status':<6} |")
print(sep)
for name, desc, status in results:
    print(f"| {name:<{name_w}} | {desc:<{desc_w}} | {status:<6} |")
print(sep)
print(f"Summary: {len(results)}/{len(results)} paired integration checks passed in {elapsed:.2f}s | {folder.name}")
print("\n")
