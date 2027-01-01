#!/usr/bin/env bash
# Manage the canonical Blood toolchain version and all dependent references.
# Canonical source: toolchain pin in workspace.blood (or package.blood).
# Usage: scripts/blood-version.sh show|check|sync|set <version>
set -euo pipefail
script_dir="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
exec python3 "$script_dir/blood_version.py" "$@"
