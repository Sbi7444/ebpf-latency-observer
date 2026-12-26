#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."

SEP="+------------------+--------------------------------------------------------------------+--------+"
LOG=$(mktemp)
trap 'rm -f "$LOG"' EXIT

passed=0
total=0

run_step() {
	local name="$1"
	local desc="$2"
	shift 2
	total=$((total + 1))
	if "$@" >"$LOG" 2>&1; then
		passed=$((passed + 1))
		printf "| %-16s | %-66s | %-6s |\n" "$name" "$desc" "PASS"
	else
		printf "| %-16s | %-66s | %-6s |\n" "$name" "$desc" "FAIL"
		echo "$SEP"
		echo
		echo "--- Failure output for $name ---"
		cat "$LOG"
		printf "\n\n"
		exit 1
	fi
}

run_export_check() {
	cc -Wall -Werror -I bazel-bin/observer tests/export.c -lbpf -o bazel-bin/observer/export
	bazel-bin/observer/export | PYTHONPATH=. python3 -B tests/check_export.py
}

run_c_test() {
	local name="$1"
	cc -Wall -Wextra -Werror "tests/$name.c" -o "bazel-bin/observer/test_$name"
	"bazel-bin/observer/test_$name"
}

run_mock_hooks() {
	local name="$1"
	clang -O2 -I bazel-bin/observer "tests/$name.c" -o "bazel-bin/observer/$name"
	"bazel-bin/observer/$name"
}

run_accounting() {
	cc -Wall -Wextra -Werror -I bazel-bin/observer tests/accounting.c -lbpf -o bazel-bin/observer/accounting
	bazel-bin/observer/accounting
}

printf "\n\n"
echo "=== Native Build & Unit Tests (tests/check.sh) ==="
echo "Builds all Bazel targets (observer, profiler, workloads) and runs all 9 host-side"
echo "C/eBPF unit checks (buckets, scheduler accounting, mock hooks, JSON export)."
echo
echo "$SEP"
printf "| %-16s | %-66s | %-6s |\n" "Check" "What it verifies" "Status"
echo "$SEP"

run_step "bazel //observer" "Build core observer and extended profiler BPF + C targets." \
	bazel build //observer/...
run_step "bazel //..." "Build all workspace targets (workloads, benchmarks, examples)." \
	bazel build //...
run_step "test_buckets" "Verify 5-bucket duration mapping and log2 histogram boundaries." \
	run_c_test buckets
run_step "test_transitions" "Verify scheduler state machine (running, ready, blocked, off-CPU)." \
	run_c_test transitions
run_step "test_profile" "Verify per-syscall profile aggregation and interval delta math." \
	run_c_test profile
run_step "test_events" "Verify ring-buffer top-16 slow-call retention and drop accounting." \
	run_c_test events
run_step "test_explain" "Verify slow-call latency breakdown (run, ready, blocked, unknown)." \
	run_c_test explain
run_step "build_smoke" "Compile live kernel smoke workload binary (tests/smoke.c)." \
	cc -Wall -Werror -I bazel-bin/observer tests/smoke.c -lbpf -pthread -o bazel-bin/observer/smoke
run_step "hooks" "Verify core observer BPF hooks with host-side mock helpers." \
	run_mock_hooks hooks
run_step "accounting" "Verify per-CPU map reader and interval subtraction." \
	run_accounting
run_step "export" "Verify native JSON export and dashboard ingestion with mock maps." \
	run_export_check
run_step "profiler_hooks" "Verify extended profiler BPF hooks with host-side mock helpers." \
	run_mock_hooks profiler_hooks

echo "$SEP"
echo "Summary: $passed/$total checks passed (2 Bazel builds, 1 helper binary, 9 native tests)"
printf "\n\n"
