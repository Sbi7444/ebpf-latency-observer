"""Feed native exporter fixtures into the real dashboard capture reader."""
import json
import sys
from dashboard.app import Capture

capture = Capture("mocked-kernel.jsonl")
capture.read(sys.stdin.buffer)
assert capture.invalid == 0
baseline, first, second = json.loads(capture.packet(0))["samples"]
# The dashboard adds its latency grade. The exported fields stay exactly the course format.
assert baseline.pop("latency")["basis"] == "no attribution"
assert set(baseline) == {"timestamp", "pid", "syscall_count", "syscall_errors",
                         "unmatched_exits", "start_failures", "syscall_duration_histogram"}
assert baseline["syscall_count"] == sum(baseline["syscall_duration_histogram"]) == 15
assert first["threads"][0]["state"] == "blocked"
assert first["calls"][0]["name"] == "read"
slow_events = [e for e in first["events"] if e["type"] == "slow"]
assert slow_events[0]["unknown_ns"] == 1000001
assert first["dropped"] == 2 and first["ring_lost"] == 2 and first["throttled"] == 5
assert first["transitions_retained"] == 1 and first["slow_received"] == 1 and first["slow_retained"] == 1
assert first["complete_until_ns"] == 1500000
assert second["dropped"] == 0 and second["throttled"] == 0 and second["complete_until_ns"] is None and not second["events"]
for sample in (first, second):
    assert sample["syscall_count"] == sum(sample["calls"][0]["hist"]) == 1
    assert sample["syscall_duration_histogram"] == [0, 0, 0, 1, 0]
