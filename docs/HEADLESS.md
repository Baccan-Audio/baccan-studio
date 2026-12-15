# Headless use and ARM64 (Raspberry Pi)

Baccan Studio can make, save and render a song with **no window, no display server and no sound
card**: a script or an AI agent drives it over MCP, and the mix is rendered offline. This is how it
runs on a Raspberry Pi or any other server, x86_64 or aarch64.

## What works headless

The application binary runs headless with `--mcp-stdio`: the embedded MCP server
([AI_LAYER.md](AI_LAYER.md)) reads JSON-RPC from stdin and answers on stdout. In this mode the
application never calls `SDL_Init`, never opens a window and never needs a GPU. Audio hardware is
optional: the engine tries PipeWire/JACK and ALSA once and carries on without them (ALSA may print
`cannot find card '0'` on stderr), because rendering is offline.

| Step | MCP tools | CLI (`tools/baccan_ctl.py`) |
|------|-----------|-----------------------------|
| Create or open a project | `project_new`, `project_open`, `project_set_title`, `transport_set_state` (BPM) | `--headless --project FILE`, `do project_new` |
| Tracks and instruments | `track_create`, `plugin_load` (`baccan.synth`, `baccan.drums`, `baccan.sampler`, `baccan.player`, effects), `plugin_load_preset`, `plugin_set_param` | `do`, `load-plugin`, `set-param`, `load-preset` |
| Clips and notes | `clip_create_midi` (`notes_array`), `midi_add_notes`, `midi_update_notes`, `clip_create_audio`, `midi_import` | `do`, `midi-import` |
| Mix | `mixer_set_strip`, `send_set_routing`, `automation_set_lane` | `do` |
| Check | `audio_analyze` (peak, loudness, silence), `baccan://project/summary` | `do audio_analyze`, `read` |
| Save | `project_save` (a `path` is required headless) | `do project_save --path FILE` |
| Render | `export_mix` (WAV 16/24/32-bit float, FLAC, Ogg, Opus, MP3, AAC), `export_stems` | `do export_mix --path FILE` |

Every step goes through the `CommandBus`, as in the application, so a headless project opened later
in the window has a complete undo history of its own edits.

A project that already exists renders without MCP at all:

```bash
baccan-studio --config-dir=/tmp/baccan-cfg --project=song.baccan --export-wav=/tmp/song.flac
```

## A song from a script

`tools/headless_song.py` is a complete example, and the `headless_song` ctest: it starts a headless
session, makes four bars of drums (Baccan Drums), bass and lead (Baccan Synth, with a Baccan Delay),
saves `headless-song.baccan` and renders `headless-song.wav` (44.1 kHz, 16-bit), then checks the file is
not silent.

```bash
python3 tools/headless_song.py --out /tmp/song                      # build/release/baccan-studio
python3 tools/headless_song.py --out /tmp/song --binary /usr/bin/baccan-studio
```

The same with the command line alone: `baccan_ctl.py batch` runs one tool per JSON line in one
session, and later lines use earlier replies (`$id.field`):

```bash
cat > song.jsonl <<'EOF'
{"tool": "project_new", "args": {"discard_changes": true}}
{"tool": "transport_set_state", "args": {"bpm": 120}}
{"id": "t", "tool": "track_create", "args": {"name": "Lead", "kind": "instrument"}}
{"tool": "plugin_load", "args": {"track_id": "$t.track_id", "slot_role": "instrument", "plugin_id": "baccan.synth"}}
{"tool": "clip_create_midi", "args": {"track_id": "$t.track_id", "start_beat": 0, "length_beats": 4, "notes_array": [{"pitch": 60, "start_beat": 0, "length_beats": 1}, {"pitch": 64, "start_beat": 1, "length_beats": 1}, {"pitch": 67, "start_beat": 2, "length_beats": 2}]}}
{"tool": "project_save", "args": {"path": "/tmp/lead.baccan"}}
{"tool": "export_mix", "args": {"path": "/tmp/lead.wav", "sample_rate": 44100}}
EOF
python3 tools/baccan_ctl.py --headless --log /tmp/baccan.log batch song.jsonl
```

`baccan_ctl.py --headless` (or `--binary`) runs, in this order: `--binary`, `$BACCAN_BINARY`, the
checkout's `build/release` and `build/debug`, then `baccan-studio` on `PATH`. The session uses a
temporary settings folder unless `--config-dir` is given, and `--log FILE` keeps what the application
writes on stderr (otherwise discarded). A project is lost when the session ends unless a step saves it.
`baccan_ctl.py --headless tools WORD` lists the tools and their arguments. `project_new` starts with
one empty instrument track (`Instrument 1`), as File > New does.

