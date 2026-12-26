"""Small, presentation-ready snapshots for the desktop and browser overlays."""
import json
import math
import os

# Green, yellow, orange, red and dark red. Each metric maps five thresholds to these stops.
STOPS = ["#16A34A", "#EAB308", "#F97316", "#DC2626", "#991B1B"]
LABELS = ["normal", "elevated", "high", "severe", "critical"]
GRAY, BEIGE = "#8D8D99", "#EFE5D6"
# Microseconds, like every other threshold in this project. Override with
# OBSERVER_THRESHOLDS='{"runnable":[20,200,1000,5000,20000]}'.
THRESHOLDS = {
    "syscall": [100, 1000, 4000, 16000, 64000],   # syscall p99
    "runnable": [50, 500, 2000, 8000, 32000],     # ready-to-run wait inside a slow call
    "delivery": [100, 1000, 5000, 20000, 100000], # 10k feed send-to-receive p99
}
# Without evidence a long tail may be ordinary waiting, so it stays below red.
CAP = {"blocking": 0.25, "unattributed": 0.5}


def thresholds(text):
    table = {k: list(v) for k, v in THRESHOLDS.items()}
    custom = json.loads(text) if text else {}
    if not isinstance(custom, dict):
        raise ValueError("OBSERVER_THRESHOLDS must be a JSON object")
    for key, values in custom.items():
        if key not in table:
            raise ValueError(f"Unknown latency metric {key!r}")
        if (not isinstance(values, list) or len(values) != 5
                or not all(type(v) in (int, float) and math.isfinite(v) and v > 0 for v in values)
                or any(a >= b for a, b in zip(values, values[1:]))):
            raise ValueError(f"{key} needs five increasing positive microsecond values")
        table[key] = values
    return table


LIMITS = thresholds(os.environ.get("OBSERVER_THRESHOLDS"))


def position(ns, metric):
    """Fraction along the gradient, logarithmic between this metric's thresholds."""
    edges = [us * 1000 for us in LIMITS[metric]]
    if not ns > edges[0]:  # Also rejects NaN, which the encoder refuses later.
        return 0.0
    if ns >= edges[-1]:
        return 1.0
    i = next(i for i in range(4) if ns < edges[i+1])
    return (i + math.log(ns / edges[i]) / math.log(edges[i+1] / edges[i])) / 4


def mix(a, b, t):
    pa, pb = (tuple(int(c[k:k+2], 16) for k in (1, 3, 5)) for c in (a, b))
    return "#" + "".join(f"{round(x + (y - x) * t):02X}" for x, y in zip(pa, pb))


def shade(score):
    if score is None:
        return GRAY
    x = 4 * min(1.0, max(0.0, score))
    i = min(3, int(x))
    return mix(STOPS[i], STOPS[i+1], x - i)


def evidence(row, slow):
    """Name what explains the tail when it cannot be treated as plain latency."""
    if slow:
        # Waiting counts as latency only when the call also failed.
        blocked = sum(e["blocked_ns"] for e in slow if e.get("ret", 0) >= 0)
        unknown = sum(e["unknown_ns"] for e in slow)
        other = sum(e["duration_ns"] for e in slow) - blocked - unknown
        if blocked >= max(other, unknown):
            return "blocking"
        return "unattributed" if unknown > other else ""
    if row.get("mode") in ("trace", "slow") and not row.get("slow_count"):
        return ""  # Every call stayed below the slow-call threshold.
    return "unattributed"


def grade(row):
    """Gradient position per sample. Expected blocking alone never reaches red."""
    if row.get("feed"):
        ns = row["feed"]["p99_ns"]
        if type(ns) not in (int, float):
            raise ValueError("Invalid delivery p99")
        head = (position(ns, "delivery"), "Delivery p99", ns, "")
        found = [head]
    else:
        _, ns = tail(row)
        slow = [e for e in row.get("events", []) if e["type"] == "slow"]
        head = None
        if ns is not None:
            basis = evidence(row, slow)
            head = (min(position(ns, "syscall"), CAP.get(basis, 1.0)), "Syscall p99", ns, basis)
        found = [head] if head else []
        ready = max((e["ready_ns"] for e in slow), default=0)
        if ready:
            found.append((position(ready, "runnable"), "Runnable delay", ready, ""))
    if not found:
        return dict(score=None, color=GRAY, wash=mix(BEIGE, GRAY, .15), severity="unavailable",
                    metric=None, value_ns=None, basis="", tail=GRAY)
    score, metric, ns, basis = max(found, key=lambda f: f[0])
    color = shade(score)
    # "tail" colors the headline p99 trend by its own value. The other fields
    # describe the worst metric in the sample.
    # A light tint keeps the warm beige surface recognizable at every grade.
    return dict(score=round(score, 4), color=color, wash=mix(BEIGE, color, .15),
                severity=LABELS[round(4 * score)], metric=metric, value_ns=ns,
                basis={"blocking": "blocking expected", "unattributed": "no attribution"}.get(basis, ""),
                tail=shade(head[0]) if head else GRAY)


def duration(ns):
    if ns >= 1e6:
        return f"{ns/1e6:.2f} ms"
    if ns >= 1000:
        return f"{ns/1000:.1f} µs"
    return f"{ns:.0f} ns"


