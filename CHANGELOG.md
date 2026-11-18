# Changelog

All notable changes to this project are documented in this file.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/) and the project adheres to [Semantic Versioning](https://semver.org/).
Pre-releases follow the `v0.1.0-alpha.N` scheme (one per milestone, see [ROADMAP.md](ROADMAP.md)).

## [Unreleased]

## [0.1.0-alpha.3] - 2026-11-18

### Added

- **M3 — Timeline, MIDI/Audio clips, detachable Piano Roll → First Playable:**
  - `ProjectModel`: canonical in-memory representation of tracks (Instrument, Audio, Aux), channel strips, devices/parameters, sends, MIDI clips (`MidiNote`), RAM-preloaded audio clips (`AudioClipBuffer`), transport and master bus.
  - `CommandBus`: central dispatcher for all `ProjectModel` mutations with full Undo/Redo stacks (`Ctrl+Z` / `Ctrl+Y`), continuous drag coalescing and thread-safe async command queue (SPEC `CB-1..CB-3`).
  - `.baccan.json` persistence (`project_io.*`) with mandatory `format_version`, lossless save/load round-trip and relative external WAV resolution (SPEC `PS-1..PS-4`).
  - RIFF/WAVE decoder (`load_wav_file`: 8/16/24/32-bit PCM & 32-bit IEEE float) and 16-bit PCM stereo WAV exporter (`write_wav_file`).
  - Offline project render / bounce to WAV (`AudioEngine::render_offline_to_wav`, CLI `--export-wav=FILE` and *File → Export WAV...*, SPEC `PS-6`, D-008).
  - Real-time sample-accurate MIDI clip and RAM audio clip playback scheduled inside immutable `GraphPlan`s with loop-boundary note-off handling and zero RT allocations.
  - `TimelineView`: track creation (`+ Inst`, `+ Audio`, `+ Aux`) synced 1:1 with the Mixer, time grid with GPU zoom and configurable snap, shaded loop region, MIDI & Audio clip rendering (note bars & waveform preview), drag move/resize, right-click delete and double-click to open the Piano Roll.
  - Dockable and detachable **Piano Roll** panel (`PianoRollView`): pitch/time grid with left-hand audition keyboard, note insertion, move, resize, delete, bottom velocity lane editing and live transport playhead.
  - **First Playable** demo song project and rendered WAV committed in `assets/demo/first_playable_demo.baccan.json` and `assets/demo/first_playable_demo.wav`.

## [0.1.0-alpha.2] - 2026-11-18

### Added

- **M2 — PipeWire/JACK audio engine, 1:1 + Aux routing & Baccan Basic Synth:**
  - `SpscQueue<T, Capacity>` wait-free, lock-free single-producer / single-consumer ring buffer with cache-line isolation and concurrency unit tests.
  - `baccan_audio` library compiled with `-fno-exceptions -fno-rtti` (SPEC `ST-3`).
  - `AudioEngine` on `libjack` (connected to PipeWire via `pipewire-jack`, with automatic `RPATH` discovery and deterministic fallback clock for headless environments), stereo output ports and JACK MIDI input port (`midi_in`).
  - Fixed-size, trivially-copyable `EngineCommand` packet and UI → Audio SPSC command queue.
  - Audio → UI telemetry (`EngineTelemetry`, `AtomicMeter` stereo Peak/RMS with hold decay, CPU load, xrun counter, oscilloscope SPSC ring buffer).
  - `Graveyard` SPSC queue and background maintenance thread for off-RT destruction of retired execution plans, tracks and devices.
  - 3-stage `AudioGraph` (Stage 1: Sources → Stage 2: Aux Returns with Pre/Post-Fader Sends → Stage 3: Master Bus), iterative Kahn topological cycle rejection (SPEC `RO-2`, `RO-3`), and atomic immutable `GraphPlan` swap.
  - Atomic `Transport` (play/stop/rec, BPM clamping, sample/beat conversion, loop wrapping, allocation-free `bar.beat.tick` formatting).
  - CLAP-inspired internal device interface (`AudioDevice`, `ProcessContext`, `NoteEvent`, `ParamInfo`, `OnePoleSmoother`).
  - **Baccan Basic Synth** (`builtin.basic_synth`): 16-voice polyphonic subtractive synthesizer with oldest-note voice stealing, band-limited PolyBLEP oscillator (Sine, Saw, Square, Triangle), Cytomic trapezoidal state-variable low-pass filter with envelope modulation, and ADSR envelope.
  - Built-in effects: **Baccan Stereo Delay** (`builtin.delay`) and **Baccan Algorithmic Reverb** (`builtin.reverb`, Freeverb topology), defaulting to 100 % wet on Aux Tracks (SPEC §7.2).
  - `ChannelStrip`: instrument slot, serial FX insert slots, Pre/Post-Fader Aux Sends, smoothed fader gain and equal-power pan, mute/solo, atomic stereo Peak/RMS meters.
  - Dockable and detachable **Device Rack** panel (`DevicePanel`) with rotary parameter knobs, live formatted parameter readouts, device loader and interactive piano strip.
  - 1:1 **MixerView** and **TimelineView** integration showing Source Tracks, Aux Returns and Master Bus with live GPU Peak/RMS meters and moving transport playhead.
  - Computer-keyboard (QWERTY) and JACK MIDI live playing of the selected Instrument Track.
  - Real-time allocation safety verification (`ScopedRtAudioGuard` and global `operator new`/`delete` hooks asserting 0 allocations on the RT thread).

## [0.1.0-alpha.1] - 2026-11-18

### Added

- Private GitHub repository.
- README with project vision and the etymology of *Baccàn*.
- `SPEC.md`: canonical technical specification v0.1 (English, structured from the original Italian draft).
- ROADMAP to v0.1.0-alpha (milestones M0–M5, First Playable gate after M3).
- CONTRIBUTING, AGENTS.md and technical documentation in `docs/`.
- Original specification archived in `docs/reference/`.
- GPL-3.0 license.
- GitHub Actions CI workflow (docs lint + CMake build once sources exist).
- GitHub milestones and issues mirroring the roadmap.
- `.clang-format`, `.clang-tidy` and `CMakePresets.json` (`debug`, `release`, `asan`, `rtsan`).
- Decisions D-002 (OpenGL first, Vulkan later) and D-003 (Catch2 v3) accepted.
- **M1 — application shell:**
  - CMake build with `baccan_core`, `baccan_ui` and `baccan-studio` targets; `-Wall -Wextra -Werror` on project targets only; pinned dependencies (SDL3, Dear ImGui docking, nlohmann/json, Catch2) preferring system packages; conda prefixes ignored.
  - `AppShell`: SDL3 + OpenGL 4.6 (3.3 fallback) + Dear ImGui with docking and multi-viewport.
  - X11/XWayland forced on Wayland sessions by default, configurable via settings or `BACCAN_VIDEO_DRIVER`; automatic fallback if X11 is unavailable.
  - Dark high-contrast theme with brass accent, system font loading, DPI scaling.
  - Default layout with Transport Bar, Timeline View (GPU grid/ruler, Ctrl+wheel zoom, scroll) and Mixer View (Master strip with pan knob, fader, stereo meters).
  - "Detached (Independent Window)" toggle per panel (button + View menu): panels become independent OS windows (`NoAutoMerge`), geometry and last dock node persisted in `settings.json`; layout persisted in `imgui.ini`; *View → Reset layout*.
  - CLI flags `--frames`, `--screenshot`, `--config-dir`, `--reset-layout`, `--version`.
  - Unit tests for settings serialization and video-driver policy.

### Fixed

- Robustness when the platform reports no or zero-sized monitors (ImGui assertion).
- A panel persisted as detached was re-docked on the first run because building the default layout reset panel states.
- Third-party dependencies are now `SYSTEM` includes and excluded from clang-tidy; project sources are clang-tidy clean.

[Unreleased]: https://github.com/daino-selvatico/baccan-studio/compare/v0.1.0-alpha.3...HEAD
[0.1.0-alpha.3]: https://github.com/daino-selvatico/baccan-studio/compare/v0.1.0-alpha.2...v0.1.0-alpha.3
[0.1.0-alpha.2]: https://github.com/daino-selvatico/baccan-studio/compare/v0.1.0-alpha.1...v0.1.0-alpha.2
[0.1.0-alpha.1]: https://github.com/daino-selvatico/baccan-studio/releases/tag/v0.1.0-alpha.1
