# Roadmap — Baccan Studio

> **Living document.** Update it in every PR that completes (or changes) an item.
> Update rules at the bottom of this file and in [CONTRIBUTING.md](CONTRIBUTING.md).

**Last updated:** 2026-12-15 · **Released:** `v0.1.0`, the first public release · **Next:** the open items marked `[ ]`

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
    M5 --> M55["M5.5 · Multi-Wave Synth & FX Suite"]
    M55 --> M6["M6 · Automation Lanes"]
    M6 --> M7["M7 · Browser Panel"]
    M7 --> M8["M8 · Audio Recording"]
    M8 --> M9["M9 · baccan-drums"]
    M9 --> M10["M10 · Sandboxing & Multi-core"]
    M10 --> M11["M11 · AI Layer 2 & Smart Mixing"]
    M11 --> M12["M12 · Settings & Preferences"]
    M12 --> M13["M13 · Vulkan renderer"]
    M13 --> M14["M14 · Loop & markers"]
    M14 --> M15["M15 · Performance"]
    M15 --> M16["M16 · FLP import 2"]
    M16 --> M17["M17 · Multi-source recording"]
    M17 --> M18["M18 · ALSA backend"]
    M18 --> M19["M19 · Native Wayland"]
    M19 --> M20["M20 · Release readiness"]
```

| Milestone | Status |
|-----------|--------|
| M0 — Repository foundations & documentation | 🟢 done |
| M1 — CMake scaffolding, GPU app shell, detachable windows | ✅ done (second-monitor check partial) |
| M2 — PipeWire/JACK engine, 1:1 + Aux graph, Baccan Basic Synth | 🟢 done |
| M3 — ProjectModel, CommandBus, Timeline, Piano Roll → **First Playable** | 🟢 done (**First Playable** reached) |
| M4 — CLAP & VST3 plugin hosting, yabridge, X11 GUI | 🟢 done |
| M5 — MCP server & Extension SDK | 🟢 done |
| M5.5 — First-Party Multi-Wave Synth, FX Suite & AI/CLI Plugin Control | 🟢 done |
| M6 — Automation Lanes (Timeline, RT Evaluation, MCP/CLI) | 🟢 done |
| M7 — Integrated Browser Panel (Samples, Presets, Plugins + Audio Preview) | 🟢 done |
| M8 — Live Audio Recording (PipeWire/JACK Inputs + Arm/Rec) | 🟢 done |
| M9 — `baccan-drums` First-Party Drum Machine & Sampler (`@Baccan-Audio`) | 🟢 done |
| M10 — Real Out-of-Process Plugin Sandboxing & Multi-core Stage 1 | 🟢 done |
| M11 — AI Layer 2 (`AiDspWorkerPool`: LUFS/FFT Smart Mix, Audio-to-MIDI, Stems) | 🟢 done |
| M12 — Settings & Preferences (Audio, MIDI, Plugins + Wine/yabridge, MCP + HTTP, UI, Library) | 🟢 done |
| M13 — Vulkan renderer (OpenGL fallback) | 🟢 done |
| M14 — Loop region & timeline markers | 🟢 done |
| M15 — Performance: async plugin loading & UI/RT optimizations | 🟢 done |
| M16 — FL Studio import, part 2 | 🟢 done |
| M17 — Multi-source recording (microphones, per-track inputs) | 🟢 done |
| M18 — Direct ALSA backend | 🟢 done |
| M19 — Native Wayland | 🟢 done |
| M20 — Release readiness: project workflow, packaging, user docs | 🟢 done (CI unverified) |
| M21 — Containers & codecs: `.baccan` archive with embedded audio, wide audio input, more export formats | 🟢 done |
| M22 — Everyday editing: clip split/copy/trim/fades, tracks, quantize, MIDI input & recording, user presets | 🟢 done |
| M23 — Expressive editing: glide (slide) notes, "Reset" and "Type value" on every control, merge clips | 🟡 current (implemented, release checks pending) |
| M27, M28 — Generative AI inside the app (ACE-Step) | 🔴 removed (2026-11-30, D-027) |
| M30 — Baccan Sampler (one sampling engine, first face) | 🟡 implemented; not tried by hand or heard |
| M31 — Preset player (Baciccia) and sound packs on the same engine | 🟡 implemented; not heard |
| M32 — Sound catalogue, first packs and authoring tools | 🟡 catalogue done; packs and tools planned |
| Third-party instruments: preset library and instrument definitions (D-028) | 🟡 implemented and tested; a Kontakt capture to be confirmed by ear |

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

- [x] GitHub repository
- [x] README with vision and *Baccàn* etymology
- [x] Roadmap, changelog, contributing guide, AGENTS.md
- [x] Initial technical docs in `docs/`
- [x] License: **GPL-3.0** (see [DECISIONS.md](docs/DECISIONS.md#d-001--license-gpl-30))
- [x] `.gitignore`, `.editorconfig`
- [x] Canonical `SPEC.md` in English (structured from `docs/reference/spec-v0.1-originale.txt`)
- [x] CI workflow skeleton (GitHub Actions)
- [x] `.clang-format`, `.clang-tidy`, `CMakePresets.json`
- [x] Choose the test framework: Catch2 v3 ([D-003](docs/DECISIONS.md#d-003--test-framework))
- [x] Choose the M1 rendering backend: OpenGL first ([D-002](docs/DECISIONS.md#d-002--rendering-backend-for-m1))

---

## M1 — CMake scaffolding, GPU app shell & detachable windows

**Goal:** a GPU-accelerated window with docking and panels that detach as independent OS windows.

- [x] `CMakeLists.txt` with `baccan-studio` target, C++20, Ninja, `-Wall -Wextra -Werror` on project targets only
- [x] Dependencies via FetchContent: SDL3, Dear ImGui (*docking branch*), nlohmann/json, test framework
- [x] Rendering backend: OpenGL 4.6 core with 3.3 fallback ([D-002](docs/DECISIONS.md#d-002--rendering-backend-for-m1))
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
- [x] Offline render / **export to WAV** ([D-008](docs/DECISIONS.md#d-008--first-playable-gate-built-in-devices-and-wav-export))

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

## First internal milestone release

- [x] All M1–M5 acceptance boxes ticked
- [x] CHANGELOG complete
- [x] Build instructions tested on a clean install
- [x] Known issues documented

---

## M5.5 — First-Party Multi-Wave Synth, FX Suite & Mandatory AI/MCP + CLI Control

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

## M6 — Automation Lanes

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

## M7 — Integrated Browser Panel

**Goal:** dockable/detachable side browser for WAV samples (with one-click real-time audition preview), first-party/scanned plugins, and factory presets with drag & drop onto the Timeline or Device Rack.

- [x] `BrowserPanel` (`src/ui/panels/browser_panel.*`): Samples, Plugins, and Presets tabs with instant text search
- [x] Lock-free real-time sample audition engine (`AudioEngine` preview voice, 0 RT allocations)
- [x] Drag & drop WAV files onto Audio tracks (creates `AudioClip` at drop beat) and plugins/presets onto tracks or `DevicePanel`

### Acceptance — M7

- [x] Clicking a WAV in the Browser auditions it cleanly via PipeWire with 0 RT allocations
- [x] Dragging a WAV onto the Timeline creates an undoable Audio Clip; dragging a plugin/preset loads it via `CommandBus`

---

## M8 — Live Audio Recording

**Goal:** record live stereo/mono audio from PipeWire/JACK hardware inputs onto armed Audio tracks without blocking the RT audio thread.

- [x] Stereo JACK input ports (`in_L`, `in_R`) in `AudioEngine` + lock-free SPSC capture ring buffer
- [x] Background capture writer thread assembling recorded audio into `AudioClipBuffer` & WAV file
- [x] Track **Arm (`R`)** toggle on Timeline/Mixer, global **Rec** button in Transport Bar, live waveform recording preview, undoable clip commit on stop

### Acceptance — M8

- [x] Recording from JACK/PipeWire input (or loopback test signal) captures audio with 0 RT allocations and creates a playable, persisted WAV clip on the armed track

---

## M9 — `baccan-drums` First-Party Drum Machine & Sampler

**Goal:** 16-pad first-party Drum Machine & WAV Sampler (`Baccan-Audio/baccan-drums` submodule + `baccan-drums.clap`) with built-in analog drum synthesis (Kick, Snare, Closed/Open Hat, Clap, Toms, Rim, Perc) + per-pad WAV sample loading, pitch, decay, pan, level, and 100 % MCP/CLI control (AGENTS.md Invariant #7).

- [x] `plugins/baccan-drums` submodule repository under `Baccan-Audio/baccan-drums` + standalone `baccan-drums.clap`
- [x] 16-pad polyphonic drum engine (GM MIDI notes 36–51) with built-in drum synthesis & optional WAV sample slot per pad + factory kits/presets
- [x] Full `baccan://plugins/catalog` + MCP & `baccan_ctl.py` control over all pad parameters and kits

