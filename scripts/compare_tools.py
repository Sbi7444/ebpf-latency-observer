"""Compare unobserved execution, observer, profiler, strace -c, bpftrace and perf trace on a fixed workload."""
import argparse
import glob
import json
import os
from pathlib import Path
import re
import shutil
import signal
import statistics
import subprocess as sp
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
BIN = ROOT / "bazel-bin"

WORKLOAD_C = r"""
#define _GNU_SOURCE
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

static uint64_t mono_ns(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ULL + ts.tv_nsec;
}

int main(int argc, char **argv)
{
	long n = argc > 1 ? atol(argv[1]) : 500000;
	int gated = argc > 2 && atoi(argv[2]);
	int pfd[2];
	char byte = 'x';
	if (pipe(pfd))
		return 1;
	if (gated)
		raise(SIGSTOP);
	uint64_t t0 = mono_ns();
	long errs = 0, io_ops = 0;
	for (long i = 0; i < n; i++) {
		syscall(SYS_gettid);
		if ((i & 1023) == 0) {
			if (syscall(SYS_close, -1) < 0)
				errs++;
		}
		if ((i & 4095) == 0) {
			if (write(pfd[1], &byte, 1) == 1 && read(pfd[0], &byte, 1) == 1)
				io_ops += 2;
		}
	}
	uint64_t dt = mono_ns() - t0;
	close(pfd[0]);
	close(pfd[1]);
	printf("{\"loop_gettid\":%ld,\"loop_errors\":%ld,\"loop_pipe_ops\":%ld,\"wall_ns\":%llu}\n",
	       n, errs, io_ops, (unsigned long long)dt);
	return 0;
}
"""


def find_perf():
    wrapper = shutil.which("perf")
    if wrapper:
        probe = sp.run([wrapper, "--version"], capture_output=True, text=True)
        if probe.returncode == 0:
            return wrapper, None
    candidates = sorted(glob.glob("/usr/lib/linux-tools/*/perf"), reverse=True)
    if candidates:
        return candidates[0], f"WSL2 kernel lacks matching linux-tools; used {candidates[0]}"
    return None, "perf binary unavailable"


def wait_stopped(pid):
    for _ in range(200):
        state = Path(f"/proc/{pid}/stat").read_text().rsplit(")", 1)[1].split()[0]
        if state == "T":
            return
        time.sleep(0.01)
    raise RuntimeError(f"PID {pid} did not enter SIGSTOP")


def parse_strace_c(text):
    calls = errors = 0
    for line in text.splitlines():
        parts = line.split()
        if len(parts) >= 5 and parts[0] == "100.00":
            calls = int(parts[3]) if len(parts) == 5 else int(parts[3])
            if len(parts) == 6:
                calls, errors = int(parts[3]), int(parts[4])
            elif len(parts) == 5:
                calls, errors = int(parts[3]), 0
    return calls, errors


def parse_perf_summary(text):
    m = re.search(r",\s*(\d+)\s+events", text)
    events = int(m.group(1)) if m else 0
    calls = errors = 0
    in_table = False
    for line in text.splitlines():
        if "---" in line and "--------" in line:
            in_table = True
            continue
        if in_table:
            parts = line.split()
            if len(parts) >= 7 and parts[1].isdigit() and parts[2].isdigit():
                calls += int(parts[1])
                errors += int(parts[2])
            elif not parts and calls:
                break
    return calls or events, errors


