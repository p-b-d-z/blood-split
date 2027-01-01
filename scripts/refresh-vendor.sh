#!/usr/bin/env bash
# Refresh or verify the first-party Blood packages vendored under vendor/.
#
# The vendored packages are filtered copies of a pinned Blood release source tree
# (pkg/<name>, with tests and non-vendored subpackages omitted) plus the explicit
# patch files in vendor/patches/blood-<name>/.
set -euo pipefail

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$SCRIPT_DIR/.." && pwd)
CHECK=0
SOURCE_DIR=${BLOOD_SOURCE:-}
CACHE_DIR=${BLOOD_VENDOR_CACHE:-${XDG_CACHE_HOME:-$HOME/.cache}/blood-split/vendor}


FIRST_PARTY_PACKAGES=(abi color gpu motion ui ui_app ui_authority ui_doc ui_handoff ui_render_plan ui_tokens)
THIRD_PARTY_PACKAGES=(aac h264 h264enc hevc hevcenc mp4)
THIRD_PARTY_FILES=(vendor/SMEAR-LICENSE.txt vendor/SMEAR-THIRD-PARTY-NOTICES.md)
UI_EXCLUDED_DIRS=(android app authority desktop doc examples handoff render_plan terminal tokens web)

usage() {
  cat <<'EOF'
usage: scripts/refresh-vendor.sh [--check] [--source DIR] [--cache-dir DIR] [--root DIR]

Refresh (default) or verify (--check) first-party Blood packages vendored under
vendor/ from the pinned Blood source release, applying the explicit patch files
under vendor/patches/blood-<package>/ after copying.

Options:
  --check         Verify vendor/ without changing the repository tree. Checks
                  first-party packages against upstream + patches and third-party
                  packages against vendor/third-party.sha256. Exits non-zero with
                  a diff or list of mismatched files on drift.
  --source DIR    Blood source tree containing pkg/ (default: $BLOOD_SOURCE, else
                  a cached checkout under the cache directory).
  --cache-dir DIR Directory for cached Blood source tarballs/checkouts
                  (default: $BLOOD_VENDOR_CACHE, else
                  ${XDG_CACHE_HOME:-$HOME/.cache}/blood-split/vendor).
  --root DIR      Repository root to read/write (default: this script's repository;
                  useful for testing against a temporary copy).
  -h, --help      Show this help.

Environment:
  BLOOD_SOURCE         Default for --source.
  BLOOD_VENDOR_CACHE   Default for --cache-dir.
  BLOOD_SOURCE_URL     Override the Blood source tarball URL. The default is
                       https://github.com/anomalyco/blood/archive/refs/tags/v<version>.tar.gz
  BLOOD_OFFLINE=1      Refuse network downloads; use an explicit/local source or
                       an already populated cache.
  BLOOD_VERSION        Optional version override for the pinned Blood version
                       (default: .blood-version when present, else the toolchain
                       pin in workspace.blood).

Third-party smear packages (aac, h264, h264enc, hevc, hevcenc, mp4) are not
downloaded automatically; they are pinned by inventory hashes in
vendor/third-party.sha256 and described in vendor/manifest.json.
EOF
}

fail() {
  echo "refresh-vendor: $*" >&2
  exit 1
}

