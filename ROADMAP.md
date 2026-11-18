# Roadmap — Baccan Studio v0.1.0-alpha

> **Living document.** Update it in every PR that completes (or changes) an item.
> Each checkbox maps to a GitHub issue in the matching [milestone](https://github.com/daino-selvatico/baccan-studio/milestones).
> Update rules at the bottom of this file and in [CONTRIBUTING.md](CONTRIBUTING.md).

**Last updated:** 2026-11-19 · **Current milestone:** M9 — `baccan-drums` First-Party Drum Machine & Sampler (`v0.2.0-alpha`)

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
| M9 — `baccan-drums` First-Party Drum Machine & Sampler (`@Baccan-Audio`) | `v0.2.0-alpha.4` | 🟡 in progress |
| M10 — Real Out-of-Process Plugin Sandboxing & Multi-core Stage 1 | `v0.2.0-alpha.5` | ⬜ todo |
| M11 — AI Layer 2 (`AiDspWorkerPool`: LUFS/FFT Smart Mix, Audio-to-MIDI, Stems) | `v0.2.0-alpha.6` | ⬜ todo |
| **v0.2.0-alpha release** | `v0.2.0-alpha` | ⬜ todo |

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

- [ ] `plugins/baccan-drums` submodule repository under `Baccan-Audio/baccan-drums` + standalone `baccan-drums.clap`
- [ ] 16-pad polyphonic drum engine (GM MIDI notes 36–51) with built-in drum synthesis & optional WAV sample slot per pad + factory kits/presets
- [ ] Full `baccan://plugins/catalog` + MCP & `baccan_ctl.py` control over all pad parameters and kits

### Acceptance — M9

- [ ] `baccan.drums` synthesizes all 16 drum pads with 0 RT allocations, ships with ≥ 4 factory kits, and passes full MCP/CLI parameter & preset tests

---

## M10 — Out-of-Process Plugin Sandboxing & Multi-core Stage 1 (`v0.2.0-alpha.5`)

**Goal:** real crash-isolated out-of-process execution for CLAP/VST3/yabridge plugins via `baccan-plugin-worker` + lock-free multi-core Stage 1 audio graph execution.

- [ ] `SandboxedPluginHost` (`AudioDevice` wrapper) driving `baccan-plugin-worker` over `shm_open` + atomic/futex wakeup with automatic dry bypass and crash recovery
- [ ] Lock-free `RtThreadPool` executing Stage 1 Source Tracks in parallel with 0 RT allocations

### Acceptance — M10

- [ ] A plugin crashing during `process()` inside the worker is auto-bypassed without crashing or stalling `baccan-studio`
- [ ] Multi-core Stage 1 renders identically to single-threaded Stage 1 with 0 RT allocations

---

## M11 — AI Layer 2 & Smart Mixing (`v0.2.0-alpha.6`)

**Goal:** `AiDspWorkerPool` for asynchronous audio analysis and music intelligence, plus LUFS/spectral telemetry exposed to AI agents via MCP for autonomous smart mixing.

- [ ] Real-time loudness (LUFS / True Peak) & 3-band spectral energy analyzer per strip exposed via `baccan://mixer/analysis`
- [ ] `AiDspWorkerPool` asynchronous background job queue with progress reporting
- [ ] Built-in DSP **Audio-to-MIDI** (pitch/onset detection) and **Stem Separation** (harmonic/percussive + mid/side/band separation + ONNX hook) callable from UI, MCP (`ai_audio_to_midi`, `ai_separate_stems`, `ai_auto_mix`), and CLI

### Acceptance — M11

- [ ] AI agents can read `baccan://mixer/analysis` and autonomously balance a multi-track mix using `baccan.eq3`, `baccan.compressor`, and channel strips via `CommandBus`
- [ ] `ai_audio_to_midi` transcribes a pitched audio clip into a MIDI clip on an Instrument track (undoable)

---

## Post-0.2 backlog

- [ ] Direct **ALSA** backend as hardware fallback
- [ ] Advanced loop points & timeline section markers
- [ ] Vulkan rendering backend ([D-002](docs/DECISIONS.md#d-002))
- [ ] Native Wayland support (no XWayland)
- [ ] Packaging (Flatpak / AppImage / AUR)

---

## How to update this file

1. Every PR that completes an item ticks it `[x]` **in the same PR** and closes the matching issue.
2. If an item changes scope, edit the text and log the reason in [docs/DECISIONS.md](docs/DECISIONS.md).
3. New items discovered during development: add them to the right milestone (and open an issue) or to the Backlog.
4. Bump the "Last updated" date and the status table at the top.
5. When a milestone closes: pre-release tag + [CHANGELOG](CHANGELOG.md) entry.
