#!/usr/bin/env bash
# Resolve and run the Blood toolchain for this repository.
# Version-agnostic: honors BLOOD, BLOOD_CC and other Blood environment variables
# (including BLOOD_TOOLCHAIN) and otherwise discovers tools from PATH and
# standard user-local installations.
set -euo pipefail

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)

# Blood: explicit override, PATH, then the ~/.blood install (bin is a symlink;
# default -> active toolchain, so its target changes between versions).
if [[ -n "${BLOOD:-}" ]]; then
  blood="$BLOOD"
elif command -v blood >/dev/null 2>&1; then
  blood="$(command -v blood)"
elif [[ -x "$HOME/.blood/bin/blood" ]]; then
  blood="$HOME/.blood/bin/blood"
elif [[ -x "$HOME/.blood/default/blood" ]]; then
  blood="$HOME/.blood/default/blood"
else
  echo "error: Blood was not found. Set BLOOD to the compiler binary or install Blood on PATH." >&2
  exit 127
fi

# Resolve a tool from an explicit override, a repo-local wrapper when present,
# PATH, then a generic user-local LLVM installation.
resolve_tool() {
  local override="$1" local_wrapper="$2" name="$3" fallback="$4"
  if [[ -n "$override" ]]; then
    printf '%s\n' "$override"
  elif [[ -n "$local_wrapper" && -x "$local_wrapper" ]]; then
    printf '%s\n' "$local_wrapper"
  elif command -v "$name" >/dev/null 2>&1; then
    command -v "$name"
  elif [[ -x "$fallback" ]]; then
    printf '%s\n' "$fallback"
  else
    return 1
  fi
}

if ! cc="$(resolve_tool "${BLOOD_CC:-}" "$ROOT/scripts/blood-clang" clang "$HOME/.local/llvm-18/usr/lib/llvm-18/bin/clang")"; then
  echo "error: clang was not found. Install clang on PATH, provide an executable scripts/blood-clang wrapper, or set BLOOD_CC to a C compiler (fallback searched: ~/.local/llvm-18/usr/lib/llvm-18/bin/clang)." >&2
  exit 127
fi
export BLOOD_CC="$cc"

exec "$blood" "$@"