def run_once(exe, tool, calls_n, tmp):
    sudo = ["sudo", "-n"] if os.getuid() else []
    if tool == "none":
        res = sp.run([exe, str(calls_n), "0"], capture_output=True, text=True, check=True)
        w = json.loads(res.stdout)
        return dict(wall_ns=w["wall_ns"], reported_calls=None, reported_errors=None, note="unobserved baseline")

    if tool in ("observer", "profiler-profile", "profiler-economy"):
        out_f = tmp / f"{tool}.jsonl"
        log_f = tmp / f"{tool}.log"
        out_f.unlink(missing_ok=True)
        log_f.unlink(missing_ok=True)
        target = sp.Popen([exe, str(calls_n), "1"], stdout=sp.PIPE, text=True)
        wait_stopped(target.pid)
        if tool == "observer":
            cmd = sudo + [str(BIN / "observer/observer"), str(target.pid),
                          "--interval-ms", "50", "-o", str(out_f), "--log-file", str(log_f)]
        else:
            mode = "economy" if tool.endswith("economy") else "profile"
            cmd = sudo + [str(BIN / "observer/profiler"), str(target.pid), mode, "1000",
                          "--interval-ms", "50", "-o", str(out_f), "--log-file", str(log_f)]
        col = sp.Popen(cmd)
        for _ in range(100):
            if log_f.exists() and "Watching PID" in log_f.read_text():
                break
            time.sleep(0.01)
        target.send_signal(signal.SIGCONT)
        stdout, _ = target.communicate(timeout=30)
        if tool == "observer":
            time.sleep(0.08)
            col.send_signal(signal.SIGINT)
        col.wait(timeout=5)
        w = json.loads(stdout)
        rows = [json.loads(l) for l in out_f.read_text().splitlines() if l.strip()]
        return dict(
            wall_ns=w["wall_ns"],
            reported_calls=sum(r["syscall_count"] for r in rows),
            reported_errors=sum(r["syscall_errors"] for r in rows),
            note="in-kernel BPF aggregation",
        )

    if tool == "bpftrace":
        target = sp.Popen([exe, str(calls_n), "1"], stdout=sp.PIPE, text=True)
        wait_stopped(target.pid)
        comm = exe.name[:15]
        prog = (f'BEGIN {{ printf("READY\\n"); }} '
                f'rawtracepoint:sys_enter /comm == "{comm}"/ {{ @start[tid] = nsecs; }} '
                f'rawtracepoint:sys_exit /@start[tid]/ {{ '
                f'@calls = count(); @hist = hist(nsecs - @start[tid]); '
                f'delete(@start[tid]); if ((int64)arg1 < 0) {{ @errors = count(); }} }}')
        bt = sp.Popen(sudo + ["bpftrace", "-e", prog], stdout=sp.PIPE, stderr=sp.STDOUT, text=True)
        ready = False
        while True:
            line = bt.stdout.readline()
            if "READY" in line:
                ready = True
                break
            if not line:
                break
        if not ready:
            target.kill()
            target.wait()
            return None
        target.send_signal(signal.SIGCONT)
        stdout, _ = target.communicate(timeout=30)
        time.sleep(0.05)
        bt.send_signal(signal.SIGINT)
        txt, _ = bt.communicate(timeout=5)
        mc = re.search(r"@calls:\s*(\d+)", txt)
        me = re.search(r"@errors:\s*(\d+)", txt)
        w = json.loads(stdout)
        return dict(
            wall_ns=w["wall_ns"],
            reported_calls=int(mc.group(1)) if mc else 0,
            reported_errors=int(me.group(1)) if me else 0,
            note="bpftrace rawtracepoint @start[tid] + hist() filtered by comm (bpftrace pid uses root PID ns)",
        )

    if tool == "strace":
        res = sp.run(["strace", "-c", str(exe), str(calls_n), "0"],
                     capture_output=True, text=True, check=True)
        w = json.loads(res.stdout)
        c, e = parse_strace_c(res.stderr)
        return dict(wall_ns=w["wall_ns"], reported_calls=c, reported_errors=e,
                    note="ptrace stop/resume per syscall entry & exit")

    if tool == "perf":
        perf_bin, perf_note = find_perf()
        if not perf_bin:
            return None
        res = sp.run(sudo + [perf_bin, "trace", "--summary", "--no-comm", str(exe), str(calls_n), "0"],
                     capture_output=True, text=True)
        if res.returncode != 0 or not res.stdout.strip():
            return None
        w = json.loads(res.stdout.splitlines()[0])
        c, e = parse_perf_summary(res.stderr)
        return dict(wall_ns=w["wall_ns"], reported_calls=c, reported_errors=e,
                    note=perf_note or "perf ring-buffer event stream + user-space summary")
    raise ValueError(tool)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--calls", type=int, default=300000)
    parser.add_argument("--repeat", type=int, default=3)
    parser.add_argument("-o", "--output", type=Path)
    args = parser.parse_args()

    sp.run(["bazel", "build", "//observer:observer", "//observer:profiler"], cwd=ROOT, check=True)
    tools = ["none", "profiler-economy", "profiler-profile", "observer", "bpftrace", "perf", "strace"]
    records = []
    with tempfile.TemporaryDirectory() as td:
        tmp = Path(td)
        exe = tmp / "obs_cmp_work"
        src = tmp / "work.c"
        src.write_text(WORKLOAD_C)
        sp.run(["cc", "-O2", "-Wall", "-Wextra", "-Werror", str(src), "-o", str(exe)], check=True)
        tmp.chmod(0o755)

        for trial in range(1, args.repeat + 1):
            for tool in tools:
                if tool == "bpftrace" and not shutil.which("bpftrace"):
                    continue
                if tool == "strace" and not shutil.which("strace"):
                    continue
                rec = run_once(exe, tool, args.calls, tmp)
                if rec:
                    rec.update(tool=tool, trial=trial, loop_calls=args.calls)
                    records.append(rec)

    none_ns = statistics.median(r["wall_ns"] for r in records if r["tool"] == "none")
    summary = []
    for tool in tools:
        sub = [r for r in records if r["tool"] == tool]
        if not sub:
            continue
        med_ns = statistics.median(r["wall_ns"] for r in sub)
        expected = args.calls + (args.calls + 1023) // 1024 + 2 * ((args.calls + 4095) // 4096)
        summary.append(dict(
            tool=tool,
            trials=len(sub),
            expected_loop_syscalls=expected,
            median_wall_ms=round(med_ns / 1e6, 2),
            slowdown_x=round(med_ns / none_ns, 2),
            throughput_calls_s=round(expected * 1e9 / med_ns),
            median_reported_calls=(round(statistics.median(r["reported_calls"] for r in sub))
                                   if sub[0]["reported_calls"] is not None else None),
            median_reported_errors=(round(statistics.median(r["reported_errors"] for r in sub))
                                    if sub[0]["reported_errors"] is not None else None),
            note=sub[0]["note"],
        ))
    payload = dict(calls_per_trial=args.calls, repeat=args.repeat, summary=summary, trials=records)
    if args.output:
        args.output.write_text(json.dumps(payload, indent=2) + "\n")
    for row in summary:
        print(json.dumps(row), flush=True)


if __name__ == "__main__":
    main()