while (($#)); do
  case "$1" in
    --check)
      CHECK=1
      shift
      ;;
    --source)
      [[ $# -ge 2 ]] || fail "--source needs a directory path"
      SOURCE_DIR=$2
      shift 2
      ;;
    --source=*)
      SOURCE_DIR=${1#*=}
      shift
      ;;
    --cache-dir)
      [[ $# -ge 2 ]] || fail "--cache-dir needs a directory path"
      CACHE_DIR=$2
      shift 2
      ;;
    --cache-dir=*)
      CACHE_DIR=${1#*=}
      shift
      ;;
    --root)
      [[ $# -ge 2 ]] || fail "--root needs a directory path"
      ROOT=$2
      shift 2
      ;;
    --root=*)
      ROOT=${1#*=}
      shift
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    *)
      fail "unknown argument: $1 (try --help)"
      ;;
  esac
done

[[ -d "$ROOT" ]] || fail "repository root not found: $ROOT"
ROOT=$(CDPATH= cd -- "$ROOT" && pwd)

TMP_WORK=$(mktemp -d "${TMPDIR:-/tmp}/blood-vendor.XXXXXX")
cleanup() {
  rm -rf "$TMP_WORK"
}
trap cleanup EXIT

resolve_version() {
  if [[ -n "${BLOOD_VERSION:-}" ]]; then
    printf '%s\n' "$BLOOD_VERSION" | sed 's/^v//'
    return
  fi
  local raw=""
  if [[ -f "$ROOT/.blood-version" ]]; then
    raw=$(grep -v '^[[:space:]]*#' "$ROOT/.blood-version" | grep -v '^[[:space:]]*$' | head -n 1 || true)
  fi
  if [[ -z "$raw" && -f "$ROOT/workspace.blood" ]]; then
    raw=$(sed -n 's/.*toolchain:[[:space:]]*"\([^"]*\)".*/\1/p' "$ROOT/workspace.blood" | head -n 1 || true)
  fi
  if [[ -z "$raw" && -f "$ROOT/package.blood" ]]; then
    raw=$(sed -n 's/.*toolchain:[[:space:]]*"\([^"]*\)".*/\1/p' "$ROOT/package.blood" | head -n 1 || true)
  fi
  [[ -n "$raw" ]] || fail "cannot determine Blood version: create .blood-version or set toolchain in workspace.blood"
  if [[ "$raw" =~ ([0-9]+\.[0-9]+\.[0-9]+) ]]; then
    printf '%s\n' "${BASH_REMATCH[1]}"
  else
    fail "cannot parse Blood version from pin: $raw"
  fi
}

VERSION=$(resolve_version)
TAG="v$VERSION"
[[ "$VERSION" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || fail "invalid Blood version: $VERSION"

check_manifest_version() {
  local manifest="$ROOT/vendor/manifest.json"
  [[ -f "$manifest" ]] || fail "missing vendored package manifest: vendor/manifest.json"
  if ! grep -q "\"tag\": \"$TAG\"" "$manifest"; then
    fail "vendor/manifest.json does not pin Blood $TAG; update the manifest (and third-party inventory if needed) when changing the toolchain pin"
  fi
}

resolve_source() {
  if [[ -n "$SOURCE_DIR" ]]; then
    [[ -d "$SOURCE_DIR" ]] || fail "Blood source directory not found: $SOURCE_DIR"
    SOURCE_DIR=$(CDPATH= cd -- "$SOURCE_DIR" && pwd)
    [[ -d "$SOURCE_DIR/pkg" ]] || fail "Blood source tree has no pkg/ directory: $SOURCE_DIR"
    printf '%s\n' "$SOURCE_DIR"
    return
  fi

  if [[ -d "$CACHE_DIR" ]]; then
    CACHE_DIR=$(CDPATH= cd -- "$CACHE_DIR" && pwd)
  fi
  local cached_tree="$CACHE_DIR/blood-$VERSION"
  if [[ -d "$cached_tree/pkg" ]]; then
    printf '%s\n' "$cached_tree"
    return
  fi

  local tarball="$CACHE_DIR/blood-src-$VERSION.tar.gz"
  if [[ ! -f "$tarball" ]]; then
    if [[ -n "${BLOOD_OFFLINE:-}" && "${BLOOD_OFFLINE}" != "0" ]]; then
      fail "Blood $VERSION source is not available locally (cache: $cached_tree); BLOOD_OFFLINE refuses download. Set --source/BLOOD_SOURCE or pre-populate $tarball"
    fi
    mkdir -p "$CACHE_DIR" || fail "cannot create cache directory: $CACHE_DIR"
    local url="${BLOOD_SOURCE_URL:-https://github.com/anomalyco/blood/archive/refs/tags/$TAG.tar.gz}"
    local dl
    dl=$(mktemp "$CACHE_DIR/.blood-src-$VERSION.XXXXXX")
    echo "refresh-vendor: downloading Blood $VERSION source from $url" >&2
    if ! curl -fsSL --retry 2 "$url" -o "$dl"; then
      rm -f "$dl"
      fail "failed to download Blood $VERSION source from $url; pass --source /path/to/blood or set BLOOD_SOURCE"
    fi
    mv "$dl" "$tarball"
  fi

  mkdir -p "$CACHE_DIR" || fail "cannot create cache directory: $CACHE_DIR"
  local extract_tmp
  extract_tmp=$(mktemp -d "$CACHE_DIR/.extract-$VERSION.XXXXXX")
  if ! tar -xzf "$tarball" -C "$extract_tmp" --strip-components=1 --wildcards '*/pkg/*' 2>/dev/null || [[ ! -d "$extract_tmp/pkg" ]]; then
    rm -rf "$extract_tmp"
    fail "could not extract pkg/ from cached source tarball: $tarball"
  fi
  if [[ -d "$cached_tree" ]]; then
    rm -rf "$extract_tmp"
  else
    mv "$extract_tmp" "$cached_tree" || {
      rm -rf "$extract_tmp"
      fail "could not populate source cache: $cached_tree"
    }
  fi
  printf '%s\n' "$cached_tree"
}

upstream_package_path() {
  case "$1" in
    ui_app) printf '%s\n' "pkg/ui/app" ;;
    ui_authority) printf '%s\n' "pkg/ui/authority" ;;
    ui_doc) printf '%s\n' "pkg/ui/doc" ;;
    ui_handoff) printf '%s\n' "pkg/ui/handoff" ;;
    ui_render_plan) printf '%s\n' "pkg/ui/render_plan" ;;
    ui_tokens) printf '%s\n' "pkg/ui/tokens" ;;
    *) printf '%s\n' "pkg/$1" ;;
  esac
}