### Acceptance — M9

- [x] `baccan.drums` synthesizes all 16 drum pads with 0 RT allocations, ships with ≥ 4 factory kits, and passes full MCP/CLI parameter & preset tests

---

## M10 — Out-of-Process Plugin Sandboxing & Multi-core Stage 1

**Goal:** real crash-isolated out-of-process execution for CLAP/VST3/yabridge plugins via `baccan-plugin-worker` + lock-free multi-core Stage 1 audio graph execution.

- [x] `SandboxedPluginHost` (`AudioDevice` wrapper) driving `baccan-plugin-worker` over `shm_open` + atomic/futex wakeup with automatic dry bypass and crash recovery
- [x] Lock-free `RtThreadPool` executing Stage 1 Source Tracks in parallel with 0 RT allocations

### Acceptance — M10

- [x] A plugin crashing during `process()` inside the worker is auto-bypassed without crashing or stalling `baccan-studio`
- [x] Multi-core Stage 1 renders identically to single-threaded Stage 1 with 0 RT allocations

---

## M11 — AI Layer 2 & Smart Mixing

**Goal:** `AiDspWorkerPool` for asynchronous audio analysis and music intelligence, plus LUFS/spectral telemetry exposed to AI agents via MCP for autonomous smart mixing.

- [x] Real-time loudness (LUFS / True Peak) & 3-band spectral energy analyzer per strip exposed via `baccan://mixer/analysis`
- [x] `AiDspWorkerPool`: synchronous, model-free DSP helpers (audio-to-MIDI, band split, auto-mix plan). *Correction (2026-11-24):* the in-process queue that used to live here had no progress value and no cancel, and was removed
- [x] Built-in DSP **Audio-to-MIDI** (pitch/onset detection) and **Stem Separation** (a 3-band frequency split; *correction:* it is a filter, not instrument separation, and there is no ONNX hook — the MCP result is now labelled `method: "band_split"`) callable from UI, MCP (`ai_audio_to_midi`, `ai_separate_stems`, `ai_auto_mix`), and CLI

### Acceptance — M11

- [x] AI agents can read `baccan://mixer/analysis` and autonomously balance a multi-track mix using `baccan.eq3`, `baccan.compressor`, and channel strips via `CommandBus`
- [x] `ai_audio_to_midi` transcribes a pitched audio clip into a MIDI clip on an Instrument track (undoable)

---

## M12 — Settings & Preferences

**Goal:** one **Settings** window (Edit → Settings…, `Ctrl+,`) to manage every per-user preference, persisted in `settings.json` and controllable via MCP and CLI.

- [x] **Audio:** backend status (JACK/PipeWire or simulated), requested buffer size and sample rate (`jack_set_buffer_size`, `PIPEWIRE_LATENCY` / `PIPEWIRE_RATE`), output/input port selection (auto = physical ports), xrun counter & CPU load, *Apply & restart engine*
- [x] **MIDI:** list of MIDI input ports with per-device enable (or "connect all"), persisted and re-applied on start/hot-plug restart
- [x] **Plugins:** extra CLAP/VST3 search paths, out-of-process scan toggle, background rescan with progress, cache info and crashed/failed list
- [x] **Plugins / Wine:** automatic detection of Windows plugins installed in Wine prefixes (`~/.wine`, `$WINEPREFIX`, `~/.local/share/wineprefixes/*`, Bottles, Lutris), status of the yabridge bridge (`yabridgectl` config) and one-click *Add to yabridge & sync*; bridged output folders are scanned automatically
- [x] **MCP:** enable/disable the server (SPEC AI-4), custom socket path, **local HTTP transport** on `127.0.0.1` (Streamable HTTP `POST /mcp` + legacy SSE `GET /sse`, SPEC AI-2), live status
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

## M13 — Vulkan renderer

