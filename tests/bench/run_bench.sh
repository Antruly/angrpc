#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
# Cap virtual memory so a benchmark regression cannot OOM the host.
ulimit -S -v 2097152 2>/dev/null || true
exec /usr/bin/python3.12 tests/bench/run_bench.py "$@"
