#!/usr/bin/env bash
# Benchmark Blood Split startup, preview latency, and multi-open memory.
# Usage: ./scripts/bench.sh <startup|interact|multi-open|all> --video PATH [options]
set -euo pipefail
root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
exec python3 "$root/tools/bench/bench.py" "$@"