**Goal:** Vulkan rendering backend with OpenGL fallback (SPEC ST-6, [D-010](docs/DECISIONS.md#d-010--vulkan-renderer-with-opengl-fallback-m13)), selectable in Settings.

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

## First publishable release (M14–M20)

**Goal:** a DAW a musician can download, install and use end-to-end: create/open/save projects
through normal dialogs, record from microphones and instruments, edit with loops and markers,
use Linux and Windows (yabridge) plugins, import FL Studio projects, export audio.
Progress log for hand-off between sessions: [docs/PROGRESS.md](docs/PROGRESS.md).

## M14 — Loop region & timeline markers

- [x] Loop region editable on the Timeline ruler: drag to create, drag edges / body to move, Ctrl+L toggle, "Loop selection" (selected clips) and "Loop to end of song"
- [x] Section markers (name, colour, position) in `ProjectModel`, persisted in `.baccan.json`, undoable via `CommandBus`
- [x] Marker lane on the ruler: add (Ctrl+M / double-click), rename, recolour, move, delete; jump to previous/next marker (Ctrl+←/→), click to seek
- [x] Engine honours loop changes live; transport bar shows loop on/off
- [x] MCP: `transport_set_loop`, `marker_add|update|delete`, markers in `baccan://project/summary`; CLI `baccan_ctl.py loop|markers`
- [x] FLP import: playlist time markers → Baccan markers (when present)

### Acceptance — M14

- [x] Unit tests for marker/loop commands, undo/redo, persistence round-trip; clean build + green tests; docs updated

## M15 — Performance

- [x] Asynchronous plugin instantiation (VST3 / yabridge: Wine start no longer freezes the UI); slot shows "Loading..." — CLAP stays synchronous (spec)
- [x] Profile the UI frame (imported FLP projects up to ~300 clips / ~4200 notes: ~0.4 ms CPU per frame, no hotspot) and remove per-frame plugin calls on the UI thread (has_gui / parameter strings, M12 fixes)
- [x] Idle frame-rate cap ("Power saving when idle": 60/30/10 fps), woken immediately by input and MCP requests
- [x] Engine telemetry (CPU, xruns, UI fps) visible in the transport bar (already present)

### Acceptance — M15

- [x] Loading Nexus (yabridge): `plugin_load` 1230 ms → 4 ms, worst UI round-trip during load 4 ms, 0 xruns
- [x] Idle CPU −56 % with power saving; tests for async loading (install, superseded result, sync default)

## M16 — FL Studio import, part 2

- [x] Automation clips → Automation Lanes (channel / insert volume and pan; master, tempo and plugin parameters reported)
- [x] MP3 / OGG / FLAC sample decoding (dr_mp3, dr_flac, stb_vorbis — no new system deps), also for projects, Browser, Timeline and MCP
- [x] Audio clips stretched to the project tempo as in FL (`playback_rate`, WSOLA time-stretch or varispeed); Sampler notes transposed
- [x] Playlist track names / disabled tracks (pattern colours: not applicable, clips use track colours)

### Acceptance — M16

- [x] Unit tests (automation lanes, decoders, WSOLA pitch/duration, FL rate inference, playlist tracks); 41-file FLP corpus imports cleanly

## M17 — Multi-source recording

- [x] Multiple capture ports: 8 mono engine inputs `in_1..in_8`, mapped to any capture port in Settings → Audio
- [x] Per-track input selection (mono / stereo pair) on Audio tracks; input monitoring through the track
- [x] Record several armed tracks simultaneously, each from its own source; punch in/out with the loop region; count-in (engine-level, works from bar 1)
- [x] Input level meters per armed track; recordings saved as WAV next to the project (`<project> Recordings/`)
- [x] MCP/CLI: `track_arm`, `track_set_input`, `transport_record` / `baccan_ctl.py arm|input|record`

### Acceptance — M17

- [x] Tests: simultaneous multi-input capture (0 RT allocations), count-in, monitoring, session commit with punch; verified with a real microphone through PipeWire

## M18 — Direct ALSA backend

- [x] ALSA PCM playback/capture (`src/audio/alsa_backend.*`, float/S32/S16, linked playback/capture) + ALSA sequencer MIDI input when no JACK/PipeWire server is available (or selected explicitly)
- [x] Backend selection in Settings → Audio (`auto` / `jack` / `alsa`), playback/capture device lists, rate, period size and period count; persisted in `settings.json`

### Acceptance — M18

- [x] Direct ALSA backend runs callbacks on `default` with 0 RT allocations; device enumeration and settings round-trip tested; clean build + green tests

## M19 — Native Wayland

- [x] Run on native Wayland (`video_driver = wayland`, Vulkan + OpenGL verified); detached panels float inside the main window (ImGui SDL3 has no viewports on Wayland); plugin editors keep working through XWayland windows (verified with reFX Nexus via yabridge: open, click, close)
- [x] Document limitations ([docs/UI_WINDOWING.md](docs/UI_WINDOWING.md)); X11/XWayland stays the default
- [x] Plugin editors: `open_window_for_device` no longer falls back to `SDL_GetWindowID()` as an X11 parent under a Wayland video driver — plugin windows need a defined XWayland path (or refuse to open). Windows plugins (yabridge/Wine) embed X11 windows and cannot run natively on Wayland — see D-011

## M20 — Release readiness

- [x] Project workflow: New (empty template / demo), Open… / Save / Save As… dialogs, recent projects, unsaved-changes prompt, autosave & crash recovery, Export WAV… dialog (range, sample rate, bit depth) — `ProjectWorkflow` (`src/ui/project_workflow.*`), `core/project_session.*`; verified in the real app (modified flag, autosave → `kill -9` → recovery prompt → Recover, Cancel / Don't save on quit, Save, Open Recent, Export dialog). The native file dialogs (SDL3 portal) were not driven automatically
- [x] Window title with project name and modified flag; Help menu: user guide (F1), shortcuts, about
- [x] Packaging: AppImage (built and smoke-tested: starts, renders, bundles the worker), `.desktop` file, icon, MIME type for `.baccan.json`, AppStream metadata, `cmake --install` rules — see [docs/PACKAGING.md](docs/PACKAGING.md)
- [-] Flatpak: experimental manifest written but never built (no `flatpak-builder` on the dev machine; Flathub needs vendored dependencies). Moved to the backlog
- [x] Optional installer step **Windows plugin support (yabridge)** (`packaging/yabridge/install_yabridge.sh`, tested end to end against a temporary target; Settings → Plugins shows the command): build a pinned yabridge commit from source (needed with Wine ≥ 9.22 under XWayland until a release after 5.1.1 ships; see D-011 and [docs/PLUGIN_HOSTING.md](docs/PLUGIN_HOSTING.md#wine-10--yabridge-511-mouse-offset-xwayland)), with backup/restore, dependency check (`meson`, `wine64-tools`, `libwine-dev`), no implicit `sudo`
- [x] User documentation (getting started, recording, plugins/yabridge, FLP import, MCP/AI) — [docs/USER_GUIDE.md](docs/USER_GUIDE.md)
- [x] CI builds + tests: the workflow, packaging lint and a tag-triggered AppImage release workflow. Release notes: CHANGELOG

---

## M21 — Containers & codecs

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

## M22 — Everyday editing

Every new `CommandBus` command gets an MCP tool and a `baccan_ctl.py` command (AI-control pillar, and the deterministic test path).

- [x] Clips: split, copy / cut / paste, duplicate, rename, left-edge trim (updates `source_offset_beats` with `playback_rate`), audio clip gain and fade in/out (applied identically in live playback and offline export; new fields default so old projects load unchanged); splitting a MIDI clip truncates notes crossing the cut
- [x] Tracks: reorder, duplicate, colour; remove the demo "+ Audio Clip" button
- [x] Piano roll: quantize (grid, strength) for the selection
- [x] MIDI input: pitch bend, mod wheel (CC1) and sustain (CC64) through RT-safe engine commands, implemented by the built-in synth, passed to CLAP plugins as MIDI events (VST3 needs `IMidiMapping`: **documented gap**, events are skipped)
- [x] MIDI recording into a clip on armed Instrument tracks (RT timestamps through an SPSC queue; reuses count-in and punch)
- [x] User presets (save / load / delete) for every plugin, built-in and third-party, listed with the factory presets

### Acceptance — M22

- [x] Unit tests per command (undo/redo, persistence, MCP), clean build on all presets, docs updated

## M23 — Expressive editing

- [x] **"Reset" and "Type value"** in a right-click menu on knobs, sliders and faders (plugin parameters, mixer fader / pan / sends, BPM, clip gain and fades): *Reset to default* and *Type value…* as separate undo steps. Typed text is interpreted by the plugin itself where it can (VST3 `getParamValueByString`, CLAP `text_to_value`), by an inverse search over the formatter for built-in devices (units, `-inf dB`, pan L/C/R, enum names); round-trip test over every built-in parameter (`core/param_text.*`)
- [x] **Glide (slide) notes:** a note carries a straight pitch curve in semitones (`bend_start` → `bend_end`, ±48) that survives split, left-trim and merge; played as per-note `NoteTuning` events (never a channel-wide bend, so chords stay in tune) by the built-in synth, the `baccan.synth` CLAP wrapper and CLAP plugins that support note-expression TUNING; same code path in playback and export; Piano Roll *Glide* mode (`Ctrl+G`) slants notes by dragging their left/right half, double-click flattens; MCP `midi_set_glide`, `clip_create_midi` glide keys, CLI `glide` — see D-015
- [x] **Merge clips:** `Ctrl+J` / clip menu *Merge selected clips*, **Merge all clips** in the track context menu (right-click the track header). MIDI clips become one clip (a note cut by a split is healed); audio clips that are pieces of the same source (e.g. after a split) are rejoined seamlessly; one undo step; MCP `clip_merge` / `track_merge_clips`, CLI `clip merge|merge-all`
- [ ] Follow-ups: glide for **VST3** instruments (note expressions with note ids; today the glide is ignored there), glide *hold* segment, merging **different** audio sources by bouncing them into one clip
- [x] Full matrix (release, debug, asan, no-FFmpeg: all green) and a fresh-clone build using the local submodule commits; the `baccan-drums` and `baccan-synth` submodule commits must be pushed before `main`

Publication follow-up (not a new milestone): see the [publication audit](docs/PUBLICATION_AUDIT.md)
for clean setup results, fixes and release gates. Baciccia's sound pack distribution remains under M32.

### Acceptance — M23

- [x] Clean build on all presets and from a fresh clone, green tests, docs updated, CHANGELOG entry

## M24 — Mixing depth

Five stages, each its own commit (green release + asan builds, tests, MCP / CLI, docs, PROGRESS). Stage 1 is the prerequisite of stages 2 and 3; see D-016.

- [x] **Stage 1 — Group tracks and output routing.** New `Group` track kind (receives only through *output assignment*; Aux keeps receiving only through sends). `TrackModel::output_track_id` (0 = Master) on Source, Group and Aux strips; groups nest; sends may start at a group; the graph is compiled into topological waves (Sources → Groups by depth → Aux → Master) with sequential, bit-identical accumulation; defined solo / mute semantics; the CommandBus rejects cycles, reroutes children when a group is deleted (one undo step) and keeps routing on duplicate; mixer output selector, track menu, MCP `track_create kind=group` / `track_set_output`, `baccan://mixer/routing`, CLI
- [x] **Stage 2 — Sidechain.** An effect insert can be keyed from another track (`DeviceInstanceModel::sidechain_track_id`); the dependency is a real graph edge (stage-1 waves, cycle check); `ProcessContext` gets optional sidechain buffers; built-in Compressor / Limiter gets a sidechain input; CLAP (extra audio-input port) and VST3 (aux input bus) carry the second input; the sandbox IPC and extensions do not yet (nothing hosts plugins out of process in production, see PLUGIN_HOSTING); VST3 sidechain is untested with a real plugin
- [x] **Stage 3 — Plugin delay compensation.** `AudioDevice::latency_samples()` (VST3 `getLatencySamples`, CLAP latency extension, sandbox forwarding), compile-time delay lines at every summing node so parallel paths stay aligned, plan recompile on latency change
- [x] **Stage 4 — Bounce in place, freeze, export stems.** Render a track (inserts included, pre-fader) into an audio clip as one undoable edit; freeze = bounce + devices bypassed, unfreeze restores; *Export stems* renders every track in one offline pass (post-fader, without master FX) to a folder; live and offline output must match
- [x] **Stage 5 — Loudness and spectrum panels.** Master output copied into a lock-free ring on the RT thread; K-weighted momentary / short-term / integrated LUFS, true peak and an FFT spectrum computed off the RT thread, validated against EBU Tech 3341 signals
- Out of scope: phase invert, trim, pan law, solo-safe, multi-output instruments, group folders in the Timeline. Known limits to document: timeline pre-roll for latent plugins, live input monitoring is not delay compensated.

### Acceptance — M24

- [x] Clean build on all presets (release, debug, asan, no-FFmpeg: 185 / 185 / 185 / 184 tests green) and from a fresh clone (local submodule commits), MCP / CLI for every feature, docs and CHANGELOG updated
- [x] Open items since fixed: Vulkan crash on desktops, VST3 sidechain / latency test, CI reproduced locally (see PROGRESS)

## M25 — Musical structure

Five stages, each its own commit (green release + asan builds, tests, MCP / CLI, docs, PROGRESS). Stage 1 changes how beats map to time, so it comes first; see D-017.

- [x] **Stage 1 — Tempo map and time-signature changes.** `core::TempoMap` (tempo points with optional linear ramps, exact beat <-> seconds <-> samples), time-signature changes on bar boundaries, `TransportModel` keeps `bpm` as the tempo at beat 0 so old projects are unchanged; the engine (transport, MIDI / audio scheduling, metronome, recording, offline export) uses the map; a tempo / signature lane in the Timeline ruler; MCP `tempo_set_point` / `tempo_delete_point` / `signature_set`, CLI
- [x] **Stage 2 — MIDI import / export.** Standard MIDI File (SMF 0 / 1) writer and reader (tracks to Instrument tracks and clips, tempo and signature to the map, program / track names), File menu, MCP `midi_import` / `midi_export`
- [x] **Stage 3 — Automation editor and recording.** Pick any parameter (strip, plugin, send, tempo) for a lane from a menu instead of the fixed cycle, curve editing (add, move, delete points), send-level lanes, automation recording (write / touch) from knob moves; curve shapes and latch are follow-ups
- [x] **Stage 4 — CC and pitch-bend lanes** in MIDI clips (model, Piano Roll lanes, playback to every instrument, SMF round trip); channel aftertouch followed in M26 (new event type; polyphonic pressure not done), and recording controllers into lanes is a follow-up
- [x] **Stage 5 — MIDI learn.** Right-click a knob or fader, move a hardware control, and it is mapped (stored in the project); mapping list and removal; MCP `midi_learn_*`
- Out of scope: swing / groove / humanize, scale tools, warp markers, per-track MIDI input routing. Known limits to document: audio clips pre-stretched at import do not follow later tempo changes.

### Acceptance — M25

- [x] Clean build on all presets (release, debug, asan: 218 / 218, no-FFmpeg 217 / 217) and from a fresh clone (218 / 218), MCP / CLI for every feature, docs and CHANGELOG updated; the demo + split / varispeed audio-clip render is still bit-identical to the one made before the tempo-map change

## M26 — Analysis and editing tools

- [x] **Aftertouch** (channel pressure) end to end, controllers recorded into MIDI takes, Master strip first in the mixer, default layout from the maintainer's window
- [x] **Editors drawn by the host for first-party devices** (D-018) and the first two: **Baccan Spectrum** (FFT analyzer) and **Baccan Scope** (waveform, Mid / Side, XY goniometer); presets, MCP / CLI parity, tests
- [x] **More analyzers:** **Baccan Vectorscope** (goniometer / polar, correlation with history, balance, width), a scrolling **spectrogram** as a view of Baccan Spectrum (it shares FFT, channel, range and frequency axis), **Baccan Meter** (peak / RMS bars, hold, reset, sample and true peak, overs), **zoom and freeze** in Baccan Scope; MCP `plugin_open_editor`; tests on known signals, pass-through bit-exact, headless editor tests. Seen only in screenshots driven by the ALSA null device: not yet used by hand or listened to
- [ ] **Baccan Tune (pitch and time editor, working name).** Clip editor (decided), design in [docs/PITCH_EDITOR.md](docs/PITCH_EDITOR.md). Stages: (1) monophonic pitch tracking and note segmentation (YIN / pYIN), (2) the note-blob editor window (pitch, timing, vibrato and formant tools, undoable), (3) pitch shifting and time stretching with a chunked **live preview** (phase vocoder with transient and formant handling, PSOLA for voices), (4) clip integration with **playback from the timeline** in sync with the other tracks, cache, freeze / bounce, (5) **harmony tools** with a *Create harmony track* button, (6) polyphonic detection as a research stage
  - [x] **Stage 1 — analysis library** (`src/tune/`, static library `baccan_tune`, no UI / engine dependency): pYIN pitch tracker with HMM / Viterbi smoothing, note segmentation (hysteresis, glides, level-dip splits, onset / release growth), vibrato rate / depth, drift, deviation; `analyze()` with cancel / progress hooks and stereo helpers; 31 tests on synthetic signals (`[tune]`, `ctest -L tune`) and the `baccan_tune_report` cents-error table — see [docs/PITCH_EDITOR.md](docs/PITCH_EDITOR.md#stage-1-the-analysis-library)
  - [x] **Stage 2 — editor window and undoable note edits** (original audio only): edit model in `src/tune/edit.*` (notes in source time, scales, split / merge / correct, time map and render frames for stage 3), saved on the clip only when edited, CommandBus commands with coalesced drags, clip split / merge / duplicate consistent, background analysis with progress / cancel / disk cache, **Pitch Editor** panel (note blobs, pitch curves, ghosts, waveform and overview, smooth zoom, playhead, pitch / time / split tools, inspector, correct pitch, scales, shortcuts), MCP `tune_*` and CLI `tune ...`; tests `ctest -L tune` and `-L ui` — see [docs/PITCH_EDITOR.md](docs/PITCH_EDITOR.md#stage-2-the-editor-and-the-edit-model). Not yet tried on real recordings
  - [x] **Stage 3 — renderer and live preview**: TD-PSOLA for voiced audio (formant shift), similarity-search overlap-add with locked onsets for moved unvoiced audio, silence for pulled-apart notes; only edited segments are processed (the rest is bit identical) and any chunking renders the same samples; a worker publishes versions into a per-clip slot (atomic swap, 12 ms crossfade, graveyard), preview window for long changes, latest-wins cancellation — measured quality and latency in [docs/PITCH_EDITOR.md](docs/PITCH_EDITOR.md#stage-3-the-renderer-and-the-live-preview) (D-020). **Not yet judged by ear, synthetic voices only**
  - [x] **Stage 4 — clip integration**: timeline playback, editor Play / Solo, export / stems / freeze / bounce / Save as sample, split / trim / merge / duplicate / undo, rebuilt after load, "rendering" indicator, MCP render status and `tune wait`
  - [x] **Stage 5 — harmony tools**: *Harmony...* in the editor with a *Create harmony track* button: voices by steps of the key, octaves or semitones, presets, level / pan / formant, seeded timing and tuning variation, optional group; key suggested from the project's MIDI, the clip's scale or the melody and editable, voices fitted to the project's chords; each voice a new audio track with an editable pitch-edited copy of the clip, all in one undo step; MCP `tune_suggest_harmony` / `tune_create_harmony`, CLI `tune harmony` — [docs/PITCH_EDITOR.md](docs/PITCH_EDITOR.md#stage-5-harmony-tools) (D-021). **Not yet judged by ear, synthetic voices only**
  - [x] **Note detection and audio without a note (0.2):** per-clip detection settings (Strict / Normal / Sensitive, Advanced; Normal = before) analysed in the background and applied keeping the edits that still match, saved with the project; audible audio without a note as selectable unpitched blocks (move, split, level, convert to note, never re-pitched); Boundary tool (note edges without moving audio) and Add tool; MCP / CLI; cache key covers every setting — [docs/PITCH_EDITOR.md](docs/PITCH_EDITOR.md#note-detection-settings-and-audio-without-a-note). **Not judged by ear on real singing**
  - [ ] Stage 6 (polyphonic research)
- Out of scope for M26: ARA, third-party plugin editors drawn with ImGui

---

## M27 and M28 — generative AI inside the app: removed (2026-11-30)

Built and then removed before any release: the results were not usable
([D-027](docs/DECISIONS.md#d-027--no-generative-ai-inside-the-application-unreleased)). What stays is the
**harmony analysis** (`src/core/harmony_analysis.*`, `src/core/project_harmony.*`): key with confidence and
chords per bar, served by `baccan://analysis/harmony` and `baccan_ctl.py harmony`, and used by Baccan Tune's
harmony voices.

---

## M29 — Drum pad samples (unreleased)

The pad sample slot of the drum machine (listed in M9) had no caller, so any WAV (recorded or saved from a clip) could not become a drum sound.

- [x] **Pad samples in the project:** assign / clear per pad through the `CommandBus` (one undo step), saved in the project and embedded in `.baccan` (D-014), a missing file keeps its reference and plays the synth voice
- [x] **Real-time safe sample slots** in `baccan-drums` (atomic hand-over, lock-free retire queue) and per-pad Gain / Tune / Start / Decay parameters
- [x] **Clean-up helpers** (`src/core/sample_processing.*`): DC removal, trim, normalise, fades; optional and non-destructive
- [x] **UI:** pad editor in the Device Rack (load, Browser drag and drop, clear, audition, file name)
- [x] **MCP / CLI:** `drums_set_pad_sample`, `drums_clear_pad_sample`, `baccan://drums/pads`, `baccan_ctl.py drums`
- [ ] Root-key detection
- [x] Push the `baccan-drums` commit before the superproject pointer is pushed

### Acceptance — M29

- [x] A WAV can be assigned from MCP and the CLI, one undo step restores the synth voice, the assignment survives save / load with the source deleted, no real-time allocation; clean `-Werror` release build, full `ctest` green, the new tests under AddressSanitizer
- [ ] Tried by hand: load by dialog and by drag and drop, audition, listen to the samples and parameters

## Audio follows the project tempo (unreleased)

D-022: a take recorded at 120 BPM stayed unchanged when the project went to 144.

- [x] Audio made in the application remembers its tempo and follows the project's, tempo map included; imported files and existing projects unchanged
- [x] Clip menu *Tempo*, `clip_set_tempo`, `baccan_ctl.py clip tempo`: follow or natural, keep pitch or not, source BPM (one undo step)
- [x] Background stretching with an in-time stand-in; export equals playback; attacks kept whole
- [ ] Tried by hand and judged by ear on real recordings
- [ ] Warp markers for takes that drifted; a better stretch for chords and large ratios

### Acceptance

- [x] Clean `-Werror` release build, full `ctest` green
- [ ] Tried by hand

---

## Voice processor and graphical equalizer (unreleased)

Maintainer request (2026-11-25): reduce the noise of S, P and similar sounds in speech, and give the equalizer a professional graphical editor. See [docs/VOICE_AND_EQ.md](docs/VOICE_AND_EQ.md) and D-023.

- [x] **Baccan Voice** (`baccan.voice`): dynamic de-esser and de-plosive, high-pass, gate, compressor, tone, *Listen*, meters, presets, editor
- [x] **Baccan Equalizer:** response curve, draggable nodes, live spectrum; six parametric bands appended, old settings bit exact
- [x] Tests with measured results (DSP, real-time safety, MCP, offline export, CLAP, editors driven headless)
- [ ] Judged by ear on real voices; editors used with a real mouse
- [x] The `baccan-fx` commit was pushed before the superproject pointer (2026-12-02)

---

## Audio Editor (unreleased)

Design: [docs/AUDIO_EDITOR.md](docs/AUDIO_EDITOR.md), D-024. Requested by the maintainer: an Edison-like editor outside the mixer.

- [x] Editor window on one audio clip (*Edit audio...*, double-click): waveform down to single samples, sample-accurate selection, looped preview, measurements; compact layout with menus in small panels
- [x] Trim, split, selection to new clip, cut / copy / paste / delete, silence, fades, gain, normalize (peak, LUFS), remove DC, reverse, mono, print pitch edits, save as sample; one undo step each, files never overwritten, background processing
- [x] MCP / CLI parity; tests `[audio-edit]`
- [x] Clips that follow the tempo (D-022): offset and length stay beats of the take, tempo changes of the source move with the audio
- [ ] Tried by hand: real mouse, real recordings, listening to the preview and the loop
- [ ] Release old audio from the undo history and clean up unused edit files (long takes cost about 230 MB per edit for ten minutes of stereo)

---

## M30 — Baccan Sampler: one sampling engine, first face (unreleased)

Maintainer request (2026-11-25): two instruments (a drum machine and a basic synth) are too few. The agreed design is
**one sampling engine with two faces**: the sampler first (M30), then a preset player with sound packs on the same
engine (M31), then the first packs and the authoring tools (M32). Design: [docs/SAMPLER.md](docs/SAMPLER.md), D-025.

- [x] **Engine** (host-free, `plugins/baccan-synth/include/baccan_sampler/`): zones (key and velocity range, root key,
  tune, gain, pan, start / end, forward and until-release loops with crossfade, one-shot or gated, reverse), polyphony,
  band-limited interpolation, amp and filter envelopes, multimode filter, choke groups, round robin, mono / legato and
  glide, pitch bend, sustain pedal, glide notes; immutable sample programs swapped real-time safely
- [x] **Instrument** `baccan.sampler`: self-describing parameters, factory presets, zones in the project through the
  `CommandBus` (one undo step each), saved and embedded in `.baccan` (D-014)
- [x] **Sound in:** file dialog, Browser drag and drop, *Send to Sampler* from an audio clip, recording on the fly
  (audio input, live Master, offline resample of a track or the Master) with auto trim and root key detection
- [x] **Editing:** waveform in the instrument for start / end / loop points; a zone's audio opens in the existing Audio
  Editor (no second editor)
- [x] **Modes:** Classic (one sample across the keyboard), Slice (transients, beats or equal parts mapped to keys,
  optional MIDI clip), Zones (multisample mapping UI)
- [x] **Credits (every plugin of ours credits the original authors):** author, source and licence on every sample
  (sampler zones and drum pads), saved in the project, filled automatically for recordings, resamples and sent clips,
  editable, readable over MCP / CLI and shown in the instrument (*About*)
- [x] **Sound shaping:** filter types with their envelope, drive, two LFOs with shapes and fade-in, a four-slot
  modulation matrix (velocity, key, envelopes, LFOs, wheel, pressure, random to pitch, filter, level, pan, sample
  start, LFO rates, drive), the track's effects reachable from the instrument
- [x] **Interface:** waveform-centred window with drawn envelopes, filter curve and LFO shapes, a wide and a narrow layout
- [x] **MCP / CLI:** `sampler_*` tools, `baccan://sampler/zones`, `tools/baccan_ctl.py sampler`
- [x] The `baccan-synth` commit was pushed before the superproject pointer (2026-12-02)

Left out of M30 on purpose (candidates): tempo-synced LFOs and delay times, real-time time stretching / granular
playback, per-zone envelopes and filters, ping-pong loops, a third (modulation) envelope, more matrix slots,
bit crushing, disk streaming, credits on audio clips (bounced audio does not carry them yet), loading, resampling and
slicing on a worker thread, opening the sampler window floating at a larger size.

### Acceptance — M30

- [x] Engine tests with exact samples: unity pitch playback bit for bit, loop points, crossfade, reverse, envelopes,
  velocity layers, round robin, choke groups; no real-time allocation while zones are swapped during playback
- [x] Interpolation quality measured (transposition error and aliasing level) and written down
- [x] A sampler project survives save / reopen with the source files deleted; undo restores every zone change in one step
- [x] Credits survive save / reopen, slicing and audio edits, and are listed by MCP, the CLI and the window
- [x] Each modulation destination has a test that measures its effect; with every new amount at zero the output is unchanged
- [x] Load, send, record, slice and zone editing work from MCP and the CLI
- [x] Clean `-Werror` release build, full `ctest` green, silent screenshot of the instrument checked
- [ ] Tried by hand: real mouse, dialog, drag and drop, a real microphone, and listened to

---

## M31 — Preset player on the sampling engine, sound packs (unreleased; shown as Baciccia)

The second face of the M30 engine: pick a sound, tweak a few controls, play. No zone editing. See [docs/PLAYER.md](docs/PLAYER.md), D-026.

- [x] **WAV `smpl` chunk:** read loop points and root note when a sample is loaded (single-cycle waveform sets rely on
  them); done on the M30 branch
- [x] **Pack format:** a folder with a manifest (`pack.json`) listing instruments, their zones and, for **every sample**,
  its source (URL or description, with the commit or version), author and licence, and any request of the authors; a
  pack without that data is refused
- [x] **SFZ subset import** (`sample`, key and velocity ranges, `pitch_keycenter`, `tune` / `transpose`, `volume`, `pan`,
  `offset` / `end`, loop opcodes, `loop_mode`, `seq_length` / `seq_position`, `group` / `off_by`, amp envelope;
  also `lorand` / `hirand`); unsupported opcodes are reported, never ignored silently
- [x] **Player instrument** (shown as Baciccia, id `baccan.player`): browse packs and instruments, a small set of self-describing macro parameters,
  per-instrument defaults and presets; the project stores the pack reference and embeds the used samples in `.baccan`
- [x] **Packs are never kept in git** (neither this repository nor the submodules); user packs live in the data folder
- [x] MCP / CLI: list packs and instruments, load one, resource with the author, source and licence of every sample in use
- [x] The player shows the credits of the loaded sound (*About this sound*); projects and presets that use pack samples
  keep their credits

Left out, candidates for later: release samples and legato, keyswitch switching, controller modulation, per-region
filters and LFOs, sample streaming (memory is 2-4x the file size), shared audio for mono files, reading a saved
project's audio off the main thread.

### Acceptance — M31

- [x] A test pack made of generated tones loads, plays the right zone for every key and velocity, and survives save /
  reopen with the pack removed
- [x] A manifest without author, source and licence for every sample is refused; the credits shown match the manifest
- [x] An SFZ file using the supported subset plays like the equivalent manifest; unsupported opcodes are listed
- [x] Memory use and load time of a 500 MB pack measured
- [x] Clean `-Werror` release build, full `ctest` green
- [ ] Tried by hand: real mouse, folder dialogs, a real audio device, and listened to

---

## M32 — Sound catalogue, first sound packs and authoring tools

- [x] **Sound catalogue** for the local CC0 libraries (`assets/sound-catalog/`, `tools/sound_catalog.py`): readable
  names, categories, presets per category, a level per instrument; broken and redundant programs left out and listed
  ([docs/SOUND_CATALOG.md](docs/SOUND_CATALOG.md))
- [x] **Browser by category** in the player, with preset buttons; MCP / CLI by category
- [ ] Judged by ear: names, categories, presets and levels
- [ ] **Authoring:** drop a folder, auto-map zones from file names (note names, velocity, round-robin suffixes) or from
  the detected pitch, batch normalise and trim, loop finder, *Save as pack*
- [ ] **First packs** from CC0 sources only for now, each sample's author, source and licence recorded in the manifest
  and shown in the application (credited although CC0 does not require it)
- [~] Distribution outside Git: opt-in setup for the verified Rubner Double Bass, Osiris Piano,
  Black and Blue Basses, Virtuosity Drums and VSCO 2 CE archives, online or offline, from the CLI and
  from Baciccia's **Get sounds...** window and MCP (`player_sound_*`). Black and Green Guitars and VCSL
  need verified archives hosted outside the upstream ZIPs ([setup guide](docs/PLAYER.md#add-sounds-on-a-fresh-install)).

### Acceptance — M32

- [x] Every catalogued instrument loads, and every preset renders offline without clipping or silence
- [ ] A folder of named samples becomes a playable pack without editing any file by hand
- [ ] Every shipped sample has a named author, a verifiable source and its licence in the manifest; a script checks all three

---

## Interface redesign (unreleased)

Study: [docs/UI_STUDY.md](docs/UI_STUDY.md) (stay on Dear ImGui, redesign in stages); the maintainer's decisions override it (two themes from the start, nothing cut off, a panel menu instead of *Float / Detach*). Design rules: [docs/UI_DESIGN.md](docs/UI_DESIGN.md).

- [x] **Stage 0, performance:** lighter drags (no project copy per mouse move, graph re-sync at most every 50 ms), Master analysis O(1) per sample on its own thread, no redraw when nothing changes, mixer culling, Vulkan buffers in 1 MiB steps; measured before / after
- [x] **Stage 1, design system:** theme tokens, Graphite and Daylight (Settings, MCP / CLI, tests), Inter + Lucide bundled, the kit (icon button, pill, segmented, adaptive tabs, card, fader, knob, meter), every panel and the `baccan-fx` editors on tokens, overflow fixes and a layout check (`BACCAN_CHECK_OVERFLOW`)
- [x] **Stage 2:** main window (transport, panel chrome, track headers, mixer strips, inspector instead of the floating Device Rack), responsive rules, first-run state
- [x] **Stage 3:** first-party editors: shared header (presets, A/B, randomise, bypass), the Bus Compressor's designed editor, parameter cards for the synth, drums, reverb, delay and chorus
- [x] **Bypass from the lists:** a power button on every effect's line in the Mixer and row in the Inspector (branch `ui-bypass`)
- [ ] Bypass follow-ups: VST3 and sandboxed effects are not reset when turned back on (an old tail can play); bypassing a plugin that adds latency changes the delay compensation while playing (decide whether to keep it fixed)
- [ ] Stage 3 leftovers: the Sampler and Player panels' toolbars, a drawn keyboard in the synth editor
- [x] The `baccan-fx` commits were pushed before the superproject pointer (2026-12-02)
- [ ] Tried by hand: real mouse, real display, both themes, 125 / 150 % scale

## Window and layouts (unreleased)

Asked on 2026-12-02: restore the window's size (and the last layout) at every start, and let the
user keep favourite layouts under names of their own. Old saved arrangements are not reset
automatically. Details: [docs/UI_WINDOWING.md](docs/UI_WINDOWING.md#the-main-window-opens-as-it-was-left).

- [x] The main window's size, maximised / full-screen state and position (not on Wayland) kept in
  `settings.json` and restored at start, clamped to the displays there are; the scripted
  `BACCAN_WINDOW_SIZE` and `--reset-layout` win over it
- [x] Named layouts: save, list, load (at a frame boundary, dock sizes scaled to the window),
  rename, delete, update with the current arrangement, reset to the default; one file each under
  `layouts/`, written atomically, damaged files skipped with a reason, at most 50
- [x] *View → Layouts*, the Save and Manage dialogs, links in Settings → Interface → Layout
- [x] MCP `layout_*` tools, `baccan://layouts`, `baccan://window`; CLI `baccan_ctl.py layout ...`
- [ ] Tried by hand on a real desktop: a compositor that maximises, several monitors, a monitor
  unplugged between two starts, Wayland

### Acceptance — window and layouts

- Two starts on a private configuration folder: the second opens with the first one's window size
  and arrangement.
- A layout saved in a large window loads in a small one with the same proportions, nothing cut off,
  in both themes at 1920 × 1080, 1280 × 800 and 1024 × 700 (100 / 125 / 150 %).
- Names are validated (empty, too long, `/` `\`, control characters, duplicates ignoring case); a
  damaged layout file never stops the others; every refusal over MCP says why.
- `ctest` passes, including `tests/core/test_window_state.cpp`, `tests/core/test_layout_store.cpp`,
  `tests/ui/test_layouts_ui.cpp`, the layouts case of `tests/ai/test_mcp_audit.cpp` and
  `tools/test_mcp_song.py`.

---

## Limiter (unreleased)

A true limiter, apart from the Bus Compressor (whose soft limiter has no ceiling): `baccan.limiter` in
`plugins/baccan-fx`, with a designed editor that shows what it does and how.

- [x] **DSP:** look-ahead true-peak brickwall: Input Gain, Ceiling (dBTP), Release with Auto (program-dependent) and a hold, Look-ahead 1-5 ms reported as latency, Stereo Link; 4x true-peak detection with its delay compensated inside the look-ahead, sliding minimum (O(1)), release envelope, moving average, safety stage; fixed buffers for 5 ms at up to 384 kHz
- [x] **Host:** factory, catalog, Browser, Inspector (sized from the width), editor window, CLAP bundle (`baccan.limiter.clap`, restart request when the latency changes), Randomise leaves the Ceiling, Input Gain and Look-ahead alone
- [x] **Editor:** history with a draggable ceiling, close-up of the last peak (input, output, ceiling, the removed part, the gain during the look-ahead; held when stopped), meters with the ceiling and an over lamp, latency and loudness readings; Graphite and Daylight, Inspector to full window
- [x] **MCP and CLI:** parameters, presets, `analyzer_read` / `readings` (with `bypassed`, `over`, `overs`, `safety_clips`, the latency)
- [ ] Judged by ear on real material (a dense master, a drum bus, a voice): transparency at 1-3 dB of reduction, distortion on bass at fast releases, pumping with Auto off
- [ ] A crossfade when the look-ahead changes while playing (today the audio jumps once; the safety stage keeps the ceiling)
- [ ] The live graph re-reads device latencies only in `app_shell`'s frame loop (exports and track renders poll their own graph): check that a look-ahead changed in a `--headless` MCP session reaches the live delay compensation
- [ ] The CLAP build inside Baccan: `ClapHost::host_request_restart` does nothing, so a look-ahead change there does not reach the delay compensation until the plugin is activated again
- [ ] MCP `value_text` goes through `core::parse_param_text`, which takes a value that *shows* the same: "5 ms" sets 4.95 ms (238 samples); the device's exact `parse_param_text` is used only by the UI

### Acceptance — Limiter

- [x] The output's sample peak never exceeds the ceiling and its true peak (4x, ITU-R BS.1770) stays within 0.1 dB, on full-scale square waves, sine bursts (50 Hz to 15 kHz), fs/4 at 45 degrees and +12 dB noise, mono and stereo, 44.1 to 192 kHz, several block sizes; the safety stage never acts on them
- [x] An impulse comes out exactly `latency_samples()` later; the look-ahead changes it; the block size changes no sample; below the ceiling the output is the delayed input bit for bit
- [x] Release, hold and Auto as documented; no pumping on steady 50 Hz, 100 Hz and 1 kHz tones; no allocation in `process()`
- [x] Save / load, presets, self-description, catalog, MCP (`tests/ai/test_mcp_audit.cpp`) and CLI (`tools/test_mcp_song.py`), editor UI tests; all of `ctest` passes
- [x] Screenshots with signal playing at 1920x1080, 1280x800 and 1024x700, 100 / 125 / 150 %, both themes, Inspector and own window; nothing cut off
- [x] Frame cost with the compressor's editor open, before and after (the compressor's telemetry is untouched)

---

## Post-0.2 backlog

- [x] **FL Studio project import** (`.flp`, FL 12 → 26): File → Import, `--import-flp`, MCP `project_import_flp`, CLI `import-flp` — see [docs/FLP_IMPORT.md](docs/FLP_IMPORT.md)
- [x] Own project file type **`.baccan`** (JSON text with a `"format": "baccan-project"` marker; legacy `.baccan.json` still opens, Save migrates through Save As) — D-013
- [x] **Third-party instruments and a preset library** (D-028): presets of every plugin listed and applied in one step, instrument catalogue from declarative definitions ([docs/INSTRUMENT_DEFINITIONS.md](docs/INSTRUMENT_DEFINITIONS.md)), capture flow, MCP and CLI. Open:
  - [ ] Try by hand: load a Nucleus patch in Kontakt, *Capture*, then load it on a new track of a new project and play it
  - [ ] More definitions from the community (other samplers, other vendors); a definition per platform layout if Native Access differs
  - [ ] The setup assistant below should offer `WINEDLLOVERRIDES` for Kontakt without a real display (headless runs, CI)
- [ ] **Windows plugin setup assistant** (Settings → Plugins → Windows plugins): turn the manual Native Instruments recipe in [docs/PLUGIN_HOSTING.md](docs/PLUGIN_HOSTING.md#native-instruments-native-access-2-kontakt-under-wine) into guided steps, so users never need a terminal. Found on 2026-11-23/24 while installing Native Access 2 + Kontakt 8 by hand:
  - [ ] Create a dedicated prefix per vendor (`~/.wine-ni`, Windows 10)
  - [ ] Run the vendor installer, then extract the app by hand when the electron-builder NSIS installer loops on "close the app" popups (Native Access: `$PLUGINSDIR/app-64.7z`)
  - [ ] Offer a newer Wine for apps that crash on the distro Wine (Native Access 2 needs WineHQ wine-staging ≥ 11.22; extract the official `.deb` without root into `~/.local/opt`); back up the prefix before it is upgraded
  - [ ] Install and auto-start vendor services (NI `NTKDaemonService`, `Start` = 2)
  - [ ] Register URL handlers for vendor login callbacks (`native-access://`) with a launcher that redirects stdio (see `packaging/wine/native-access/`)
  - [ ] Apply known DLL overrides (`msvcp140`, `msvcp140_1/_2`, `vcruntime140`, `vcruntime140_1`, `concrt140` → `native,builtin`; Kontakt aborts in the builtin `msvcp140`)
  - [ ] Install DXVK into the prefix when a Vulkan driver is present (Kontakt 7/8 editors are extremely slow on wined3d); keep a backup of the wined3d DLLs to undo; let the user pick the GPU (`DXVK_FILTER_DEVICE_NAME` in the prefix's `HKCU\Environment`), default = the GPU driving the display, not an eGPU used for compute
  - [ ] `yabridgectl add` + `sync` the prefix's plugin folders (exists: *Add to yabridge & sync*)
  - [ ] Decide which Wine runs the plugins when the vendor app needs a newer one (two Wine versions on one prefix cause slow "prefix update" starts)
- [x] **Plugin scan:** a successful rescan now replaces a binary's stale *Crashed* entry (it used to stay listed next to the good one)
- [ ] **Plugin scan:** a yabridge plugin killed by the 45 s scan timeout is shown as *Crashed*. Tell the two apart (timeout vs real crash), retry timed-out ones once the prefix is warm, and say "Wine is starting" in the UI
- [ ] **Assistant or generation inside the app** (later, if at all): the first attempt was removed (D-027); anything new starts from a fresh design, with models made for the task
- [ ] AUR package, distro packaging
- [ ] Flatpak (manifest in `packaging/flatpak/`, untested) and Flathub submission

---

## How to update this file

1. Every PR that completes an item ticks it `[x]` **in the same PR** and closes the matching issue, if there is one.
2. If an item changes scope, edit the text and log the reason in [docs/DECISIONS.md](docs/DECISIONS.md).
3. New items discovered during development: add them to the right milestone or to the Backlog.
4. Bump the "Last updated" date and the status table at the top.
5. When a milestone closes: a [CHANGELOG](CHANGELOG.md) entry under *Unreleased*.

## Video panel — scoring to picture (0.2, unreleased)

- [x] `ProjectModel::video` (path, Timeline start, offset into the file, opacity) through the CommandBus, saved in the project
- [x] FFmpeg + libswscale decoder on a worker thread; forward decoding, keyframe seeks; ImGui managed texture (OpenGL and Vulkan)
- [x] Video panel: open, place (drag / at playhead / use current frame), opacity, import the sound as an aligned audio clip; *Video* tag on the Timeline
- [x] MCP `video_set` / `video_clear` / `video_import_sound`, CLI `video`, tests (`tests/core/test_video.cpp`, MCP audit, MCP song)
- [ ] Checked by hand with real footage, OpenGL and Vulkan
- [ ] Embed or collect the video when saving a container; drag and drop of video files onto the window

## Vocoder and live pitch correction (0.2, unreleased)

- [x] **Baccan Vocoder** (`baccan.vocoder`, baccan-fx): 8..32 bands, formant shift, consonants, stereo, dry voice; voice from the sidechain or the track, carrier from its own synth played by the track's notes, the track or the sidechain; 10 presets; in the CLAP bundle with a note input
- [x] Effects that receive their track's notes (`AudioDevice::accepts_notes`), on instrument tracks with or without an instrument
- [x] Baccan Tune *Vocoder... → Send notes to vocoder*: the corrected notes as a MIDI clip on a vocoder track keyed from the voice, updated by sending again; MCP `tune_send_to_vocoder`, CLI `tune vocoder`; tests (`tests/audio/test_vocoder_dsp.cpp`, `tests/ai/test_mcp_tune.cpp`)
- [ ] Listened to on real singing (synthetic voices only so far)
- [x] **Baccan Live Tune** (`baccan.livetune`, baccan-fx): real-time pitch correction (key, 9 scales, speed, humanize, amount, transpose, 4 ranges, mix); YIN + TD-PSOLA, latency reported; 6 presets; in the CLAP bundle; tests (`tests/audio/test_livetune_dsp.cpp`)
- [ ] Live Tune listened to on real singing, and an editor view with the detected and target notes

## Teleprompter — lyrics on the Timeline (0.2, unreleased)

- [x] `ProjectModel::lyrics` (lines with start, length, text) through the CommandBus, saved in the project
- [x] Teleprompter panel: paste / edit the text keeping the timing of unchanged lines, prompt view (big current line, progress, next line, count-in), text size, tap sync
- [x] Lyrics lane in the Timeline: move, resize, retype, add, delete, start / end at the playhead
- [x] MCP `lyrics_*`, CLI `lyrics`, command catalogue and user guide, tests (`tests/core/test_lyrics.cpp`, MCP audit, MCP song)
- [ ] Checked by hand while singing (readability, tap sync timing)
- [ ] Per-word (karaoke) timing; lyrics in exported videos

## Headless use and ARM64 (0.2, unreleased)

- [x] Build and test on aarch64 (Raspberry Pi 5, Debian trixie container `packaging/docker/Dockerfile.build`): no warnings under `-Werror`, 907 / 907 CTest
- [x] Portability fixes: VST3 bundles read `Contents/<this CPU>-linux` (`Vst3Host::kBundleArchDir`); `-ffp-contract=off` so aarch64 computes the same samples as x86_64 (the Baccan Limiter's ceiling was one float step high)
- [x] Headless workflow documented ([docs/HEADLESS.md](docs/HEADLESS.md)): `--mcp-stdio`, `baccan_ctl.py --headless` (`$BACCAN_BINARY`, `PATH`, `--log`), example and ctest `tools/headless_song.py` (a song made, saved and rendered with no window or sound card, checked not silent)
- [ ] An optional build without SDL3 / OpenGL / Vulkan for servers (needs the project host split out of `ui::ProjectWorkflow`, see D-029)
- [ ] Native aarch64 third-party CLAP / VST3 plugins tried on the Pi (only the built-in devices so far)
- [ ] ARM64 in CI and an aarch64 AppImage
