#!/usr/bin/env bash
# The session owns both sides of the feed pipe and the dashboard.
set -euo pipefail
cd "$(dirname "$0")/.."
exec python3 -B dashboard/session.py --port "${1:-8767}"