copy_package() {
  local pkg=$1 src=$2 dest=$3
  local rel
  rel=$(upstream_package_path "$pkg")
  local src_pkg="$src/$rel"
  [[ -d "$src_pkg" ]] || fail "Blood source tree lacks $rel: $src"
  rm -rf "$dest"
  mkdir -p "$dest"
  local excludes=(--exclude='*_tests.blood' --exclude='*_test.blood')
  if [[ "$pkg" == "ui" ]]; then
    local d
    for d in "${UI_EXCLUDED_DIRS[@]}"; do
      excludes+=("--exclude=./$d")
    done
  elif [[ "$pkg" == "abi" ]]; then
    excludes+=(--exclude=./export_tests)
  fi
  (cd "$src_pkg" && tar -cf - "${excludes[@]}" .) | tar -C "$dest" -xf -
}

apply_package_patches() {
  local pkg=$1 dest=$2
  local patch_dir="$ROOT/vendor/patches/blood-$pkg"
  local patches=()
  if [[ -d "$patch_dir" ]]; then
    local p
    while IFS= read -r p; do
      [[ -n "$p" ]] && patches+=("$p")
    done < <(find "$patch_dir" -maxdepth 1 -type f -name '*.patch' -print | LC_ALL=C sort)
  fi
  if [[ ${#patches[@]} -eq 0 ]]; then
    printf '0\n'
    return 0
  fi
  for p in "${patches[@]}"; do
    if ! patch -p1 --batch --forward --fuzz=0 --silent --no-backup-if-mismatch -d "$dest" < "$p"; then
      fail "failed to apply patch ${p#"$ROOT"/} to $pkg from Blood $VERSION; refresh the patch against the pinned source"
    fi
  done
  printf '%s\n' "${#patches[@]}"
}

build_expected_package() {
  local pkg=$1 dest=$2 src=$3
  copy_package "$pkg" "$src" "$dest"
  local count
  count=$(apply_package_patches "$pkg" "$dest")
  LAST_PATCH_COUNT=$count
}

check_third_party() {
  local inv="$ROOT/vendor/third-party.sha256"
  [[ -f "$inv" ]] || fail "missing third-party vendor inventory: vendor/third-party.sha256"
  local expected="$TMP_WORK/third-party-expected"
  local actual="$TMP_WORK/third-party-actual"
  sed -n 's/^[0-9a-f]\{64\}  //p' "$inv" | LC_ALL=C sort > "$expected"
  (
    cd "$ROOT"
    local pkg rel
    for pkg in "${THIRD_PARTY_PACKAGES[@]}"; do
      if [[ -d "vendor/$pkg" ]]; then
        find "vendor/$pkg" -type f -print
      fi
    done
    for rel in "${THIRD_PARTY_FILES[@]}"; do
      if [[ -f "$rel" ]]; then
        printf '%s\n' "$rel"
      fi
    done
  ) | LC_ALL=C sort > "$actual"

  if ! diff -u "$expected" "$actual" > "$TMP_WORK/third-party-files.diff"; then
    echo "FAIL: third-party vendor files do not match vendor/third-party.sha256" >&2
    echo "  expected (inventory) vs actual (vendor tree):" >&2
    sed -n '1,200p' "$TMP_WORK/third-party-files.diff" >&2
    echo "  restore the original files, or intentionally update vendor/patches/smear-media, vendor/manifest.json and regenerate vendor/third-party.sha256" >&2
    return 1
  fi

  if ! (cd "$ROOT" && sha256sum --quiet -c vendor/third-party.sha256) > "$TMP_WORK/third-party-sums.out" 2>&1; then
    echo "FAIL: third-party vendor file content changed from vendor/third-party.sha256" >&2
    sed -n '1,120p' "$TMP_WORK/third-party-sums.out" >&2
    echo "  restore the changed file(s), or intentionally update the local patches, manifest and inventory" >&2
    return 1
  fi
  return 0
}

verify_first_party() {
  local src=$1
  local expected_root="$TMP_WORK/expected"
  local actual_root="$TMP_WORK/actual"
  local failed=0
  local pkg
  mkdir -p "$expected_root" "$actual_root"
  for pkg in "${FIRST_PARTY_PACKAGES[@]}"; do
    build_expected_package "$pkg" "$expected_root/$pkg" "$src"
    local actual="$ROOT/vendor/$pkg"
    if [[ ! -d "$actual" ]]; then
      echo "FAIL: missing vendored package vendor/$pkg (expected from Blood $VERSION + patches)" >&2
      failed=1
      continue
    fi
    if ! diff -ruN "$actual" "$expected_root/$pkg" > "$TMP_WORK/diff-$pkg"; then
      echo "FAIL: vendor/$pkg differs from Blood $VERSION + local patches" >&2
      if [[ "$pkg" == "ui" ]]; then
        echo "  restore with: scripts/refresh-vendor.sh --source \"$src\" (or update vendor/patches/blood-ui/*.patch)" >&2
      else
        echo "  restore with: scripts/refresh-vendor.sh --source \"$src\"" >&2
      fi
      sed -n '1,240p' "$TMP_WORK/diff-$pkg" >&2
      failed=1
    fi
  done
  return "$failed"
}

check_manifest_version
SRC=$(resolve_source)

if (( CHECK )); then
  status=0
  check_third_party || status=1
  verify_first_party "$SRC" || status=1
  if (( status != 0 )); then
    echo "refresh-vendor: vendor check failed" >&2
    exit 1
  fi
  echo "ok: first-party vendor tree matches Blood $VERSION + patches, and third-party inventory matches"
  exit 0
fi

# Refresh mode: never silently overwrite unexpected third-party drift.
if ! check_third_party; then
  echo "refresh-vendor: refusing to refresh while third-party vendor drift exists" >&2
  exit 1
fi

for pkg in "${FIRST_PARTY_PACKAGES[@]}"; do
  expected="$TMP_WORK/refresh-$pkg"
  build_expected_package "$pkg" "$expected" "$SRC"
  count=$LAST_PATCH_COUNT
  target="$ROOT/vendor/$pkg"
  if [[ -d "$target" ]] && diff -rq "$target" "$expected" >/dev/null 2>&1; then
    echo "unchanged vendor/$pkg (Blood $VERSION + $count patch(es))"
    continue
  fi
  rm -rf "$target"
  mv "$expected" "$target"
  echo "refreshed vendor/$pkg from Blood $VERSION + $count patch(es)"
done

echo "done: refreshed first-party vendor packages from Blood $VERSION (source: $SRC)"
