#!/usr/bin/env bash
# Run Zephyr for isolated UI validation. Never inject input into the live desktop.
set -euo pipefail

if [[ -n "${ZEPHYR:-}" ]]; then
  bin="$ZEPHYR"
elif command -v zephyr >/dev/null 2>&1; then
  bin="$(command -v zephyr)"
elif [[ -x "$HOME/.local/bin/zephyr" ]]; then
  bin="$HOME/.local/bin/zephyr"
elif [[ -x "$HOME/.opencode/bin/zephyr" ]]; then
  bin="$HOME/.opencode/bin/zephyr"
else
  echo "error: Zephyr was not found. Install it or set ZEPHYR=/path/to/zephyr." >&2
  echo "       Use an isolated display; do not drive the live desktop mouse or keyboard." >&2
  exit 127
fi

exec "$bin" "$@"