def tail(row):
    if row.get("feed"):
        ns = row["feed"]["p99_ns"]
        return duration(ns), ns
    calls = row.get("calls", [])
    hist = [sum(column) for column in zip(*(c["hist"] for c in calls))]
    expected = row.get("timed_syscall_count", row["syscall_count"])
    if len(hist) != 32 or sum(hist) != expected:
        hist = row["syscall_duration_histogram"]
    total, seen = sum(hist), 0
    if not total:
        return "—", None
    for i, count in enumerate(hist):
        seen += count
        if seen * 100 >= 99 * total:
            if len(hist) == 5:
                return ["<10 µs", "10–100 µs", "100 µs–1 ms", "1–10 ms", "≥10 ms"][i], [1e4,1e5,1e6,1e7,1e7][i]
            end = 2 ** (i+1)
            if i == 31:
                return "≥" + duration(end//2), end//2
            return duration(end//2 if i else 0) + " – <" + duration(end), end


def snapshot(cap, live):
    with cap.lock:
        seq = cap.seq
        if not cap.rows:
            return dict(seq=seq, state="Waiting")
        seq, encoded = cap.pin or (seq, cap.rows[-1])
        paused = cap.paused
    row = json.loads(encoded)
    feed = row.get("feed")
    value, point = tail(row)
    cpu = row.get("cpu_percent")
    rate = row["syscall_count"] * 1e9 / row.get("elapsed_ns", 1e9)
    losses = row.get("dropped", 0) + row.get("tracking_failures", 0)
    capped = row.get("throttled", 0) + row.get("skipped", 0)
    errors = row.get("syscall_errors", 0)
    state = "Synthetic" if row.get("mode") == "synthetic" else "Live" if live else "Replay"
    result = dict(seq=seq, paused=paused, state=state, label="Delivery p99" if feed else "Syscall p99 range",
                  value=value, point=point, pid=row.get("pid", "—"),
                  mode="10k example" if feed else row.get("mode", "baseline"),
                  rate=f"{rate:,.0f}", unit="updates/s" if feed else "calls/s",
                  cpu=f"{cpu:.1f}%" if cpu is not None else "—",
                  alert=bool(errors or losses), errors=errors, lost=losses, capped=capped,
                  progress=None, note="", detail="")
    if feed:
        result.update(progress=feed["row"]/feed["rows"],
                      note=f'{feed["symbol"]}  {feed["price"]}',
                      detail=f'{feed["row"]:,} / {feed["rows"]:,}  ·  Pass {feed["pass"]}')
    else:
        active = [t for t in row.get("threads", []) if t["state"] != "exited"]
        result.update(note=f'{len(active)} threads' if active else "Syscalls",
                      detail=f'{row.get("slow_count", "—")} slow  ·  {row.get("context_switches", "—")} switches')
        slow = [e for e in row.get("events", []) if e["type"] == "slow"]
        if slow:
            e = max(slow, key=lambda x: x["duration_ns"])
            name = next((c["name"] for c in row.get("calls", []) if c["id"] == e["id"]), f'#{e["id"]}')
            result.update(note=f'{name} · {duration(e["duration_ns"])}',
                          detail=f'T{e["tid"]} · {e["dominant"]} · {e["coverage"]:g}% attributed · {e["confidence"]} confidence')
    level = row.get("latency") or grade(row)
    result.update({k: level[k] for k in ("score", "color", "wash", "severity", "basis", "metric")})
    result["tint"] = level["tail"]
    return result


def analyze(row, previous_gap):
    """Attribute measured time without inferring which resource caused a wait."""
    incomplete = any(row.get(k) for k in ("dropped", "tracking_failures", "unmatched_exits"))
    complete_until = row.get("complete_until_ns")
    capped = row.get("throttled", 0) + row.get("skipped", 0)
    for event in row.get("events", []):
        if event["type"] != "slow":
            continue
        total = event["duration_ns"]
        if type(total) is not int or total <= 0:
            raise ValueError("Invalid slow event")
        parts = [event.get(k) for k in ("run_ns", "ready_ns", "blocked_ns", "unknown_ns")]
        if not all(type(v) is int and v >= 0 for v in parts) or sum(parts) != total:
            parts = [0, 0, 0, total]
            event.update(run_ns=0, ready_ns=0, blocked_ns=0, unknown_ns=total)
        labels = ["CPU execution", "Runnable delay", "Blocking", "Unknown"]
        event["dominant"] = labels[parts.index(max(parts))] if parts.count(max(parts)) == 1 else "Mixed"
        event["coverage"] = round(100 * (total - parts[-1]) / total, 2)
        beyond_budget = bool(capped and (type(complete_until) is not int or event["ts"] > complete_until))
        gap = previous_gap is None or event["ts"] - total < previous_gap or incomplete or beyond_budget
        event["confidence"] = "limited" if gap or parts[-1] else "high"
        event["gap"] = gap
    row["latency"] = grade(row)
    return row.get("end_ns") if (incomplete or capped) else previous_gap


def timeline(row):
    if not row.get("end_ns") or not row.get("elapsed_ns"):
        return None
    data = {k: row.get(k) for k in ("pid", "end_ns", "elapsed_ns", "cpu_percent",
            "context_switches", "runnable_delay_ms", "blocked_ms", "slow_count",
            "dropped", "throttled", "skipped")}
    data["rate"] = round(row["syscall_count"] * 1e9 / row["elapsed_ns"])
    data["states"] = sorted({t["state"] for t in row.get("threads", [])})
    data["io"] = [f'{c["name"]} × {c["count"]}' for c in row.get("calls", [])
                  if c.get("name") in {"read", "write", "readv", "writev", "recvfrom", "sendto",
                                      "recvmsg", "sendmsg", "futex", "poll", "epoll_wait"}]
    return data
