#!/usr/bin/env bash
# Builds Baccan-Studio-<version>-x86_64.AppImage with linuxdeploy.
#
#   packaging/appimage/build-appimage.sh [output-dir]
#
# Needs: cmake, ninja, a C++20 compiler and the development packages listed in docs/DEVELOPMENT.md,
# plus curl (linuxdeploy is downloaded once into the build directory). JACK/PipeWire, ALSA, Vulkan
# and OpenGL are NOT bundled: they must come from the host so they match its audio server and GPU.
# Windows plugins (Wine/yabridge) also stay on the host (see docs/PLUGIN_HOSTING.md).
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
out="${1:-$root/build/appimage-out}"
work="$root/build/appimage"
appdir="$work/AppDir"
app_id="io.github.Baccan_Audio.BaccanStudio"
version="$(sed -n '/^project(/,/)/ s/.*VERSION[[:space:]]*\([0-9][0-9.]*\).*/\1/p' "$root/CMakeLists.txt" | head -n 1)"
version="${version:-0.3.0}"

mkdir -p "$work" "$out"
rm -rf "$appdir"

echo "==> Configure and build (Release)"
cmake -S "$root" -B "$work/build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX=/usr -DBACCAN_BUILD_TESTS=OFF
cmake --build "$work/build"
DESTDIR="$appdir" cmake --install "$work/build"

tool="$work/linuxdeploy-x86_64.AppImage"
if [ ! -x "$tool" ]; then
    echo "==> Downloading linuxdeploy"
    curl -fL --retry 3 -o "$tool" \
        "https://github.com/linuxdeploy/linuxdeploy/releases/download/continuous/linuxdeploy-x86_64.AppImage"
    chmod +x "$tool"
fi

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
    --output appimage

echo "==> Done: $OUTPUT"
