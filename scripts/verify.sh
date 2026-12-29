#!/bin/sh
# Verify the external-codec Blood build:
#   - codec dependencies installed via scripts/install-deps.sh (OpenH264, x264/x265,
#     libde265, fdk-aac) - no FFmpeg libraries, headers or executables anywhere
#   - containers, detection and cut logic are pure Blood
#   - Blood check / lint / test / build all pass
#   - binary links the non-FFmpeg codec libs, links no libav*/libsw*, and has no FFmpeg literals
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$root"
echo "== scripted codec dependencies"
"$root/scripts/install-deps.sh"

echo "== static scan: pure-Blood containers, non-FFmpeg codec bridge, no FFmpeg invocations"
if [ -e app/media/media_shim.c ] || [ -e app/media/media_shim.h ]; then
    echo "FAIL: legacy FFmpeg media_shim files still exist" >&2
    exit 1
fi
if grep -rnE 'std\.sys\.command\("(ffmpeg|ffprobe)|spawn_io|run_capture_batch|IoChild' app/*.blood; then
    echo "FAIL: FFmpeg process/CLI code found in app/*.blood" >&2
    exit 1
fi
if grep -rnE '#include *[<"](libav|libsw)|avformat_|avcodec_|av_register|sws_scale|swr_convert' app/package.blood app/*.blood app/media/*.c app/media/*.h 2>/dev/null; then
    echo "FAIL: FFmpeg library reference found in app sources" >&2
    exit 1
fi
if grep -rnE 'libs:.*(avformat|avcodec|avutil|swscale|swresample)' app/package.blood; then
    echo "FAIL: FFmpeg library linked in app/package.blood" >&2
    exit 1
fi
cmds=$(grep -rn 'std\.sys\.command(' app/*.blood || true)
if [ -n "$cmds" ]; then
    if printf '%s\n' "$cmds" | grep -v 'xdg-open' | grep -q .; then
        echo "FAIL: unexpected process launch in app/*.blood:" >&2
        printf '%s\n' "$cmds" >&2
        exit 1
    fi
    echo "only external command (Open folder):"
    printf '%s\n' "$cmds"
fi
echo "ok: pure-Blood AVI/MP4/MKV containers; only external codec libraries are non-FFmpeg"

echo "== Blood gates"
node tools/blood-lint/cli.mjs
node --test tests/anti-slop.test.mjs
"$root/scripts/blood.sh" check blood_split
"$root/scripts/blood.sh" test blood_split
"$root/scripts/blood.sh" build blood_split.main -o blood-split

echo "== binary: non-FFmpeg codec libraries linked, no libav*/libsw*"
libs=$(ldd ./blood-split)
if printf '%s\n' "$libs" | grep -E 'libav|libsw|not found'; then
    echo "FAIL: FFmpeg library or unresolved dependency found in ldd output" >&2
    exit 1
fi
for need in libopenh264 libx264 libx265 libde265 libfdk-aac; do
    if ! printf '%s\n' "$libs" | grep -q "$need"; then
        echo "FAIL: expected codec library $need not linked" >&2
        exit 1
    fi
done
printf '%s\n' "$libs" | grep -E 'openh264|x264|x265|de265|fdk-aac|libwgpu' || true
if readelf -d ./blood-split | grep -iE 'rpath|runpath' | grep -i 'ffmpeg'; then
    echo "FAIL: binary RPATH references FFmpeg" >&2
    exit 1
fi
if strings ./blood-split | grep -iE 'libavformat|libavcodec|libavutil|libswscale|libswresample|ffmpeg|ffprobe'; then
    echo "FAIL: binary contains FFmpeg literals" >&2
    exit 1
fi
echo "ok: no libav*/libsw* in ldd, no FFmpeg RPATH, no FFmpeg literals in binary"

echo "== clean-environment binary check (empty PATH has no ffmpeg/ffprobe)"
empty=$(mktemp -d /tmp/bs-empty-path.XXXXXX)
trap 'rmdir "$empty" 2>/dev/null || true' EXIT
out=$(env -i HOME="$HOME" PATH="$empty" /usr/bin/ldd ./blood-split)
if printf '%s\n' "$out" | grep -q 'not found'; then
    echo "FAIL: unresolved shared library without PATH:" >&2
    printf '%s\n' "$out" >&2
    exit 1
fi
echo "ok: all shared libraries resolve with an empty PATH and empty environment"
echo "== done"
