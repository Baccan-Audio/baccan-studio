# Development

## Requirements

- Linux x86_64 or aarch64 (ARM64, e.g. Raspberry Pi 5: built and tested in Docker, see [HEADLESS.md](HEADLESS.md#build-on-arm64-raspberry-pi-5-in-docker))
- C++20 compiler: GCC ≥ 13 or Clang ≥ 17 (CI builds with both)
- CMake ≥ 3.25, Ninja
- Vulkan 1.1+ driver and loader headers (`libvulkan-dev`) for the Vulkan renderer — optional, OpenGL 3.3+ (4.6 preferred) is the fallback (see [D-010](DECISIONS.md#d-010--vulkan-renderer-with-opengl-fallback-m13))
- From M2: PipeWire with `pipewire-jack` (or JACK2) and JACK development headers

### System packages

| Distro | Command |
|--------|---------|
| Debian 13 trixie (amd64 / arm64) | `sudo apt install build-essential cmake ninja-build pkg-config libsdl3-dev libgl-dev libvulkan-dev libjack-jackd2-dev libasound2-dev zlib1g-dev libavformat-dev libavcodec-dev libavutil-dev libswresample-dev libswscale-dev nlohmann-json3-dev catch2` (also in [packaging/docker/Dockerfile.build](../packaging/docker/Dockerfile.build)) |
| Ubuntu ≥ 25.04 / Debian testing | `sudo apt install build-essential cmake ninja-build libsdl3-dev libgl-dev libvulkan-dev libjack-jackd2-dev pipewire-jack libasound2-dev` |
| Ubuntu 24.04 (no SDL3 package) | `sudo apt install build-essential cmake ninja-build libgl-dev libvulkan-dev libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxi-dev libxss-dev libxtst-dev libwayland-dev libxkbcommon-dev libjack-jackd2-dev pipewire-jack libasound2-dev` |
| Arch / Manjaro | `sudo pacman -S base-devel cmake ninja sdl3 mesa vulkan-headers vulkan-icd-loader pipewire-jack alsa-lib` |
| Fedora | `sudo dnf install gcc-c++ cmake ninja-build SDL3-devel mesa-libGL-devel vulkan-loader-devel pipewire-jack-audio-connection-kit-devel alsa-lib-devel` |

### Dependencies

Managed in [cmake/BaccanDependencies.cmake](../cmake/BaccanDependencies.cmake) with pinned versions:

| Dependency | Version | Source |
|------------|---------|--------|
| SDL3 | ≥ 3.2 (fetches 3.4.2) | System package if found, otherwise `FetchContent` |
| nlohmann/json | ≥ 3.11 (fetches 3.12.0) | System package if found, otherwise `FetchContent` |
| Dear ImGui | v1.92.9b-docking | `FetchContent`, built as the `baccan::imgui` static library |
| Catch2 | ≥ 3 (fetches 3.16.1) | System package if found, otherwise `FetchContent` (tests only) |

Third-party includes are `SYSTEM` and our warning flags never apply to them (SPEC `ST-2`).

Every target, dependencies included, is built with `-ffp-contract=off` (GCC, Clang): no fused multiply-add
unless the code asks for one, so aarch64 and x86_64 compute the same samples ([HEADLESS.md](HEADLESS.md#what-differed-on-aarch64)).

> **Conda users:** conda prefixes found on `PATH` are ignored by default (`BACCAN_IGNORE_CONDA=ON`) so that conda's headers and libraries don't leak into the native build.

## Build

With presets ([CMakePresets.json](../CMakePresets.json)):

```bash
cmake --preset debug          # or: release, asan, rtsan
cmake --build --preset debug
ctest --preset debug
```

Build trees go to `build/<preset>/`.

Without presets:

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build
```

### CMake options

| Option | Default | Meaning |
|--------|---------|---------|
| `BACCAN_WERROR` | `ON` | `-Werror` on project targets |
| `BACCAN_BUILD_TESTS` | `ON` | Build the Catch2 test suite |
| `BACCAN_SANITIZER` | empty | e.g. `address;undefined` or `realtime` |
| `BACCAN_IGNORE_CONDA` | `ON` | Ignore conda prefixes when searching packages |

### Targets

| Target | Content |
|--------|---------|
| `baccan_core` | Platform-independent code (settings, paths, video-driver policy, `SpscQueue<T>`); no SDL/ImGui, unit-tested |
| `baccan_audio` | Real-time PipeWire/JACK audio engine, `AudioGraph` (Sources → Groups → Aux → Master), `Transport`, `ChannelStrip`, `Graveyard` and built-in devices (`-fno-exceptions -fno-rtti`) |
| `baccan_ui` | SDL3 + Vulkan/OpenGL renderer + ImGui shell, theme, panels (Transport, Timeline, Mixer, Inspector) |
| `baccan-studio` | The application |
| `baccan_tests` | Catch2 tests, registered with CTest |

### Build in Docker

[packaging/docker/Dockerfile.build](../packaging/docker/Dockerfile.build) is a Debian trixie image with only
the build dependencies; the checkout is mounted, nothing is installed on the host. It works on amd64 and
arm64 alike; the commands, and the notes for a Raspberry Pi (use `-j3`), are in
[HEADLESS.md](HEADLESS.md#build-on-arm64-raspberry-pi-5-in-docker).

## Run

```bash
./build/debug/baccan-studio
```

| Flag | Meaning |
|------|---------|
| `--frames=N` | Render N frames and exit, printing the average FPS (smoke test; VSync off) |
| `--screenshot=FILE` | With `--frames`, save a BMP of the main window after the last frame |
| `--config-dir=DIR` | Use DIR instead of `~/.config/baccan-studio` |
| `--mcp-stdio` | No window: the MCP server on stdin / stdout ([HEADLESS.md](HEADLESS.md)) |
| `--project=FILE --export-wav=OUT` | No window: render FILE to OUT (format from the extension) and exit |
| `--reset-layout` | Discard the saved layout |
| `--version`, `--help` | |

| Environment variable | Meaning |
|----------------------|---------|
| `BACCAN_VIDEO_DRIVER` | `x11` (default on Wayland, SPEC `WN-1`), `auto` (let SDL pick) or `wayland`; overrides the setting |

### Per-user files

Stored in `$XDG_CONFIG_HOME/baccan-studio/` (default `~/.config/baccan-studio/`):

| File | Content |
|------|---------|
| `settings.json` | Video driver, VSync, UI scale, panel state, audio / MIDI / plugin / MCP / library preferences — see [SETTINGS.md](SETTINGS.md) |
| `imgui.ini` | Dock layout and window geometry managed by Dear ImGui |

## Tests

```bash
ctest --preset debug
```

Catch2 v3 ([D-003](DECISIONS.md#d-003--test-framework)). Tests live in `tests/`, mirroring `src/`.

Tests never touch your own settings, presets or recordings: every test binary points the XDG config,
data and cache folders into a temporary directory before the first test
(`tests/isolated_user_dirs.cpp`), also when it is started by hand. Link that file into any new test
binary, and give a test that starts the application its own folders (as `tools/test_mcp_song.py`
does).

## CI

GitHub Actions workflow in `.github/workflows/ci.yml`:

- **docs** job: Markdown lint and offline link check.
- **build** job: configure, build and test with GCC and Clang on Ubuntu 24.04 (SDL3 is built from source there).

> Note: the account's Actions minutes may be exhausted; failing runs for that reason are expected and not a code issue.

## Tooling

- `clang-format` ([.clang-format](../.clang-format)) and `clang-tidy` ([.clang-tidy](../.clang-tidy))
- AddressSanitizer / UndefinedBehaviorSanitizer: `asan` preset
- RealtimeSanitizer (Clang ≥ 20) to verify the audio thread: `rtsan` preset
- `pw-top`, `qpwgraph` to inspect the PipeWire graph (from M2)

## Troubleshooting

- **No monitors reported** (displays asleep, headless XWayland): the shell substitutes the main window geometry for invalid monitors instead of asserting. Detached windows may not be mapped by the compositor until a real output is active.
