#!/bin/sh
# Install the Blood Split icon theme files and a desktop launcher for the current user.
# Usage: scripts/install-desktop.sh [path-to-blood-split]
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
data="${XDG_DATA_HOME:-$HOME/.local/share}"
exe="${1:-$root/blood-split}"

case "$exe" in
    /*) ;;
    *) exe="$(CDPATH= cd -- "$(dirname -- "$exe")" && pwd)/$(basename -- "$exe")" ;;
esac

if [ ! -x "$exe" ]; then
    echo "error: executable not found: $exe (build with scripts/build.sh first)" >&2
    exit 1
fi

mkdir -p "$data/icons/hicolor" "$data/applications"
cp -R "$root/assets/icons/hicolor/." "$data/icons/hicolor/"

escaped=$(printf '%s' "$exe" | sed 's/\\/\\\\/g; s/"/\\"/g')
desktop="$data/applications/blood-split.desktop"
cat > "$desktop" <<EOF
[Desktop Entry]
Type=Application
Version=1.0
Name=Blood Split
Comment=Lossless video splitter
Exec="$escaped" %F
TryExec=$exe
Icon=blood-split
Terminal=false
Categories=AudioVideo;Video;Utility;
StartupNotify=true
StartupWMClass=Blood-split
MimeType=video/mp4;video/x-matroska;video/x-msvideo;video/quicktime;video/x-m4v;
EOF
chmod 644 "$desktop"

if command -v update-desktop-database >/dev/null 2>&1; then
    update-desktop-database "$data/applications" >/dev/null 2>&1 || true
fi
if [ -f "$data/icons/hicolor/index.theme" ] && command -v gtk-update-icon-cache >/dev/null 2>&1; then
    gtk-update-icon-cache -q -t "$data/icons/hicolor" >/dev/null 2>&1 || true
fi

# Best-effort custom icon for the executable itself in file managers that honor GVfs metadata.
if command -v gio >/dev/null 2>&1; then
    icon_uri="file://$data/icons/hicolor/256x256/apps/blood-split.png"
    gio set "$exe" metadata::custom-icon "$icon_uri" >/dev/null 2>&1 || true
fi

echo "installed $desktop"
echo "installed icons in $data/icons/hicolor"
