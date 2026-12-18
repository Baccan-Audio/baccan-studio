# Packaging and installation (M20)

Baccan Studio ships as a regular CMake install, an **AppImage** and an (experimental) **Flatpak**.
Desktop integration files live in [`packaging/`](../packaging):

| File | Purpose |
|------|---------|
| `io.github.Baccan_Audio.BaccanStudio.desktop` | Launcher (`Exec=baccan-studio %f` opens a project passed by the file manager) |
| `io.github.Baccan_Audio.BaccanStudio.svg` | Application icon (a ship's helm around a waveform) |
| `io.github.Baccan_Audio.BaccanStudio.mime.xml` | MIME type `application/x-baccan-project` for `*.baccan` (and the legacy `*.baccan.json`) |
| `io.github.Baccan_Audio.BaccanStudio.metainfo.xml` | AppStream metadata (software centers) |

The application ID is `io.github.Baccan_Audio.BaccanStudio`; the window reports it as its Wayland
`app_id` so the desktop can match the window with the launcher and icon. If the project later gets
its own domain, rename the four files and the ID in `CMakeLists.txt`, `app_shell.cpp` and the
manifests together.

## Install from source

```bash
cmake --preset release
cmake --build build/release -j"$(nproc)"
sudo cmake --install build/release --prefix /usr/local     # or any prefix
```

This installs `baccan-studio` and `baccan-plugin-worker` (they must stay in the same directory),
the desktop files above, `libavcodec`/`libavformat` as runtime dependencies, the documentation in `share/doc/baccan-studio` (Help → User Guide opens
`USER_GUIDE.md` from there), the demo project and the optional yabridge helper
(`share/baccan-studio/yabridge/install_yabridge.sh`). The built-in synth, effects and drum machine
are part of the executable; there is nothing else to install.

## AppImage

```bash
packaging/appimage/build-appimage.sh [output-dir]
```

Builds a Release configuration, installs it into an AppDir and runs
[linuxdeploy](https://github.com/linuxdeploy/linuxdeploy) (downloaded on first use). JACK/PipeWire,
ALSA, Vulkan, OpenGL and GLib/GIO are deliberately **not** bundled: they must match the host's audio
server, GPU driver and GIO modules (a bundled GLib breaks the host's `gvfs` modules). SDL3 is built
by CMake as a shared library and is picked up by the script (`LD_LIBRARY_PATH`) so that it gets
bundled. Windows plugins (Wine + yabridge) also stay on the host, so they work from an
AppImage exactly as from a native install.

**FFmpeg.** The audio layer links FFmpeg (`libavformat`, `libavcodec`, `libswresample`) for wide
audio input and the extra export formats, and zlib for the project container. The AppImage bundles
the FFmpeg libraries. A minimal build without FFmpeg is possible with `-DBACCAN_WITH_FFMPEG=OFF`
(only WAV, MP3, FLAC and Ogg input; WAV export; no Video panel). The Video panel (0.2) also needs
`libswscale`; without it the build still succeeds and the panel says video is not supported. Build packages on Debian/Ubuntu:
`libavformat-dev libavcodec-dev libavutil-dev libswresample-dev libswscale-dev zlib1g-dev`.

**JACK / PipeWire note.** The AppImage uses the host's `libjack.so.0`. If the status line says
`JACK: fallback` while PipeWire is running, your system `libjack` is the one from `jackd2`: install
`pipewire-jack` (or point `LD_LIBRARY_PATH` at PipeWire's drop-in directory, as `run.sh` does for
development builds) so that JACK clients talk to PipeWire.

## Flatpak (experimental)

`packaging/flatpak/io.github.Baccan_Audio.BaccanStudio.yml` is a development manifest. It has not
been built on a real system yet (`flatpak-builder` and the 24.08 runtime are not available on the
development machine) and needs vendored dependencies before it could go to Flathub: the CMake
project downloads them, SDL3 included, with `FetchContent`, which is not allowed in the Flathub
build sandbox. Inside the sandbox **Windows plugins cannot be
used**: yabridge and Wine live on the host. Use the native or AppImage build for them.

## Windows plugin support (optional step)

Windows plugins need [yabridge](https://github.com/robbert-vdh/yabridge). With Wine ≥ 9.22 the
released yabridge 5.1.1 misplaces the mouse in plugin editors on XWayland (see
[PLUGIN_HOSTING.md](PLUGIN_HOSTING.md#wine-10--yabridge-511-mouse-offset-xwayland) and decision
D-011 in [DECISIONS.md](DECISIONS.md)). The optional helper builds a pinned yabridge commit from
source and installs the three files that matter:

```bash
packaging/yabridge/install_yabridge.sh --check      # list missing build dependencies
packaging/yabridge/install_yabridge.sh              # build and install (asks first, keeps a backup)
packaging/yabridge/install_yabridge.sh --restore    # undo
```

It never runs `sudo`; missing packages are printed with the command for your distribution. Settings →
Plugins → Windows plugins shows the command to copy. Nothing is redistributed (yabridge is GPL-3
and is built on the user's machine). Once a yabridge release newer than 5.1.1 contains the fix, the
pin can be dropped.

## Releases

Tagging `vX.Y.Z` runs `.github/workflows/release.yml`, which builds the AppImage and attaches it to
the GitHub release. The AppImage build was reproduced in an Ubuntu 24.04 container (the same steps
as the workflow) and the result starts and renders with Vulkan on the host.
