#!/bin/sh
# Install codec development headers and shared libraries without root.
#
# Provides: OpenH264, x264, x265, libde265 (H.265 decoder), fdk-aac.
# Prefers complete system packages when all five are installed under /usr.
# Otherwise downloads Ubuntu .deb files into .deps/debs and extracts them into
# .deps/sysroot using apt-get download + dpkg-deb -x (no sudo required).
#
# Environment:
#   FORCE_LOCAL=1   Ignore system packages and always populate .deps/sysroot.
#
# Safe to rerun: already-downloaded debs and already-extracted packages are
# skipped. Never runs apt-get install and never invokes FFmpeg.

set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$SCRIPT_DIR/.." && pwd)

DEPS_DIR="$ROOT/.deps"
SYSROOT="$DEPS_DIR/sysroot"
DEB_DIR="$DEPS_DIR/debs"
MARKER_DIR="$SYSROOT/.dpkg-extracted"

# Exact Ubuntu 24.04 (noble) amd64 package names.
PACKAGES="
libopenh264-dev
libopenh264-7
libx264-dev
libx264-164
libx265-dev
libx265-199
libde265-dev
libde265-0
libfdk-aac-dev
libfdk-aac2
"

if command -v dpkg-architecture >/dev/null 2>&1; then
    MULTIARCH=$(dpkg-architecture -qDEB_HOST_MULTIARCH 2>/dev/null || true)
else
    MULTIARCH=""
fi
if [ -z "$MULTIARCH" ]; then
    MULTIARCH=$(gcc -print-multiarch 2>/dev/null || true)
fi
if [ -z "$MULTIARCH" ]; then
    MULTIARCH="x86_64-linux-gnu"
fi

SYS_INC="/usr/include"
SYS_LIB="/usr/lib/$MULTIARCH"

sys_headers_ok() {
    for h in \
        "$SYS_INC/wels/codec_api.h" \
        "$SYS_INC/x264.h" \
        "$SYS_INC/x265.h" \
        "$SYS_INC/libde265/de265.h" \
        "$SYS_INC/fdk-aac/aacdecoder_lib.h"
    do
        [ -f "$h" ] || return 1
    done
    return 0
}

sys_libs_ok() {
    for lib in libopenh264 libx264 libx265 libde265 libfdk-aac; do
        if [ ! -e "$SYS_LIB/$lib.so" ] && [ ! -e "/usr/lib/$lib.so" ]; then
            return 1
        fi
    done
    return 0
}

pkgconfig_all_ok() {
    for pc in openh264 x264 x265 libde265 fdk-aac; do
        pkg-config --exists "$pc" 2>/dev/null || return 1
    done
    return 0
}

if [ "${FORCE_LOCAL:-0}" != "1" ]; then
    if pkgconfig_all_ok || { sys_headers_ok && sys_libs_ok; }; then
        echo "codec-deps: all five system codec packages found (pkg-config/headers+libs)."
        echo "codec-deps: mode=system include=$SYS_INC lib=$SYS_LIB"
        exit 0
    fi
fi

echo "codec-deps: mode=local sysroot=$SYSROOT"
mkdir -p "$DEB_DIR" "$SYSROOT" "$MARKER_DIR"

download_deb() {
    pkg=$1
    for existing in "$DEB_DIR/${pkg}"_*.deb; do
        if [ -f "$existing" ]; then
            printf '%s\n' "$existing"
            return 0
        fi
    done
    echo "codec-deps: downloading $pkg" >&2
    if ! (cd "$DEB_DIR" && apt-get download "$pkg" >/dev/null); then
        echo "codec-deps: ERROR: apt-get download failed for $pkg" >&2
        return 1
    fi
    for existing in "$DEB_DIR/${pkg}"_*.deb; do
        if [ -f "$existing" ]; then
            printf '%s\n' "$existing"
            return 0
        fi
    done
    echo "codec-deps: ERROR: downloaded deb for $pkg not found in $DEB_DIR" >&2
    return 1
}

for pkg in $PACKAGES; do
    # Check whether the package is already cached so status output is accurate.
    cached=""
    for existing in "$DEB_DIR/${pkg}"_*.deb; do
        if [ -f "$existing" ]; then
            cached=$existing
            break
        fi
    done
    if [ -n "$cached" ]; then
        deb=$cached
        echo "codec-deps: [cached] $pkg -> $(basename "$deb")"
    else
        deb=$(download_deb "$pkg")
        echo "codec-deps: [downloaded] $pkg -> $(basename "$deb")"
    fi

    marker="$MARKER_DIR/$pkg.ok"
    if [ -f "$marker" ]; then
        echo "codec-deps: [extracted] $pkg (already present)"
    else
        dpkg-deb -x "$deb" "$SYSROOT"
        : > "$marker"
        echo "codec-deps: [extracted] $pkg -> $SYSROOT"
    fi
done

# Verify the expected headers and linker symlinks exist.
missing=""
for rel in \
    usr/include/wels/codec_api.h \
    usr/include/x264.h \
    usr/include/x265.h \
    usr/include/libde265/de265.h \
    usr/include/fdk-aac/aacdecoder_lib.h \
    "usr/lib/$MULTIARCH/libopenh264.so" \
    "usr/lib/$MULTIARCH/libx264.so" \
    "usr/lib/$MULTIARCH/libx265.so" \
    "usr/lib/$MULTIARCH/libde265.so" \
    "usr/lib/$MULTIARCH/libfdk-aac.so"
do
    if [ ! -e "$SYSROOT/$rel" ]; then
        missing="$missing $rel"
    fi
done

if [ -n "$missing" ]; then
    echo "codec-deps: ERROR: missing extracted files:" >&2
    for m in $missing; do
        echo "  $m" >&2
    done
    exit 1
fi

echo "codec-deps: ready include=$SYSROOT/usr/include lib=$SYSROOT/usr/lib/$MULTIARCH"
