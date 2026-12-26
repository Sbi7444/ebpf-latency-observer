#!/bin/bash
# Run as root on a kernel with block BTF hooks and a direct-I/O capable /tmp.
set -euo pipefail
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
profiler=bazel-bin/observer/profiler
(
    sleep .5
    exec python3 - "$tmp" <<'PY'
import os, socket, sys, time
pages = bytearray(32 << 20)
time.sleep(.4)
for _ in range(2):
    if os.fork():
        sys.exit(os.wait()[1] != 0)
a, b = os.pipe()
os.write(b, bytes(77))
assert len(os.read(a, 77)) == 77
s, t = socket.socketpair()
s.sendall(bytes(99))
assert len(t.recv(99)) == 99
os.execlp("dd", "dd", "if=/dev/zero", "of="+sys.argv[1]+"/data",
          "bs=4096", "count=64", "oflag=direct", "status=none")
PY
) & pid=$!
"$profiler" "$pid" profile -i 100 --tree --block-io --resources --rss --sample-every 4 > "$tmp/kernel"
wait "$pid"
(sleep .5; exec bazel-bin/bench/stress slow 1 "$tmp/events") > "$tmp/result" & pid=$!
"$profiler" "$pid" profile -i 200 > "$tmp/stress"
wait "$pid"
python3 bench/correlate.py "$tmp/stress" "$tmp/events" > "$tmp/joined"
python3 - "$tmp" <<'PY'
import json, sys
from pathlib import Path
d = Path(sys.argv[1])
rows = list(map(json.loads, (d/'kernel').read_text().splitlines()))
assert max(r['rss_bytes'] or 0 for r in rows) >= 32 << 20
assert any(r['block_io']['completed'] and r['block_io']['total_ns'] for r in rows)
assert rows[-1]['tree'] == dict(descendants=2, insert_errors=0)
for kind, size in [('file', 262144), ('pipe', 77), ('socket', 99)]:
    assert any(v['type'] == kind and v['write_bytes'] == size for v in rows[-1]['resources'])
summary = json.loads((d/'result').read_text())
apps = [json.loads(line)['application'] for line in (d/'joined').read_text().splitlines()]
assert sum(a['messages'] for a in apps) == summary['received']
assert max(a['max_delivery_ns'] for a in apps) == summary['max_delivery_ns']
assert max(a['max_queue_depth'] for a in apps) >= 1
print('passed extended metrics')
PY
