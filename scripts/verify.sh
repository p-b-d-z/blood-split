#!/bin/sh
# Verify the pure-Blood build:
#   - all media codecs/containers are Blood or vendored pure-Blood smear libraries
#   - no FFmpeg libraries, headers, executables or external codec libraries are used
#   - Blood check / lint / test / build all pass
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$root"
echo "== static scan: pure-Blood media, no FFmpeg or external codec libraries"
if [ -e app/media/media_shim.c ] || [ -e app/media/media_shim.h ] || [ -e app/media/codec_shim.c ] || [ -e app/codec.blood ]; then
    echo "FAIL: legacy native shim files still exist" >&2
    exit 1
fi
if grep -rnE 'std\.sys\.command\("(ffmpeg|ffprobe)|spawn_io|run_capture_batch|IoChild' app/*.blood; then
    echo "FAIL: FFmpeg process/CLI code found in app/*.blood" >&2
    exit 1
fi
if grep -rnE '#include *[<"](libav|libsw|wels/codec|x264|x265|libde265|fdk-aac)|avformat_|avcodec_|sws_scale|swr_convert|bsc_dec_|bsc_enc_|bsc_aac_' app/package.blood app/*.blood app/*.c app/*.h 2>/dev/null; then
    echo "FAIL: FFmpeg or external codec reference found in app sources" >&2
    exit 1
fi
if grep -rnE 'libs:.*(avformat|avcodec|avutil|swscale|swresample|openh264|x264|x265|de265|fdk-aac)' app/package.blood; then
    echo "FAIL: FFmpeg or external codec library linked in app/package.blood" >&2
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
echo "ok: pure-Blood media layer"

echo "== vendor integrity"
"$root/scripts/refresh-vendor.sh" --check

echo "== Blood gates"
"$root/scripts/blood-version.sh" check
node tools/blood-lint/cli.mjs
node tools/blood-lint/cli.mjs --debt
node --test tests/anti-slop.test.mjs
node --test tests/lint-policy.test.mjs
node --test tests/blood-version.test.mjs
node --test tests/vendor.test.mjs
"$root/scripts/blood.sh" check blood_split
"$root/scripts/blood.sh" test blood_split
"$root/scripts/blood.sh" build blood_split.main -o blood-split

echo "== binary: no FFmpeg or external codec libraries linked"
libs=$(ldd ./blood-split)
if printf '%s\n' "$libs" | grep -E 'libav|libsw|openh264|x264|x265|de265|fdk-aac|not found'; then
    echo "FAIL: FFmpeg, external codec library or unresolved dependency found in ldd output" >&2
    exit 1
fi
printf '%s\n' "$libs" | grep -E 'xcb|dbus|wgpu|freetype|harfbuzz|fontconfig|wayland|xkb' || true
if readelf -d ./blood-split | grep -iE 'rpath|runpath' | grep -iE 'ffmpeg|codec|\.deps'; then
    echo "FAIL: binary RPATH references FFmpeg/codec sysroot" >&2
    exit 1
fi
if strings ./blood-split | grep -iE 'libavformat|libavcodec|libavutil|libswscale|libswresample|ffmpeg|ffprobe'; then
    echo "FAIL: binary contains FFmpeg literals" >&2
    exit 1
fi
echo "ok: no external codec libs, no FFmpeg RPATH, no FFmpeg literals in binary"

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
