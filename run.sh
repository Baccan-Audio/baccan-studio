#!/usr/bin/env bash
# Quick launcher for Baccan Studio from the repository root.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

# Prefer PipeWire's drop-in libjack.so.0 when available.
for pw_dir in "/usr/lib/x86_64-linux-gnu/pipewire-0.3/jack" "${HOME}/.local/lib/pipewire-jack"; do
    if [[ -f "${pw_dir}/libjack.so.0" ]]; then
        export LD_LIBRARY_PATH="${pw_dir}${LD_LIBRARY_PATH:+:${LD_LIBRARY_PATH}}"
        break
    fi
done

BIN="${ROOT_DIR}/build/release/baccan-studio"
if [[ ! -x "${BIN}" ]]; then
    if [[ -x "${ROOT_DIR}/build/debug/baccan-studio" ]]; then
        BIN="${ROOT_DIR}/build/debug/baccan-studio"
    else
        echo "Building Baccan Studio (Release)..."
        cmake -S "${ROOT_DIR}" -B "${ROOT_DIR}/build/release" -G Ninja -DCMAKE_BUILD_TYPE=Release
        cmake --build "${ROOT_DIR}/build/release"
    fi
fi

exec "${BIN}" "$@"
