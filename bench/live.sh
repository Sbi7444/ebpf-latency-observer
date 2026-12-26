#!/usr/bin/env bash
# Run in Ubuntu as a regular user. Ctrl+C stops the viewer and the workload.
set -euo pipefail
cd "$(dirname "$0")/.."
port=${1:-8766}
tmp=$(mktemp -d)
cleanup() {
	trap '' INT TERM HUP
	for pid in "${viewer:-}" "${worker:-}"; do
		[[ -n $pid ]] || continue
		kill "$pid" 2>/dev/null || true
		wait "$pid" 2>/dev/null || true
	done
	rm -f -- "$tmp/timing" "$tmp/syscalls.jsonl"
	rmdir -- "$tmp"
}
trap cleanup EXIT
trap 'exit 0' INT TERM HUP
cc -O2 -Wall -Wextra -Werror bench/timing.c -o "$tmp/timing"
"$tmp/timing" 300 > "$tmp/syscalls.jsonl" &
worker=$!
echo "Measuring real syscalls for five minutes. Close errors are deliberate."
echo "After collection, pause and scrub the history. Ctrl+C stops eBPF Latency Observer."
python3 -B dashboard/app.py --live "$tmp/syscalls.jsonl" --port "$port" &
viewer=$!
wait "$viewer"