An agent that speaks MCP can also start `baccan-studio --mcp-stdio --config-dir=DIR` itself as a stdio
MCP server.

## Build on ARM64 (Raspberry Pi 5) in Docker

The build is the normal one ([DEVELOPMENT.md](DEVELOPMENT.md)). To keep the host clean, build in a Debian trixie container
([packaging/docker/Dockerfile.build](../packaging/docker/Dockerfile.build)), which installs only the
documented build dependencies plus `python3` and `ffmpeg`. On the Pi (Debian 13, Docker):

```bash
git clone --recursive https://github.com/Baccan-Audio/baccan-studio && cd baccan-studio
docker build -t baccan-build -f packaging/docker/Dockerfile.build packaging/docker
docker run --rm --user "$(id -u):$(id -g)" -e HOME=/tmp -v "$PWD":/src -w /src baccan-build \
    sh -c 'cmake --preset release && cmake --build --preset release -j3'
docker run --rm --user "$(id -u):$(id -g)" -e HOME=/tmp -v "$PWD":/src -w /src baccan-build \
    ctest --preset release
docker run --rm --user "$(id -u):$(id -g)" -e HOME=/tmp -v "$PWD":/src -w /src baccan-build \
    python3 tools/headless_song.py --out /src/build/headless-demo
```

The container has no display, no GPU and no sound device: this is the headless case.

Notes for the Raspberry Pi 5 (8 GB):

- Use `-j3` (or less): a few translation units (`mcp_server.cpp`, the tests) take over 1 GB of RAM
  each with GCC, and four in parallel next to other services can run out of memory. A full release
  build with the tests took 21 minutes at `-j3` on a Raspberry Pi 5 (8 GB), with no warnings.
- Debian trixie's packages are recent enough: SDL 3.2, nlohmann/json 3.11, Catch2 3.7; only Dear
  ImGui, CLAP and the single-header decoders are downloaded (pinned, checked by SHA-256).
- The binary still links SDL3, OpenGL and Vulkan, because the window is in the same program; in
  headless mode they are loaded but never initialised. Running the binary outside the container needs
  their runtime libraries (`libsdl3-0`, `libgl1`, `libvulkan1`), not a display.

### What differed on aarch64

Checked on a Raspberry Pi 5 (Debian 13, GCC 14.2): the code has no x86 intrinsics or inline assembly
and builds with no warnings under `-Werror`. Two things were x86-specific and are fixed:

- **VST3 bundles** were always read from `Contents/x86_64-linux`; the folder now follows the CPU
  (`Vst3Host::kBundleArchDir`, `aarch64-linux` on ARM64), and another CPU's binary is never loaded.
- **Fused multiply-add.** GCC fuses `a * b + c` by default where the CPU has FMA, which aarch64
  always has and baseline x86_64 does not, so results differed in the last bit: the Baccan Limiter's
  -1 dB ceiling came out one float step higher and two limiter tests failed. The build now passes
  `-ffp-contract=off` (GCC, Clang), and ARM64 computes what x86_64 computes.

`char` is unsigned on aarch64; nothing in the code relies on its sign (GCC's `-Wextra` would flag a
comparison that does, and the build is clean).

## Limits

- **Plugins:** only native plugins for the machine's CPU load. On ARM64 that means the built-in
  Baccan devices (synth, drums, sampler, player, effects, analyzers) and CLAP / VST3 plugins built
  for aarch64 Linux (VST3 bundles: `Contents/aarch64-linux`). **Windows plugins through Wine and
  yabridge do not work on ARM64** (yabridge needs x86 Wine), and x86_64 Linux plugins do not load.
- **No live sound needed, none produced:** headless sessions render to files. Playback, recording
  and MIDI input need a PipeWire / JACK / ALSA device as in the application.
- **No window:** tools that show something (`player_open_editor`, `audio_editor_open`, `layout_load`,
  `layout_reset`, ...) are refused with the reason "this needs the application window", and
  `baccan://window` reports `available: false`.
- **Sounds that are not built in** (Baciccia libraries, samples) must be on disk; nothing is
  downloaded without `player_sound_install` and its consent flag.
- **Speed:** on a Raspberry Pi 5 the 9-second demo song (three instruments, one delay) loads and
  renders in about 0.6 s, roughly 15 times real time; heavy projects (many plugins, Baccan Tune,
  stretching) take correspondingly longer.
