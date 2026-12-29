#!/bin/sh
# Build Blood Split from the repository root.
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$root"
"$root/scripts/install-deps.sh"
exec "$root/scripts/blood.sh" build blood_split.main -o blood-split "$@"
