#!/usr/bin/env bash
# Builds Baccan-Studio-<version>-x86_64.AppImage with linuxdeploy.
#
#   packaging/appimage/build-appimage.sh [output-dir]
#
# Needs: cmake, ninja, a C++20 compiler and the development packages listed in docs/DEVELOPMENT.md,
# plus curl (linuxdeploy and the AppImage runtime are downloaded into the build directory).
# JACK/PipeWire, ALSA, Vulkan,
# OpenGL and GLib/GIO are NOT bundled: they must come from the host so they match its audio server, GPU
# and GIO modules.
# Windows plugins (Wine/yabridge) also stay on the host (see docs/PLUGIN_HOSTING.md).
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
out="${1:-$root/build/appimage-out}"
mkdir -p "$out"
out="$(cd "$out" && pwd)"
work="$root/build/appimage"
appdir="$work/AppDir"
app_id="io.github.Baccan_Audio.BaccanStudio"
version="$(sed -n '/^project(/,/)/ s/.*VERSION[[:space:]]*\([0-9][0-9.]*\).*/\1/p' "$root/CMakeLists.txt" | head -n 1)"
version="${version:-0.3.0}"

mkdir -p "$work"
rm -rf "$appdir"

echo "==> Configure and build (Release)"
cmake -S "$root" -B "$work/build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX=/usr -DBACCAN_BUILD_TESTS=OFF
cmake --build "$work/build"
DESTDIR="$appdir" cmake --install "$work/build"

fetch_verified() (
    local target="$1" sha256="$2" url="$3" temp
    if [ -f "$target" ] && printf '%s  %s\n' "$sha256" "$target" | sha256sum --check --status; then
        exit 0
    fi
    echo "==> Downloading $(basename "$target")"
    temp="$(mktemp "$work/download.XXXXXX")"
    trap 'rm -f "$temp"' EXIT
    curl --proto '=https' --proto-redir '=https' -fsSL --retry 3 -o "$temp" "$url"
    if ! printf '%s  %s\n' "$sha256" "$temp" | sha256sum --check --status; then
        echo "Checksum mismatch: $url" >&2
        exit 1
    fi
    mv -f "$temp" "$target"
)

linuxdeploy_version=1-alpha-20251107-1
tool="$work/linuxdeploy-$linuxdeploy_version-x86_64.AppImage"
fetch_verified "$tool" c20cd71e3a4e3b80c3483cef793cda3f4e990aca14014d23c544ca3ce1270b4d \
    "https://github.com/linuxdeploy/linuxdeploy/releases/download/$linuxdeploy_version/linuxdeploy-x86_64.AppImage"
chmod +x "$tool"

# Prevent appimagetool from implicitly downloading the mutable `continuous` runtime.
runtime_version=20251108
export LDAI_RUNTIME_FILE="$work/runtime-$runtime_version-x86_64"
fetch_verified "$LDAI_RUNTIME_FILE" 2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d \
    "https://github.com/AppImage/type2-runtime/releases/download/$runtime_version/runtime-x86_64"

echo "==> Bundle libraries and create the AppImage"
export APPIMAGE_EXTRACT_AND_RUN=1      # no FUSE needed to run linuxdeploy itself
export LINUXDEPLOY_OUTPUT_VERSION="$version"
export OUTPUT="$out/Baccan-Studio-$version-x86_64.AppImage"
"$tool" --appdir "$appdir" \
    --executable "$appdir/usr/bin/baccan-studio" \
    --executable "$appdir/usr/bin/baccan-plugin-worker" \
    --desktop-file "$appdir/usr/share/applications/$app_id.desktop" \
    --icon-file "$appdir/usr/share/icons/hicolor/scalable/apps/$app_id.svg" \
    --exclude-library "libjack*" --exclude-library "libasound*" \
    --exclude-library "libvulkan*" --exclude-library "libGL*" --exclude-library "libEGL*" \
    --exclude-library "libglib-2*" --exclude-library "libgobject-2*" --exclude-library "libgio-2*" \
    --exclude-library "libgmodule-2*" --exclude-library "libgdk_pixbuf*" \
    --output appimage

echo "==> Done: $OUTPUT"
