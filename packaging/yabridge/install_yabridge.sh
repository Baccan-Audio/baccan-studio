#!/usr/bin/env bash
# Optional installer step: Windows plugin support (yabridge) for Baccan Studio.
#
# Wine >= 9.22 together with yabridge 5.1.1 (the latest release) registers mouse input at the wrong
# position inside plugin editors on XWayland (reFX Nexus, ...). The fix is in yabridge's main branch
# (PR #462, merged 2026-01-11) but not in a release yet. This script builds a pinned yabridge commit
# from source on this machine (GPL-3: nothing is redistributed) and installs the three files that
# matter into ~/.local/share/yabridge, keeping a backup so you can go back.
#
#   install_yabridge.sh --check      only report missing build dependencies
#   install_yabridge.sh              build and install (asks before replacing files)
#   install_yabridge.sh --yes        same, without asking
#   install_yabridge.sh --restore    put the latest backup back
#
# Options: --ref <git ref>   build another commit/tag (default: the verified pin below)
#          --target <dir>    install somewhere else (default: ~/.local/share/yabridge)
# It never runs sudo: missing packages are listed with the command to install them.
set -euo pipefail

PINNED_REF="7529c2d67330f7507649e903ce90782b58153a95"   # yabridge main, verified with reFX Nexus
REPO_URL="https://github.com/robbert-vdh/yabridge.git"
TARGET="${HOME}/.local/share/yabridge"
REF="$PINNED_REF"
ASSUME_YES=0
MODE="install"

while [ $# -gt 0 ]; do
    case "$1" in
        --check)   MODE="check" ;;
        --restore) MODE="restore" ;;
        --yes|-y)  ASSUME_YES=1 ;;
        --ref)     REF="${2:?--ref needs a value}"; shift ;;
        --target)  TARGET="${2:?--target needs a directory}"; shift ;;
        -h|--help) sed -n '2,19p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) echo "unknown option: $1" >&2; exit 2 ;;
    esac
    shift
done

say() { printf '%s\n' "$*"; }
die() { printf 'error: %s\n' "$*" >&2; exit 1; }

confirm() {
    [ "$ASSUME_YES" -eq 1 ] && return 0
    read -r -p "$1 [y/N] " answer
    [ "$answer" = "y" ] || [ "$answer" = "Y" ]
}

latest_backup() {
    # shellcheck disable=SC2012
    ls -1dt "${TARGET}".bak-* 2>/dev/null | head -n 1
}

if [ "$MODE" = "restore" ]; then
    backup="$(latest_backup)"
    [ -n "$backup" ] || die "no backup found next to ${TARGET}"
    say "Restoring ${backup} -> ${TARGET}"
    confirm "Replace the current installation?" || exit 1
    rm -rf "${TARGET}"
    cp -a "$backup" "${TARGET}"
    say "Done. Run 'yabridgectl sync' to refresh the plugin bridges."
    exit 0
fi

# ---- dependencies ------------------------------------------------------------------------------
missing=()
need() { command -v "$1" >/dev/null 2>&1 || missing+=("$1"); }
need git; need meson; need ninja; need winegcc; need wineg++; need pkg-config
if ! pkg-config --exists xcb 2>/dev/null; then missing+=("libxcb (development files)"); fi

if [ "${#missing[@]}" -gt 0 ]; then
    say "Missing build dependencies: ${missing[*]}"
    say "On Debian/Ubuntu:  sudo apt install git meson ninja-build wine64-tools libwine-dev libxcb1-dev pkg-config"
    say "On Fedora:         sudo dnf install git meson ninja-build wine-devel libxcb-devel pkgconf"
    say "On Arch:           sudo pacman -S git meson ninja wine libxcb pkgconf"
    [ "$MODE" = "check" ] && exit 1
    die "install the packages above and run this script again"
fi
say "Build dependencies: OK"
[ "$MODE" = "check" ] && exit 0

# ---- build -------------------------------------------------------------------------------------
work="$(mktemp -d "${TMPDIR:-/tmp}/baccan-yabridge.XXXXXX")"
trap 'rm -rf "$work"' EXIT
say "Cloning yabridge into ${work} ..."
git clone --quiet "$REPO_URL" "$work/src"
git -C "$work/src" checkout --quiet "$REF"
git -C "$work/src" submodule update --init --quiet 2>/dev/null || true
say "Building ${REF:0:12} (this takes a few minutes) ..."
(
    cd "$work/src"
    meson setup build --buildtype=release --cross-file=cross-wine.conf \
        -Dbitbridge=false -Dclap=false >/dev/null
    ninja -C build >/dev/null
)
for f in libyabridge-vst3.so yabridge-host.exe yabridge-host.exe.so; do
    [ -f "$work/src/build/$f" ] || die "build did not produce $f"
done

# ---- install (with backup) ---------------------------------------------------------------------
if [ -d "$TARGET" ]; then
    backup="${TARGET}.bak-$(date +%Y%m%d-%H%M%S)"
    confirm "Back up ${TARGET} to ${backup} and replace libyabridge-vst3.so, yabridge-host.exe(.so)?" || exit 1
    cp -a "$TARGET" "$backup"
    say "Backup: $backup"
else
    mkdir -p "$TARGET"
fi
for f in libyabridge-vst3.so yabridge-host.exe yabridge-host.exe.so; do
    install -m 0755 "$work/src/build/$f" "$TARGET/$f"
done
say "Installed into ${TARGET}."
if command -v yabridgectl >/dev/null 2>&1; then
    say "Running 'yabridgectl sync' ..."
    yabridgectl sync || say "yabridgectl sync failed; run it manually."
else
    say "yabridgectl not found in PATH: run 'yabridgectl sync' to refresh the bridges."
fi
say "Done. Restart Baccan Studio. To undo: $0 --restore"
