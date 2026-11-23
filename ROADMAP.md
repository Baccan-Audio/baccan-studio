# Roadmap — Baccan Studio v0.2.0-alpha

> **Living document.** Update it in every PR that completes (or changes) an item.
> Each checkbox maps to a GitHub issue in the matching [milestone](https://github.com/Baccan-Audio/baccan-studio/milestones).
> Update rules at the bottom of this file and in [CONTRIBUTING.md](CONTRIBUTING.md).

**Last updated:** 2026-11-20 · **Current milestone:** **M23 — Expressive editing** (`v0.4.0-alpha.4`); M22 done (`v0.4.0-alpha.2`), VST3 controllers on `main` (`v0.4.0-alpha.3`) · **Release goal:** `v0.3.0` = first publishable release (M14–M20; tagged `v0.3.0` on `release/0.3.0`)

## Legend

| Mark | Meaning |
|------|---------|
| `[ ]` | To do |
| `[~]` | In progress |
| `[x]` | Done and verified |
| `[-]` | Dropped / postponed (with reason) |

## Overview

```mermaid
flowchart LR
    M0["M0 · Repo foundations"] --> M1["M1 · GPU app shell and detachable windows"]
    M1 --> M2["M2 · Audio engine, 1:1 + Aux graph, Basic Synth"]
    M2 --> M3["M3 · Timeline, Piano Roll, save/load"]
    M3 --> FP{{"🎵 First Playable"}}
    FP --> M4["M4 · CLAP / VST3 / yabridge hosting"]
    M4 --> M5["M5 · MCP server and Extension SDK"]
    M5 --> R["🚀 v0.1.0-alpha"]
    R --> M55["M5.5 · Multi-Wave Synth & FX Suite"]
    M55 --> M6["M6 · Automation Lanes"]
    M6 --> M7["M7 · Browser Panel"]
    M7 --> M8["M8 · Audio Recording"]
    M8 --> M9["M9 · baccan-drums"]
    M9 --> M10["M10 · Sandboxing & Multi-core"]
    M10 --> M11["M11 · AI Layer 2 & Smart Mixing"]
    M11 --> R2["🚀 v0.2.0-alpha"]
    R2 --> M12["M12 · Settings & Preferences"]
    M12 --> M13["M13 · Vulkan renderer"]
    M13 --> M14["M14 · Loop & markers"]
    M14 --> M15["M15 · Performance"]
    M15 --> M16["M16 · FLP import 2"]
    M16 --> M17["M17 · Multi-source recording"]
    M17 --> M18["M18 · ALSA backend"]
    M18 --> M19["M19 · Native Wayland"]
    M19 --> M20["M20 · Release readiness"]
    M20 --> R3["🚀 v0.3.0"]
```

| Milestone | Pre-release tag | Status |
|-----------|-----------------|--------|
| M0 — Repository foundations & documentation | — | 🟢 done |
| M1 — CMake scaffolding, GPU app shell, detachable windows | `v0.1.0-alpha.1` | ✅ done (second-monitor check partial) |
| M2 — PipeWire/JACK engine, 1:1 + Aux graph, Baccan Basic Synth | `v0.1.0-alpha.2` | 🟢 done |
| M3 — ProjectModel, CommandBus, Timeline, Piano Roll → **First Playable** | `v0.1.0-alpha.3` | 🟢 done (**First Playable** reached) |
| M4 — CLAP & VST3 plugin hosting, yabridge, X11 GUI | `v0.1.0-alpha.4` | 🟢 done |
| M5 — MCP server & Extension SDK | `v0.1.0-alpha.5` | 🟢 done |
| **v0.1.0-alpha release** | `v0.1.0-alpha` | 🟢 released |
| M5.5 — First-Party Multi-Wave Synth, FX Suite & AI/CLI Plugin Control | `v0.1.5-alpha` | 🟢 done |
| M6 — Automation Lanes (Timeline, RT Evaluation, MCP/CLI) | `v0.2.0-alpha.1` | 🟢 done |
| M7 — Integrated Browser Panel (Samples, Presets, Plugins + Audio Preview) | `v0.2.0-alpha.2` | 🟢 done |
| M8 — Live Audio Recording (PipeWire/JACK Inputs + Arm/Rec) | `v0.2.0-alpha.3` | 🟢 done |
| M9 — `baccan-drums` First-Party Drum Machine & Sampler (`@Baccan-Audio`) | `v0.2.0-alpha.4` | 🟢 done |
| M10 — Real Out-of-Process Plugin Sandboxing & Multi-core Stage 1 | `v0.2.0-alpha.5` | 🟢 done |
| M11 — AI Layer 2 (`AiDspWorkerPool`: LUFS/FFT Smart Mix, Audio-to-MIDI, Stems) | `v0.2.0-alpha.6` | 🟢 done |
| **v0.2.0-alpha release** | `v0.2.0-alpha` | 🟢 released |
| M12 — Settings & Preferences (Audio, MIDI, Plugins + Wine/yabridge, MCP + HTTP, UI, Library) | `v0.3.0-alpha.1` | 🟢 done |
| M13 — Vulkan renderer (OpenGL fallback) | `v0.3.0-alpha.2` | 🟢 done |
| M14 — Loop region & timeline markers | `v0.3.0-alpha.3` | 🟢 done |
| M15 — Performance: async plugin loading & UI/RT optimizations | `v0.3.0-alpha.4` | 🟢 done |
| M16 — FL Studio import, part 2 | `v0.3.0-alpha.5` | 🟢 done |
| M17 — Multi-source recording (microphones, per-track inputs) | `v0.3.0-alpha.6` | 🟢 done |
| M18 — Direct ALSA backend | `v0.3.0-alpha.7` | 🟢 done |
| M19 — Native Wayland | `v0.3.0-alpha.8` | 🟢 done |
| M20 — Release readiness: project workflow, packaging, user docs | `v0.3.0` | 🟢 done (CI unverified) |
| M21 — Containers & codecs: `.baccan` archive with embedded audio, wide audio input, more export formats | `v0.4.0-alpha.1` | 🟢 done |
| M22 — Everyday editing: clip split/copy/trim/fades, tracks, quantize, MIDI input & recording, user presets | `v0.4.0-alpha.2` | 🟢 done |
| M23 — Expressive editing: glide (slide) notes, "Reset" and "Type value" on every control, merge clips | `v0.4.0-alpha.4` | 🟡 current (implemented, release checks pending) |

> **Golden rule:** do not move to the next milestone until every *Acceptance* box of the current one is ticked (clean build + green tests).

## 🎵 First Playable — the first real goal

After **M3** Baccan Studio must be usable to write a short song with **no external plugins**:

1. Create an Instrument Track loaded with the built-in **Baccan Basic Synth**.
2. Draw a melody and a few chords in the Piano Roll.
3. Add an Aux Track with the built-in reverb/delay and dial in a Send.
4. Play it back through PipeWire, tweak synth parameters, mixer faders and pan.
5. Save the project, reopen it, and export the song to a WAV file.

Everything after that (third-party plugins, MCP, extensions) builds on a DAW that already makes music.

---

## M0 — Repository foundations & documentation

- [x] Private GitHub repository `daino-selvatico/baccan-studio`
- [x] README with vision and *Baccàn* etymology
- [x] Roadmap, changelog, contributing guide, AGENTS.md
- [x] Initial technical docs in `docs/`
- [x] License: **GPL-3.0** (see [DECISIONS.md](docs/DECISIONS.md#d-001))
- [x] `.gitignore`, `.editorconfig`
- [x] Canonical `SPEC.md` in English (structured from `docs/reference/spec-v0.1-originale.txt`)
- [x] GitHub milestones and issues mirroring this roadmap
- [x] CI workflow skeleton (GitHub Actions)
- [x] `.clang-format`, `.clang-tidy`, `CMakePresets.json`
- [x] Choose the test framework: Catch2 v3 ([D-003](docs/DECISIONS.md#d-003))
- [x] Choose the M1 rendering backend: OpenGL first ([D-002](docs/DECISIONS.md#d-002))

---

## M1 — CMake scaffolding, GPU app shell & detachable windows

**Goal:** a GPU-accelerated window with docking and panels that detach as independent OS windows.

- [x] `CMakeLists.txt` with `baccan-studio` target, C++20, Ninja, `-Wall -Wextra -Werror` on project targets only
- [x] Dependencies via FetchContent: SDL3, Dear ImGui (*docking branch*), nlohmann/json, test framework
- [x] Rendering backend: OpenGL 4.6 core with 3.3 fallback ([D-002](docs/DECISIONS.md#d-002))
- [x] `AppShell`: SDL3 + ImGui loop with `DockingEnable` + `ViewportsEnable`
- [x] Optional X11 backend forcing under Wayland (`SDL_HINT_VIDEO_DRIVER="x11"`), configurable
- [x] Custom dark high-contrast theme (`theme.cpp`), crisp fonts
- [x] Base layout: central dockspace + **Transport Bar**, **Timeline View**, **Mixer View** panels
- [x] "Detached (Independent Window)" toggle per panel, persisting state and geometry
- [x] Layout persistence across sessions
- [~] CI builds the project and runs tests (workflow ready; runs blocked by exhausted Actions minutes)

### Acceptance — M1

- [x] `baccan-studio` builds with zero warnings (GCC 15, Clang 21)
- [x] Runs at ≥ 60 FPS with GPU acceleration (OpenGL 4.6: ~2600 FPS uncapped single window, ~227 FPS with a detached window; VSync-capped on a live display)
- [x] The Mixer can be dragged out of the main window onto a second monitor — **partially tested**: detaches as an independent top-level X11 window, geometry persisted and restored; the actual second-monitor drag is untested (no second display available) and tracked for re-check

---

## M2 — PipeWire/JACK audio engine, 1:1 + Aux graph & Baccan Basic Synth

**Goal:** real sound out, Source → Aux → Master routing, zero allocations on the RT thread.

- [x] Lock-free `SpscQueue<T>` + concurrency unit tests
- [x] `AudioEngine` on libjack (verified on PipeWire via `pipewire-jack`)
- [x] Fixed-size `EngineCommand`, UI → Audio queue
- [x] Audio → UI telemetry (meters, playhead, xruns) via atomics / SPSC ring buffers
- [x] *Graveyard* queue + maintenance thread for off-RT node destruction
- [x] 3-stage `AudioGraph`: Source Tracks → Aux Tracks (Pre/Post-Fader Sends) → Master, cycle rejection
- [x] Immutable pre-allocated execution plan swapped atomically
- [x] Atomic `Transport` (play/stop, BPM, position in samples/beats)
- [x] Internal instrument/effect interface (`builtin.*` plugins), shaped like the CLAP model so M4 slots in cleanly
- [x] **Baccan Basic Synth** (`builtin.basic_synth`) — see [SPEC §7](SPEC.md#7-built-in-devices)
- [x] Built-in **Delay** and **Reverb** (`builtin.delay`, `builtin.reverb`) for Aux testing
- [x] Generic parameter panel for built-in devices (knobs/sliders)
- [x] `ChannelStrip`: gain, pan, mute/solo, atomic Peak/RMS
- [x] MixerView synced 1:1, visual distinction Source / Aux / Master, smooth GPU meters
- [x] Computer-keyboard / MIDI-input live playing of the selected instrument track

### Acceptance — M2

- [x] Instrument Track (Basic Synth) + Aux Track with reverb in parallel → audible via PipeWire
- [x] 0 allocations on the RT thread (verified via global `operator new`/`delete` RT guard + automated tests)
- [x] The Send knob correctly scales the signal into the Aux bus

---

## M3 — Timeline, MIDI/Audio clips & detachable Piano Roll → First Playable

**Goal:** actually compose: tracks, clips, notes, undo/redo, save/load, export.

- [x] `ProjectModel` (Audio/Instrument/Aux tracks, sends, master, clips)
- [x] `CommandBus` with Undo/Redo
- [x] Save / load `.baccan.json` projects (with `format_version`)
- [x] TimelineView: track creation (appears instantly in the Mixer)
- [x] Time grid, GPU zoom, snap
- [x] MIDI clip editing (create, move, resize, delete)
- [x] Audio clips from WAV files preloaded in RAM
- [x] PianoRollView: opens on MIDI clip double-click
- [x] PianoRollView detachable to a separate window
- [x] Insert, delete, resize notes; edit velocity; real-time playback
- [x] Loop region on the Timeline
- [x] Offline render / **export to WAV** ([D-008](docs/DECISIONS.md#d-008))

### Acceptance — M3 / First Playable

- [x] Every editing action is undoable/redoable
- [x] Save → reload round-trip produces an identical project (automated test)
- [x] Notes edited in the Piano Roll are heard during playback
- [x] The **First Playable** scenario above is completed end-to-end and the exported WAV is committed as a demo in `assets/demo/`

---

## M4 — CLAP & VST3 plugin hosting + Windows plugins (yabridge / X11 GUI)

**Goal:** load real plugins, including Kontakt and Nexus via yabridge, with embedded GUIs.

- [x] `PluginScanner` as a **separate process** (crash-safe), standard Linux paths + yabridge `.so`
- [x] Scan result cache
- [x] Plugin browser / picker for Instrument and Insert slots
- [x] `ClapHost`: Instrument slot and FX Insert slots (Source, Aux, Master)
- [x] `Vst3Host` (after CLAP)
- [x] `PluginWindow`: dedicated OS window, X11 Window ID handoff (`clap_gui->set_parent`, `IPlugView::attached`)
- [x] POSIX timers/FDs integration (`clap_host_posix_fd_support`, `IRunLoop`) in the UI loop
- [x] Plugin state save/restore in the project
- [x] IPC skeleton `shm_open` + Unix socket for `baccan-plugin-worker`

### Acceptance — M4

- [x] A native CLAP plugin (e.g. Surge XT) plays and shows its GUI
- [x] A native VST3 plugin plays and shows its GUI
- [x] A Windows plugin via yabridge loads with a working GUI
- [x] A plugin crashing during scan does not take down the DAW

---

## M5 — MCP server (AI Layer 1) & Extension SDK

**Goal:** the DAW can be driven by AI agents and extended by third parties.

- [x] JSON-RPC 2.0 `McpServer` on a dedicated thread (Unix socket / local SSE / stdio)
- [x] Resources: `baccan://project/summary`, `baccan://tracks/{id}`, `baccan://plugins/{id}/parameters`, `baccan://mixer/routing`
- [x] Tools: `transport_set_state`, `track_create`, `clip_create_midi`, `plugin_load`, `plugin_set_param`, `mixer_set_strip`, `send_set_routing`
- [x] Every Tool routes through the `CommandBus` (free undo/redo)
- [x] `include/baccan_sdk/baccan_extension_api.h` (C ABI, `BACCAN_EXT_API_VERSION 1`)
- [x] `ExtensionManager`: loads `.so` from `~/.config/baccan-studio/extensions/`
- [x] Example extension `hello_baccan_ext.so` with a custom panel
- [x] `tools/test_mcp_client.py` script

### Acceptance — M5

- [x] The Python script creates an Instrument Track, a reverb Aux Track, sets the Send, writes a chord progression and starts playback
- [x] Every AI action can be undone
- [x] `hello_baccan_ext.so` shows up as a panel in the DAW

---

## 🚀 v0.1.0-alpha release

- [x] All M1–M5 acceptance boxes ticked
- [x] CHANGELOG complete
- [x] Build instructions tested on a clean install
- [x] Known issues documented
- [x] Tag `v0.1.0-alpha` + GitHub Release
- [ ] Decide whether to make the repository public (it stays private until there is minimally working software)

---

## M5.5 — First-Party Multi-Wave Synth, FX Suite & Mandatory AI/MCP + CLI Control (`v0.1.5-alpha`)

**Goal:** upgrade the built-in synthesizer into a production-ready dual-oscillator multi-wave unison polysynth (`baccan-synth`), add a first-party audio effect suite (`baccan-fx`), compile them both into the DAW and as standalone CLAP 1.2.2 bundles, and guarantee 100 % AI/MCP and CLI inspectability and control across all first-party plugins.

- [x] `plugins/baccan-synth` (`baccan.synth` / `baccan-synth.clap`): 27-parameter 16-voice Dual-Oscillator Multi-Wave Polysynth with Pulse-Width Modulation, 1–7 voice stereo Unison / SuperSaw stack, `-1 oct` Sub Oscillator, White Noise, Multi-Mode Stereo Cytomic SVF Filter (LP/HP/BP/Notch) with pre-filter Drive, LFO (Cutoff + Vibrato/PWM), Portamento Glide, and 8 factory presets
- [x] `plugins/baccan-fx` (`baccan-fx.clap`): 5 first-party effects with factory presets:
  - **Baccan Reverb Pro** (`baccan.reverb`, 7 parameters: Room Size, Damping, Stereo Width, Mix, Pre-Delay, Low-Cut, High-Cut; 5 presets)
  - **Baccan Delay Pro** (`baccan.delay`, 7 parameters: Time, Feedback, High-Cut, Mix, Low-Cut, Ping-Pong, Tape Modulation; 5 presets)
  - **Baccan Stereo Chorus** (`baccan.chorus`, 6 parameters: Rate, Depth, Base Delay, Feedback, Stereo Width, Mix; 4 presets)
  - **Baccan 3-Band EQ & Drive** (`baccan.eq3`, 7 parameters: Low Shelf, Mid Freq, Mid Q, Mid Gain, High Shelf, Soft-Clip Drive, Output Trim; 4 presets)
  - **Baccan Bus Compressor & Limiter** (`baccan.compressor`, 7 parameters: Threshold, Ratio, Attack, Release, Knee, Makeup Gain, Parallel Mix; 4 presets)
- [x] Mandatory First-Party AI / MCP & CLI Control Standard ([AGENTS.md Invariant #7](AGENTS.md)):
  - `baccan://plugins/catalog` MCP resource exposing full parameter schemas (`id`, `name`, `slug`, `group`, `unit`, `default_normalized`, `default_display`) and factory presets for all plugins
  - `plugin_set_param` enhanced with `param_name` / snake_case `slug` resolution and `track_id` + `slot_role`/`slot_index` targeting
  - `plugin_set_params_batch` and `plugin_load_preset` MCP tools routed through `CommandBus::set_device_params_batch` (atomic single-step Undo/Redo)
  - `tools/baccan_ctl.py` CLI controller (`catalog`, `status`, `params`, `load-plugin`, `set-param`, `set-batch`, `load-preset`, `undo`, `redo`)
  - Factory Preset combo selector and grouped parameter section headers in `DevicePanel`

---

## M6 — Automation Lanes (`v0.2.0-alpha.1`)

**Goal:** sample-accurate, real-time-safe automation curves on the Timeline for track strip parameters (Volume, Pan) and any plugin parameter, persisted in `.baccan.json` and 100 % controllable via MCP and CLI.

- [x] `AutomationPoint` & `AutomationLane` data structures in `ProjectModel` + `.baccan.json` lossless persistence
- [x] `CommandBus` undoable automation mutations (`create_automation_lane`, `remove_automation_lane`, `set_automation_lane_enabled`, `add_automation_point`, `move_automation_point`, `delete_automation_point`, `set_automation_lane_points`)
- [x] Real-time, zero-allocation automation curve evaluation in `AudioGraph` / `GraphPlan` (linear interpolation per block with parameter smoothing)
- [x] Interactive Automation Lanes on `TimelineView`: expand/collapse lane toggle (`A`) per track, target selector (Volume, Pan, Instrument/FX params), click to add point, drag to move, right-click to delete
- [x] MCP Tools & CLI (`automation_set_lane`, `automation_clear_lane` + `baccan://tracks/{id}` automation exposure + `tools/baccan_ctl.py`)

### Acceptance — M6

- [x] Automation curves modulate Track Volume, Pan, and Synth/FX parameters audibly during playback with 0 RT allocations
- [x] Every automation edit is undoable/redoable via `CommandBus` and round-trips losslessly through `.baccan.json`
- [x] AI/MCP and CLI can create, inspect, and clear automation lanes

---

## M7 — Integrated Browser Panel (`v0.2.0-alpha.2`)

**Goal:** dockable/detachable side browser for WAV samples (with one-click real-time audition preview), first-party/scanned plugins, and factory presets with drag & drop onto the Timeline or Device Rack.

- [x] `BrowserPanel` (`src/ui/panels/browser_panel.*`): Samples, Plugins, and Presets tabs with instant text search
- [x] Lock-free real-time sample audition engine (`AudioEngine` preview voice, 0 RT allocations)
- [x] Drag & drop WAV files onto Audio tracks (creates `AudioClip` at drop beat) and plugins/presets onto tracks or `DevicePanel`

### Acceptance — M7

- [x] Clicking a WAV in the Browser auditions it cleanly via PipeWire with 0 RT allocations
- [x] Dragging a WAV onto the Timeline creates an undoable Audio Clip; dragging a plugin/preset loads it via `CommandBus`

---

## M8 — Live Audio Recording (`v0.2.0-alpha.3`)

**Goal:** record live stereo/mono audio from PipeWire/JACK hardware inputs onto armed Audio tracks without blocking the RT audio thread.

- [x] Stereo JACK input ports (`in_L`, `in_R`) in `AudioEngine` + lock-free SPSC capture ring buffer
- [x] Background capture writer thread assembling recorded audio into `AudioClipBuffer` & WAV file
- [x] Track **Arm (`R`)** toggle on Timeline/Mixer, global **Rec** button in Transport Bar, live waveform recording preview, undoable clip commit on stop

### Acceptance — M8

- [x] Recording from JACK/PipeWire input (or loopback test signal) captures audio with 0 RT allocations and creates a playable, persisted WAV clip on the armed track

---

## M9 — `baccan-drums` First-Party Drum Machine & Sampler (`v0.2.0-alpha.4`)

**Goal:** 16-pad first-party Drum Machine & WAV Sampler (`Baccan-Audio/baccan-drums` submodule + `baccan-drums.clap`) with built-in analog drum synthesis (Kick, Snare, Closed/Open Hat, Clap, Toms, Rim, Perc) + per-pad WAV sample loading, pitch, decay, pan, level, and 100 % MCP/CLI control (AGENTS.md Invariant #7).

- [x] `plugins/baccan-drums` submodule repository under `Baccan-Audio/baccan-drums` + standalone `baccan-drums.clap`
- [x] 16-pad polyphonic drum engine (GM MIDI notes 36–51) with built-in drum synthesis & optional WAV sample slot per pad + factory kits/presets
- [x] Full `baccan://plugins/catalog` + MCP & `baccan_ctl.py` control over all pad parameters and kits

### Acceptance — M9

- [x] `baccan.drums` synthesizes all 16 drum pads with 0 RT allocations, ships with ≥ 4 factory kits, and passes full MCP/CLI parameter & preset tests

---

## M10 — Out-of-Process Plugin Sandboxing & Multi-core Stage 1 (`v0.2.0-alpha.5`)

**Goal:** real crash-isolated out-of-process execution for CLAP/VST3/yabridge plugins via `baccan-plugin-worker` + lock-free multi-core Stage 1 audio graph execution.

- [x] `SandboxedPluginHost` (`AudioDevice` wrapper) driving `baccan-plugin-worker` over `shm_open` + atomic/futex wakeup with automatic dry bypass and crash recovery
- [x] Lock-free `RtThreadPool` executing Stage 1 Source Tracks in parallel with 0 RT allocations

### Acceptance — M10

- [x] A plugin crashing during `process()` inside the worker is auto-bypassed without crashing or stalling `baccan-studio`
- [x] Multi-core Stage 1 renders identically to single-threaded Stage 1 with 0 RT allocations

---

## M11 — AI Layer 2 & Smart Mixing (`v0.2.0-alpha.6`)

**Goal:** `AiDspWorkerPool` for asynchronous audio analysis and music intelligence, plus LUFS/spectral telemetry exposed to AI agents via MCP for autonomous smart mixing.

- [x] Real-time loudness (LUFS / True Peak) & 3-band spectral energy analyzer per strip exposed via `baccan://mixer/analysis`
- [x] `AiDspWorkerPool` asynchronous background job queue with progress reporting
- [x] Built-in DSP **Audio-to-MIDI** (pitch/onset detection) and **Stem Separation** (harmonic/percussive + mid/side/band separation + ONNX hook) callable from UI, MCP (`ai_audio_to_midi`, `ai_separate_stems`, `ai_auto_mix`), and CLI

### Acceptance — M11

- [x] AI agents can read `baccan://mixer/analysis` and autonomously balance a multi-track mix using `baccan.eq3`, `baccan.compressor`, and channel strips via `CommandBus`
- [x] `ai_audio_to_midi` transcribes a pitched audio clip into a MIDI clip on an Instrument track (undoable)

---

## M12 — Settings & Preferences (`v0.3.0-alpha.1`)

**Goal:** one **Settings** window (Edit → Settings…, `Ctrl+,`) to manage every per-user preference, persisted in `settings.json` and controllable via MCP and CLI.

- [x] **Audio:** backend status (JACK/PipeWire or simulated), requested buffer size and sample rate (`jack_set_buffer_size`, `PIPEWIRE_LATENCY` / `PIPEWIRE_RATE`), output/input port selection (auto = physical ports), xrun counter & CPU load, *Apply & restart engine*
- [x] **MIDI:** list of MIDI input ports with per-device enable (or "connect all"), persisted and re-applied on start/hot-plug restart
- [x] **Plugins:** extra CLAP/VST3 search paths, out-of-process scan toggle, background rescan with progress, cache info and crashed/failed list
- [x] **Plugins / Wine:** automatic detection of Windows plugins installed in Wine prefixes (`~/.wine`, `$WINEPREFIX`, `~/.local/share/wineprefixes/*`, Bottles, Lutris), status of the yabridge bridge (`yabridgectl` config) and one-click *Add to yabridge & sync*; bridged output folders are scanned automatically
- [x] **MCP / AI:** enable/disable the server (SPEC AI-4), custom socket path, **local HTTP transport** on `127.0.0.1` (Streamable HTTP `POST /mcp` + legacy SSE `GET /sse`, SPEC AI-2), live status
- [x] **Interface & video:** video driver (X11/auto/Wayland), VSync, UI scale, reset layout; renderer selector placeholder for M13
- [x] **Library:** Browser folders and FLP sample folders
- [x] MCP resource `baccan://settings` + tool `settings_set`; CLI `baccan_ctl.py settings [get|set]`

### Acceptance — M12

- [x] Every setting survives restart (round-trip tested) and invalid values fall back to defaults
- [x] Changing buffer size / MIDI inputs / MCP transports takes effect without restarting the app
- [x] Wine plugin detection unit-tested against a synthetic prefix; yabridge config parsed
- [x] HTTP transport answers `initialize` / `tools/list` on loopback only; disabled by default
- [x] Clean build + green tests; docs updated (`docs/SETTINGS.md`, AI_LAYER, PLUGIN_HOSTING)

---

## M13 — Vulkan renderer (`v0.3.0-alpha.2`)

**Goal:** Vulkan rendering backend with OpenGL fallback (SPEC ST-6, [D-010](docs/DECISIONS.md#d-010)), selectable in Settings.

- [x] `ui::Renderer` abstraction behind `AppShell` (OpenGL and Vulkan implementations)
- [x] Vulkan instance/device/swapchain via SDL3, ImGui Vulkan backend with multi-viewport (detached panels)
- [x] Device selection (integrated GPU first, user choice in Settings → Interface), VSync via present mode, swapchain rebuild on resize / VSync change
- [x] Automatic fallback to OpenGL when Vulkan is unavailable; `renderer` setting, `--renderer=`, `$BACCAN_RENDERER`
- [x] Swapchain readback so `--screenshot` works with Vulkan
- [x] Plugin window embedding unaffected (X11)

### Acceptance — M13

- [x] Vulkan renders the full UI (screenshot identical in layout to OpenGL), detached panels work, 0 Khronos validation errors
- [x] Missing Vulkan driver falls back to OpenGL without user action
- [x] Clean build + green tests; docs updated (D-010, UI_WINDOWING, DEVELOPMENT, SETTINGS)

---

## v0.3.0 — first publishable release (M14–M20)

**Goal:** a DAW a musician can download, install and use end-to-end: create/open/save projects
through normal dialogs, record from microphones and instruments, edit with loops and markers,
use Linux and Windows (yabridge) plugins, import FL Studio projects, export audio.
Progress log for hand-off between sessions: [docs/PROGRESS.md](docs/PROGRESS.md).

## M14 — Loop region & timeline markers (`v0.3.0-alpha.3`)

- [x] Loop region editable on the Timeline ruler: drag to create, drag edges / body to move, Ctrl+L toggle, "Loop selection" (selected clips) and "Loop to end of song"
- [x] Section markers (name, colour, position) in `ProjectModel`, persisted in `.baccan.json`, undoable via `CommandBus`
- [x] Marker lane on the ruler: add (Ctrl+M / double-click), rename, recolour, move, delete; jump to previous/next marker (Ctrl+←/→), click to seek
- [x] Engine honours loop changes live; transport bar shows loop on/off
- [x] MCP: `transport_set_loop`, `marker_add|update|delete`, markers in `baccan://project/summary`; CLI `baccan_ctl.py loop|markers`
- [x] FLP import: playlist time markers → Baccan markers (when present)

### Acceptance — M14

- [x] Unit tests for marker/loop commands, undo/redo, persistence round-trip; clean build + green tests; docs updated

## M15 — Performance (`v0.3.0-alpha.4`)

- [x] Asynchronous plugin instantiation (VST3 / yabridge: Wine start no longer freezes the UI); slot shows "Loading..." — CLAP stays synchronous (spec)
- [x] Profile the UI frame (imported FLP projects up to ~300 clips / ~4200 notes: ~0.4 ms CPU per frame, no hotspot) and remove per-frame plugin calls on the UI thread (has_gui / parameter strings, M12 fixes)
- [x] Idle frame-rate cap ("Power saving when idle": 60/30/10 fps), woken immediately by input and MCP requests
- [x] Engine telemetry (CPU, xruns, UI fps) visible in the transport bar (already present)

### Acceptance — M15

- [x] Loading Nexus (yabridge): `plugin_load` 1230 ms → 4 ms, worst UI round-trip during load 4 ms, 0 xruns
- [x] Idle CPU −56 % with power saving; tests for async loading (install, superseded result, sync default)

## M16 — FL Studio import, part 2 (`v0.3.0-alpha.5`)

- [x] Automation clips → Automation Lanes (channel / insert volume and pan; master, tempo and plugin parameters reported)
- [x] MP3 / OGG / FLAC sample decoding (dr_mp3, dr_flac, stb_vorbis — no new system deps), also for projects, Browser, Timeline and MCP
- [x] Audio clips stretched to the project tempo as in FL (`playback_rate`, WSOLA time-stretch or varispeed); Sampler notes transposed
- [x] Playlist track names / disabled tracks (pattern colours: not applicable, clips use track colours)

### Acceptance — M16

- [x] Unit tests (automation lanes, decoders, WSOLA pitch/duration, FL rate inference, playlist tracks); 41-file FLP corpus imports cleanly

## M17 — Multi-source recording (`v0.3.0-alpha.6`)

- [x] Multiple capture ports: 8 mono engine inputs `in_1..in_8`, mapped to any capture port in Settings → Audio
- [x] Per-track input selection (mono / stereo pair) on Audio tracks; input monitoring through the track
- [x] Record several armed tracks simultaneously, each from its own source; punch in/out with the loop region; count-in (engine-level, works from bar 1)
- [x] Input level meters per armed track; recordings saved as WAV next to the project (`<project> Recordings/`)
- [x] MCP/CLI: `track_arm`, `track_set_input`, `transport_record` / `baccan_ctl.py arm|input|record`

### Acceptance — M17

- [x] Tests: simultaneous multi-input capture (0 RT allocations), count-in, monitoring, session commit with punch; verified with a real microphone through PipeWire

## M18 — Direct ALSA backend (`v0.3.0-alpha.7`)

- [x] ALSA PCM playback/capture (`src/audio/alsa_backend.*`, float/S32/S16, linked playback/capture) + ALSA sequencer MIDI input when no JACK/PipeWire server is available (or selected explicitly)
- [x] Backend selection in Settings → Audio (`auto` / `jack` / `alsa`), playback/capture device lists, rate, period size and period count; persisted in `settings.json`

### Acceptance — M18

- [x] Direct ALSA backend runs callbacks on `default` with 0 RT allocations; device enumeration and settings round-trip tested; clean build + green tests

## M19 — Native Wayland (`v0.3.0-alpha.8`)

- [x] Run on native Wayland (`video_driver = wayland`, Vulkan + OpenGL verified); detached panels float inside the main window (ImGui SDL3 has no viewports on Wayland); plugin editors keep working through XWayland windows (verified with reFX Nexus via yabridge: open, click, close)
- [x] Document limitations ([docs/UI_WINDOWING.md](docs/UI_WINDOWING.md)); X11/XWayland stays the default
- [x] Plugin editors: `open_window_for_device` no longer falls back to `SDL_GetWindowID()` as an X11 parent under a Wayland video driver — plugin windows need a defined XWayland path (or refuse to open). Windows plugins (yabridge/Wine) embed X11 windows and cannot run natively on Wayland — see D-011

## M20 — Release readiness (`v0.3.0`)

- [x] Project workflow: New (empty template / demo), Open… / Save / Save As… dialogs, recent projects, unsaved-changes prompt, autosave & crash recovery, Export WAV… dialog (range, sample rate, bit depth) — `ProjectWorkflow` (`src/ui/project_workflow.*`), `core/project_session.*`; verified in the real app (modified flag, autosave → `kill -9` → recovery prompt → Recover, Cancel / Don't save on quit, Save, Open Recent, Export dialog). The native file dialogs (SDL3 portal) were not driven automatically
- [x] Window title with project name and modified flag; Help menu: user guide (F1), shortcuts, about
- [x] Packaging: AppImage (built and smoke-tested: starts, renders, bundles the worker), `.desktop` file, icon, MIME type for `.baccan.json`, AppStream metadata, `cmake --install` rules — see [docs/PACKAGING.md](docs/PACKAGING.md)
- [-] Flatpak: experimental manifest written but never built (no `flatpak-builder` on the dev machine; Flathub needs vendored dependencies). Moved to the backlog
- [x] Optional installer step **Windows plugin support (yabridge)** (`packaging/yabridge/install_yabridge.sh`, tested end to end against a temporary target; Settings → Plugins shows the command): build a pinned yabridge commit from source (needed with Wine ≥ 9.22 under XWayland until a release after 5.1.1 ships; see D-011 and [docs/PLUGIN_HOSTING.md](docs/PLUGIN_HOSTING.md#wine-10--yabridge-511-mouse-offset-xwayland)), with backup/restore, dependency check (`meson`, `wine64-tools`, `libwine-dev`), no implicit `sudo`
- [x] User documentation (getting started, recording, plugins/yabridge, FLP import, MCP/AI) — [docs/USER_GUIDE.md](docs/USER_GUIDE.md)
- [~] CI builds + tests (issue #12): the workflow exists (plus packaging lint and a tag-triggered AppImage release workflow) but its runs are blocked by exhausted Actions minutes, so it is unverified. Release notes: CHANGELOG. **Tag `v0.3.0` created** on the `release/0.3.0` branch (final version string, from commit 847bc5b)

---

## M21 — Containers & codecs (`v0.4.0-alpha.1`)

Why: projects must be self-contained (everything in one file, unlike FL Studio's default), and audio
input must cover the formats people actually have. See D-014 in [docs/DECISIONS.md](docs/DECISIONS.md).

### Codecs

- [x] FFmpeg linked as a normal dependency (`libavformat` / `libavcodec` / `libswresample`, CMake option `BACCAN_WITH_FFMPEG`, ON by default; code builds on FFmpeg 6.1 and 8.x using only the `ch_layout` API)
- [x] Decoding: built-in decoders (WAV, MP3, FLAC, Ogg) first, FFmpeg for everything else (AAC/M4A, ALAC, Opus, WMA, AIFF, WavPack, APE, AC-3, audio tracks of MP4/MKV/WebM, …) and as fallback when a built-in decoder fails; format chosen by probing the file, extension list only for the Browser and `is_supported_audio_file`
- [x] Export: WAV (16/24/32f) plus FLAC, Ogg Vorbis, Opus, MP3 and AAC when the linked FFmpeg has the encoder (greyed out otherwise; sample-rate limits handled)
- [x] Recording takes, Browser, FLP sample resolution and MCP/CLI use the same codec layer

### Container

- [x] `.baccan` = ZIP archive: `project.json` (the existing format) plus the audio of every clip (original bytes, stored uncompressed when already compressed, zip64-safe); this is the default of Save / Save As
- [x] The loader detects the format by magic bytes (`PK\x03\x04` archive, `{` text): text `.baccan` and legacy `.baccan.json` files keep loading; atomic writes
- [x] Recordings of a container project go to a per-project working directory and are embedded at save time (never stored twice); recovery after a crash can see them
- [x] Opening extracts to a content-addressed cache (`~/.cache/baccan-studio/assets/`) with garbage collection; autosave stays light (references cache/working files, never zips the audio)
- [x] Round-trip test: recorded WAV, MP3 and a RAM-only clip survive Save → delete the originals → Open
- [x] Docs: PROJECT_FORMAT, USER_GUIDE, PACKAGING (FFmpeg bundled in the AppImage, CI packages); third-party sample libraries (Kontakt, …) cannot be embedded

### Acceptance — M21

- [x] Clean build on release/debug/asan and with `-DBACCAN_WITH_FFMPEG=OFF`, green tests (110 / 109 without FFmpeg), docs updated, CHANGELOG entry

## M22 — Everyday editing (`v0.4.0-alpha.2`)

Every new `CommandBus` command gets an MCP tool and a `baccan_ctl.py` command (AI-control pillar, and the deterministic test path).

- [x] Clips: split, copy / cut / paste, duplicate, rename, left-edge trim (updates `source_offset_beats` with `playback_rate`), audio clip gain and fade in/out (applied identically in live playback and offline export; new fields default so old projects load unchanged); splitting a MIDI clip truncates notes crossing the cut
- [x] Tracks: reorder, duplicate, colour; remove the demo "+ Audio Clip" button
- [x] Piano roll: quantize (grid, strength) for the selection
- [x] MIDI input: pitch bend, mod wheel (CC1) and sustain (CC64) through RT-safe engine commands, implemented by the built-in synth, passed to CLAP plugins as MIDI events (VST3 needs `IMidiMapping`: **documented gap**, events are skipped)
- [x] MIDI recording into a clip on armed Instrument tracks (RT timestamps through an SPSC queue; reuses count-in and punch)
- [x] User presets (save / load / delete) for every plugin, built-in and third-party, listed with the factory presets

### Acceptance — M22

- [x] Unit tests per command (undo/redo, persistence, MCP), clean build on all presets, docs updated

## M23 — Expressive editing (`v0.4.0-alpha.4`)

- [x] **"Reset" and "Type value"** in a right-click menu on knobs, sliders and faders (plugin parameters, mixer fader / pan / sends, BPM, clip gain and fades): *Reset to default* and *Type value…* as separate undo steps. Typed text is interpreted by the plugin itself where it can (VST3 `getParamValueByString`, CLAP `text_to_value`), by an inverse search over the formatter for built-in devices (units, `-inf dB`, pan L/C/R, enum names); round-trip test over every built-in parameter (`core/param_text.*`)
- [x] **Glide (slide) notes:** a note carries a straight pitch curve in semitones (`bend_start` → `bend_end`, ±48) that survives split, left-trim and merge; played as per-note `NoteTuning` events (never a channel-wide bend, so chords stay in tune) by the built-in synth, the `baccan.synth` CLAP wrapper and CLAP plugins that support note-expression TUNING; same code path in playback and export; Piano Roll *Glide* mode (`Ctrl+G`) slants notes by dragging their left/right half, double-click flattens; MCP `midi_set_glide`, `clip_create_midi` glide keys, CLI `glide` — see D-015
- [x] **Merge clips:** `Ctrl+J` / clip menu *Merge selected clips*, **Merge all clips** in the track context menu (right-click the track header). MIDI clips become one clip (a note cut by a split is healed); audio clips that are pieces of the same source (e.g. after a split) are rejoined seamlessly; one undo step; MCP `clip_merge` / `track_merge_clips`, CLI `clip merge|merge-all`
- [ ] Follow-ups: glide for **VST3** instruments (note expressions with note ids; today the glide is ignored there), glide *hold* segment, merging **different** audio sources by bouncing them into one clip
- [x] Full matrix (release, debug, asan, no-FFmpeg: all green) and a fresh-clone build using the local submodule commits; the `baccan-drums` and `baccan-synth` submodule commits must be pushed before `main`

### Acceptance — M23

- [x] Clean build on all presets and from a fresh clone, green tests, docs updated, CHANGELOG entry (tag `v0.4.0-alpha.4` after the pushes)

## M24 — Mixing depth (`v0.4.0-alpha.5`)

Five stages, each its own commit (green release + asan builds, tests, MCP / CLI, docs, PROGRESS). Stage 1 is the prerequisite of stages 2 and 3; see D-016.

- [x] **Stage 1 — Group tracks and output routing.** New `Group` track kind (receives only through *output assignment*; Aux keeps receiving only through sends). `TrackModel::output_track_id` (0 = Master) on Source, Group and Aux strips; groups nest; sends may start at a group; the graph is compiled into topological waves (Sources → Groups by depth → Aux → Master) with sequential, bit-identical accumulation; defined solo / mute semantics; the CommandBus rejects cycles, reroutes children when a group is deleted (one undo step) and keeps routing on duplicate; mixer output selector, track menu, MCP `track_create kind=group` / `track_set_output`, `baccan://mixer/routing`, CLI
- [x] **Stage 2 — Sidechain.** An effect insert can be keyed from another track (`DeviceInstanceModel::sidechain_track_id`); the dependency is a real graph edge (stage-1 waves, cycle check); `ProcessContext` gets optional sidechain buffers; built-in Compressor / Limiter gets a sidechain input; CLAP (extra audio-input port) and VST3 (aux input bus) carry the second input; the sandbox IPC and extensions do not yet (nothing hosts plugins out of process in production, see PLUGIN_HOSTING); VST3 sidechain is untested with a real plugin
- [x] **Stage 3 — Plugin delay compensation.** `AudioDevice::latency_samples()` (VST3 `getLatencySamples`, CLAP latency extension, sandbox forwarding), compile-time delay lines at every summing node so parallel paths stay aligned, plan recompile on latency change
- [x] **Stage 4 — Bounce in place, freeze, export stems.** Render a track (inserts included, pre-fader) into an audio clip as one undoable edit; freeze = bounce + devices bypassed, unfreeze restores; *Export stems* renders every track in one offline pass (post-fader, without master FX) to a folder; live and offline output must match
- [x] **Stage 5 — Loudness and spectrum panels.** Master output copied into a lock-free ring on the RT thread; K-weighted momentary / short-term / integrated LUFS, true peak and an FFT spectrum computed off the RT thread, validated against EBU Tech 3341 signals
- Out of scope: phase invert, trim, pan law, solo-safe, multi-output instruments, group folders in the Timeline. Known limits to document: timeline pre-roll for latent plugins, live input monitoring is not delay compensated.

### Acceptance — M24

- [x] Clean build on all presets (release, debug, asan, no-FFmpeg: 185 / 185 / 185 / 184 tests green) and from a fresh clone (local submodule commits), MCP / CLI for every feature, docs and CHANGELOG updated
- [x] `baccan-fx` and `main` pushed, tag `v0.4.0-alpha.5`; still open: VST3 sidechain / latency untested with a real plugin, CI never run

## M25 — Musical structure (`v0.4.0-alpha.6`)

Five stages, each its own commit (green release + asan builds, tests, MCP / CLI, docs, PROGRESS). Stage 1 changes how beats map to time, so it comes first; see D-017.

- [x] **Stage 1 — Tempo map and time-signature changes.** `core::TempoMap` (tempo points with optional linear ramps, exact beat <-> seconds <-> samples), time-signature changes on bar boundaries, `TransportModel` keeps `bpm` as the tempo at beat 0 so old projects are unchanged; the engine (transport, MIDI / audio scheduling, metronome, recording, offline export) uses the map; a tempo / signature lane in the Timeline ruler; MCP `tempo_set_point` / `tempo_delete_point` / `signature_set`, CLI
- [x] **Stage 2 — MIDI import / export.** Standard MIDI File (SMF 0 / 1) writer and reader (tracks to Instrument tracks and clips, tempo and signature to the map, program / track names), File menu, MCP `midi_import` / `midi_export`
- [x] **Stage 3 — Automation editor and recording.** Pick any parameter (strip, plugin, send, tempo) for a lane from a menu instead of the fixed cycle, curve editing (add, move, delete points), send-level lanes, automation recording (write / touch) from knob moves; curve shapes and latch are follow-ups
- [x] **Stage 4 — CC and pitch-bend lanes** in MIDI clips (model, Piano Roll lanes, playback to every instrument, SMF round trip); aftertouch would need a new event type in every instrument and submodule, and recording controllers into lanes is a follow-up
- [x] **Stage 5 — MIDI learn.** Right-click a knob or fader, move a hardware control, and it is mapped (stored in the project); mapping list and removal; MCP `midi_learn_*`
- Out of scope: swing / groove / humanize, scale tools, warp markers, per-track MIDI input routing. Known limits to document: audio clips pre-stretched at import do not follow later tempo changes.

### Acceptance — M25

- [x] Clean build on all presets (release, debug, asan: 218 / 218, no-FFmpeg 217 / 217) and from a fresh clone (218 / 218), MCP / CLI for every feature, docs and CHANGELOG updated; the demo + split / varispeed audio-clip render is still bit-identical to the one made before the tempo-map change
- [x] `main` pushed, tag `v0.4.0-alpha.6`; no submodule changed in M25

---

## Post-0.2 backlog

- [x] **FL Studio project import** (`.flp`, FL 12 → 26): File → Import, `--import-flp`, MCP `project_import_flp`, CLI `import-flp` — see [docs/FLP_IMPORT.md](docs/FLP_IMPORT.md)
- [x] Own project file type **`.baccan`** (JSON text with a `"format": "baccan-project"` marker; legacy `.baccan.json` still opens, Save migrates through Save As) — D-013
- [ ] AUR package, distro packaging
- [ ] Flatpak (manifest in `packaging/flatpak/`, untested) and Flathub submission

---

## How to update this file

1. Every PR that completes an item ticks it `[x]` **in the same PR** and closes the matching issue.
2. If an item changes scope, edit the text and log the reason in [docs/DECISIONS.md](docs/DECISIONS.md).
3. New items discovered during development: add them to the right milestone (and open an issue) or to the Backlog.
4. Bump the "Last updated" date and the status table at the top.
5. When a milestone closes: pre-release tag + [CHANGELOG](CHANGELOG.md) entry.
