"""Join one stress delivery log to the same run's profiler intervals."""
import bisect
import json
import sys


def correlate(rows, messages):
    ends = [row["end_ns"] for row in rows]
    if any(a >= b for a, b in zip(ends, ends[1:])):
        raise ValueError("expected one ordered profiler stream")
    for row in rows:
        row["application"] = dict(messages=0, total_delivery_ns=0,
                                  max_delivery_ns=0, max_queue_depth=0)
    for line in messages:
        end, delay, depth = map(int, line.split())
        i = bisect.bisect_left(ends, end)
        if i == len(rows) or end <= ends[i] - rows[i]["elapsed_ns"]:
            raise ValueError("delivery outside capture")
        app = rows[i]["application"]
        app["messages"] += 1
        app["total_delivery_ns"] += delay
        app["max_delivery_ns"] = max(delay, app["max_delivery_ns"])
        app["max_queue_depth"] = max(depth, app["max_queue_depth"])
    return rows


if __name__ == "__main__":
    with open(sys.argv[1]) as capture, open(sys.argv[2]) as deliveries:
        for record in correlate(list(map(json.loads, capture)), deliveries):
            print(json.dumps(record))
