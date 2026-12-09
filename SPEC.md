# Baccan Studio — Technical Specification v0.1

| | |
|---|---|
| **Status** | Canonical — supersedes the original Italian draft ([docs/reference/spec-v0.1-originale.txt](docs/reference/spec-v0.1-originale.txt)) |
| **First target** | The first milestone release (M0–M5) |
| **Audience** | Human contributors and AI development agents |
| **Planning** | [ROADMAP.md](ROADMAP.md) · **Decisions** [docs/DECISIONS.md](docs/DECISIONS.md) |

Requirements carry stable IDs (e.g. `RT-1`) so that issues, PRs and tests can reference them.
The keywords **MUST**, **MUST NOT**, **SHOULD** and **MAY** follow [RFC 2119](https://www.rfc-editor.org/rfc/rfc2119).

---

## Table of contents

1. [Vision](#1-vision)
2. [Scope of v0.1](#2-scope-of-v01)
3. [Technology stack](#3-technology-stack)
4. [System invariants](#4-system-invariants)
5. [Architecture](#5-architecture)
6. [Data model & routing](#6-data-model--routing)
7. [Built-in devices](#7-built-in-devices)
8. [User interface](#8-user-interface)
9. [Plugin hosting](#9-plugin-hosting)
10. [AI layer](#10-ai-layer)
11. [Extension SDK](#11-extension-sdk)
12. [Persistence](#12-persistence)
13. [Quality & verification](#13-quality--verification)
14. [Glossary](#14-glossary)

---

## 1. Vision

Baccan Studio is an open-source Digital Audio Workstation, native to Linux, written in C++20, with a fully GPU-accelerated UI.

It combines:

- **FL Studio-style window management** — every main view (Timeline, Mixer, Piano Roll, Browser) and every plugin window can be detached at any time as an independent native OS window on multi-monitor setups.
- **Bitwig / Ableton-style track & mixer architecture** — automatic 1:1 link between each Timeline track and its Mixer channel, plus Aux / Return tracks for parallel effects via Pre/Post-Fader Sends.

### 1.1 Architectural pillars (day one)

| ID | Pillar |
|----|--------|
| `P-1` | Lock-free real-time audio engine for PipeWire/JACK (and ALSA), with a staged parallel DAG: Source Tracks → Aux Bus → Master |
| `P-2` | Modern GPU-accelerated UI with multi-viewport (detached windows) and robust X11 embedding for native and Windows plugins (Kontakt, reFX Nexus via Wine/yabridge) |
| `P-3` | Third-party extension system (Baccan Extension SDK) over a stable C ABI, to extend UI, MIDI, controllers and workflow without recompiling the core |
| `P-4` | Two-layer AI architecture: embedded MCP server for semantic/compositional control by AI agents, plus an async layer for heavy DSP/AI workers outside the real-time thread |

### 1.2 Name

From Genoese *baccàn*: both "racket / sonic energy" and, in Ligurian maritime tradition, **the captain** who holds the helm — a nod to the Master bus and total control over one's sound. The README MUST include this note.

---

## 2. Scope of v0.1

### 2.1 First Playable (primary goal)

`SC-1` — After milestone M3 a user MUST be able, with no third-party plugins, to:

1. create an Instrument Track hosting the built-in **Baccan Basic Synth** (§7.1);
2. write a melody and chords in the Piano Roll;
3. create an Aux Track with a built-in reverb or delay and send to it;
4. play back through PipeWire/JACK, adjusting synth parameters, faders and pan;
5. save, reopen, and export the song to WAV.

### 2.2 In scope for the first milestone release (M0–M5)

GPU app shell with detachable panels · JACK/PipeWire engine · 1:1 + Aux routing · built-in synth and effects · Timeline, MIDI clips, audio clips (WAV in RAM), Piano Roll · undo/redo · project save/load · WAV export · CLAP and VST3 hosting with X11 GUIs (incl. yabridge) · out-of-process IPC skeleton · MCP server (Layer 1) · Extension SDK v1.

### 2.3 Out of scope for the first milestone release

Direct ALSA backend · full plugin sandbox · AI Layer 2 implementation · Browser view · audio recording · multi-core graph execution · automation lanes · native Wayland · packaging. Tracked in the ROADMAP backlog ([D-007](docs/DECISIONS.md#d-007--scope-of-the-first-milestone-release-m0m5)).

---

## 3. Technology stack

| ID | Area | Requirement |
|----|------|-------------|
| `ST-1` | Language | C++20 (`-std=c++20`), namespace `baccan` |
| `ST-2` | Warnings | `-Wall -Wextra -Werror` on project targets; third-party code exempt |
| `ST-3` | RT code | No exceptions and no RTTI in the real-time DSP module |
| `ST-4` | Build | CMake ≥ 3.25 + Ninja; dependencies via `FetchContent` or clean git submodules |
| `ST-5` | Windowing | SDL3 |
| `ST-6` | Rendering | Vulkan with OpenGL 4.6 fallback ([D-002](docs/DECISIONS.md#d-002--rendering-backend-for-m1) for M1 order, [D-010](docs/DECISIONS.md#d-010--vulkan-renderer-with-opengl-fallback-m13) since M13) |
| `ST-7` | UI toolkit | Dear ImGui *docking branch* with `ImGuiConfigFlags_DockingEnable` and `ImGuiConfigFlags_ViewportsEnable`; custom theme; custom `ImDrawList` rendering for timeline, waveforms, meters (60/120 FPS) and knobs |
| `ST-8` | Audio / MIDI | libjack as primary backend (PipeWire via `pipewire-jack`); ALSA (`libasound`) as direct hardware fallback (post-0.1) |
| `ST-9` | Plugins | CLAP via official C headers (priority 1); VST3 via official Steinberg vst3sdk (x86_64-linux) |
| `ST-10` | Windows plugins | Supported through yabridge-generated `.so`/bundles, out-of-process workers and X11 embedding (XEmbed / `kPlatformTypeX11EmbedWindowID`) |
| `ST-11` | Serialization | nlohmann/json for `.baccan` projects |
| `ST-12` | AI protocol | JSON-RPC 2.0 / MCP over stdio, local Unix socket, local HTTP SSE |

---

## 4. System invariants

### 4.1 Real-time audio safety

Inside `AudioEngine::process(uint32_t nframes)` — and anything it calls — on the PipeWire/JACK/ALSA real-time thread:

| ID | Rule |
|----|------|
| `RT-1` | MUST NOT allocate or free heap memory (`new`, `delete`, `malloc`, `free`, growing `std::vector`/`std::string`, allocating `std::function`) |
| `RT-2` | MUST NOT acquire blocking locks (`std::mutex`, `pthread_mutex_lock`, `std::condition_variable`) |
| `RT-3` | MUST NOT perform disk or network I/O, synchronous logging or blocking syscalls |
| `RT-4` | MUST NOT throw exceptions or use RTTI |

Mandatory communication patterns:

| ID | Direction | Mechanism |
|----|-----------|-----------|
| `RT-5` | UI / MCP → Audio | Lock-free SPSC ring buffer of fixed-size typed `EngineCommand`s, or pointers to immutable DAG execution plans pre-allocated on the main thread and swapped atomically |
| `RT-6` | Audio → UI | Atomics or dedicated lock-free SPSC ring buffers for metering, playhead, oscilloscopes — read every frame without slowing DSP |
| `RT-7` | Garbage collection | Nodes, tracks or plugins removed from the graph are never destroyed on the audio thread; they are pushed onto an SPSC *graveyard* queue drained by a non-RT maintenance thread |

### 4.2 Routing invariants

| ID | Rule |
|----|------|
| `RO-1` | Every Source Track (Audio or Instrument) has a unique `track_id` and exactly one Channel Strip in the Mixer, sharing name, colour, order, insert chain, pan, fader, mute/solo and meter |
| `RO-2` | Aux Tracks receive signal **only** via Sends; Group Tracks (M24, D-016) receive signal **only** via output assignment |
| `RO-3` | The graph MUST reject feedback cycles: output, send and sidechain edges together form an acyclic graph (Aux Tracks cannot send to other Aux Tracks) |
| `RO-4` | No manual mixer-channel assignment exists: a Track cannot be bound to a different strip. Choosing where a strip's *output* goes (Master or a Group) is allowed (M24) |

### 4.3 Mutation invariant

| ID | Rule |
|----|------|
| `CB-1` | Every mutation of the `ProjectModel` — from UI, MCP or extensions — MUST go through the central `CommandBus` |
| `CB-2` | Every command MUST be undoable/redoable |
| `CB-3` | The `CommandBus` runs on the main thread; other threads submit commands through a thread-safe queue |

### 4.4 Windowing invariant

| ID | Rule |
|----|------|
| `WN-1` | On Wayland sessions, SDL3 MUST prefer the X11/XWayland backend (`SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "x11")`) for the MVP; configurable in settings |
| `WN-2` | This guarantees absolute (X, Y) multi-monitor positioning of detached windows and crash-free embedding of plugin GUIs via X11 Window ID |

### 4.5 ABI invariant

| ID | Rule |
|----|------|
| `ABI-1` | `baccan_extension_api.h` is a pure, versioned C ABI. Breaking changes MUST bump `BACCAN_EXT_API_VERSION` |

---

## 5. Architecture

Detailed in [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).

### 5.1 Threads

| Thread | Role |
|--------|------|
| Main / UI | SDL3 loop, ImGui rendering, `CommandBus`, plugin GUI event integration (POSIX FDs/timers) |
| Audio (RT) | `AudioEngine::process` — bound by §4.1 |
| MCP | JSON-RPC I/O; forwards to the `CommandBus` |
| Maintenance | Drains the graveyard queue |
| Scanner (process) | Plugin scanning, isolated |
| Plugin workers (processes) | Sandboxed plugin hosting |

### 5.2 Repository layout

```text
baccan-studio/
├── CMakeLists.txt
├── README.md · SPEC.md · ROADMAP.md · CHANGELOG.md · CONTRIBUTING.md · AGENTS.md · LICENSE
├── docs/
├── include/baccan_sdk/baccan_extension_api.h   # pure C header for third-party extensions
├── src/
│   ├── main.cpp
│   ├── core/
│   │   ├── spsc_queue.hpp          # lock-free SPSC ring buffer
│   │   ├── command_bus.hpp         # central dispatcher (UI + MCP + extensions → ProjectModel, undo/redo)
│   │   └── project_model.hpp       # 1:1 tracks, Aux tracks, sends, master
│   ├── audio/
│   │   ├── audio_engine.*          # JACK/PipeWire (ALSA later)
│   │   ├── audio_graph.*           # 3-stage lock-free DAG
│   │   ├── transport.*             # BPM, sample position, loop, metronome
│   │   ├── channel_strip.*         # instrument slot, inserts, sends, gain, pan, mute/solo, Peak/RMS
│   │   └── devices/                # built-in instruments and effects (§7)
│   ├── plugins/
│   │   ├── plugin_scanner.*        # async scan of CLAP/VST3 paths (incl. yabridge)
│   │   ├── clap_host.*             # CLAP host + POSIX FD + X11 GUI
│   │   ├── vst3_host.*             # VST3 host + IRunLoop + X11 GUI
│   │   └── sandbox_ipc.*           # shared memory + Unix socket
│   ├── ui/
│   │   ├── app_shell.*             # SDL3 + GPU + ImGui multi-viewport
│   │   ├── theme.*
│   │   └── panels/                 # transport_bar, timeline_view, mixer_view, piano_roll_view, plugin_window
│   ├── extensions/extension_manager.*
│   └── ai/
│       ├── mcp_server.*            # AI Layer 1
│       └── ai_dsp_worker.*         # DSP helpers behind MCP tools
├── worker/plugin_worker_main.cpp   # baccan-plugin-worker executable
├── extensions/examples/hello_baccan_ext/
├── tests/
└── tools/test_mcp_client.py
```

---

## 6. Data model & routing

### 6.1 Track kinds

| ID | Kind | Signal chain |
|----|------|--------------|
| `TR-1` | **Instrument Track** | MIDI clips/input → 1 Instrument slot (CLAP/VST3/built-in) → N serial FX Inserts → Fader/Pan → Master + Sends |
| `TR-2` | **Audio Track** | Audio clips / interface input → N serial FX Inserts → Fader/Pan → Master + Sends |
| `TR-3` | **Aux / Return Track** | Sum of incoming Sends → N FX Inserts → Fader/Pan → Master |
| `TR-4` | **Master Bus** | Post-fader sum of Source, Group and Aux tracks → Master Inserts → hardware output |
| `TR-5` | **Group Track** (M24) | Sum of the tracks whose output is assigned to it → N FX Inserts → Fader/Pan → its own output (Master or another Group) + Sends. No clips, no instrument |

### 6.2 Sends

`SN-1` — Any Source or Group Track MAY send to any Aux Track.
`SN-2` — Each Send has `enabled`, `gain_db`, `pre_fader`.
`SN-3` — Pre-fader taps after inserts and before Fader/Pan; post-fader taps after Fader/Pan.
`SN-4` — (M24) **Sidechain:** an FX insert MAY be keyed from a Source Track: the key is that track's signal after its inserts and before its Fader/Pan (so the key keeps working while the track is muted or faded down). The key's track is processed before every strip it keys, so Source tracks run in dependency waves; keying loops are rejected (RO-3).

### 6.3 Graph execution (3 stages)

| ID | Stage | Behaviour |
|----|-------|-----------|
| `GR-1` | 1 — Sources | All Source Tracks processed; mutually independent, ready for multi-core execution |
| `GR-1b` | 1b — Groups (M24) | Group Tracks run in dependency order (a Group after every strip feeding it); a strip's output is accumulated sequentially into its destination, so multi-core stays bit-identical. A muted strip or Group silences everything below it; solo keeps soloed strips, their descendants and the Groups above them |
| `GR-1c` | PDC (M24) | Plugin delay compensation: every device reports `latency_samples()`. At each summing node (Group, Aux, Master) the inputs that arrive earlier than the slowest one are delayed by the difference, so all parallel paths stay aligned; the mix reaches the output `total_latency` samples late. Delay lines are preallocated off the audio thread and kept across plan recompiles. Offline export drops the first `total_latency` frames so files line up with the timeline. Not compensated: sidechain keys, live input monitoring |
| `GR-1d` | Freeze / stems (M24) | A frozen Source track plays audio rendered after its instrument and inserts and before its fader, and bypasses them; its clips and devices are locked. Bounce renders the same signal into a clip on a new Audio track. Stems are each strip's post-fader signal (master inserts excluded), aligned to the timeline |
| `GR-3b` | Master analysis (M24) | The audio thread only copies each Master output block into a wait-free ring; K-weighted loudness (BS.1770-4 / EBU R 128: momentary, short-term, gated integrated, LRA, sample and 4x true peak) and the 64-band spectrum are computed on the main thread. Never blocks the audio thread |
| `GR-2` | 2 — Aux | Each Aux accumulates Send-weighted buffers, runs its inserts in parallel, applies Fader/Pan |
| `GR-3` | 3 — Master | Sums post-fader outputs of Sources and Aux, runs Master inserts, writes to output buffers |

### 6.4 Clips

| ID | Clip | v0.1 behaviour |
|----|------|----------------|
| `CL-1` | MIDI clip | Notes (pitch, velocity, start, length) in beats; lives on Instrument Tracks |
| `CL-2` | Audio clip | WAV file decoded and preloaded into RAM; lives on Audio Tracks |

### 6.5 Transport

`TP-1` — Atomic play/stop state, sample position, loop region. Tempo and time signature live in the **tempo map** (`TP-2`).
`TP-2` — (M25, D-017) A tempo map of tempo points (optional linear ramps) and time-signature changes on bar boundaries. Beats are quarter notes; a bar is `num * 4 / den` beats. The audio thread converts beats, seconds and samples with the map of the active execution plan; the main thread with its own copy. `TransportModel::bpm` and `time_sig_*` are the values at beat 0. Audio clips play in real time (their source position follows the timeline's seconds, not its beats), except clips that follow the tempo (D-022): those advance one beat of their source tempo per timeline beat.

---

## 7. Built-in devices

Built-in devices let the First Playable work with zero external plugins. They implement an internal device interface modelled on CLAP concepts (normalized parameters, note events, activate/process/deactivate) so that the mixer treats built-in and external plugins uniformly. IDs use the `builtin.` prefix.

`DV-1` — All built-in devices MUST respect §4.1.
`DV-2` — Parameters expose id, name, normalized value `[0, 1]`, and a human-readable display string (reused by MCP `plugin_set_param` and `baccan://plugins/{id}/parameters`).
`DV-3` — Parameter changes from UI reach the RT thread via §4.1 mechanisms and are smoothed to avoid zipper noise.

### 7.1 Baccan Basic Synth — `builtin.basic_synth`

A deliberately simple subtractive polysynth.

| Section | Parameters |
|---------|------------|
| Voices | 16-voice polyphony, oldest-note stealing, mono/legato off in v0.1 |
| Oscillator | Waveform: sine / saw / square / triangle (band-limited, e.g. PolyBLEP); octave (−2…+2); fine tune (±100 cents) |
| Filter | Low-pass state-variable filter: cutoff, resonance, envelope amount |
| Amp envelope | Attack, Decay, Sustain, Release |
| Output | Gain, velocity sensitivity |

### 7.2 Built-in effects

| ID | Device | Parameters |
|----|--------|------------|
| `builtin.delay` | Stereo delay | Time (ms or tempo-synced), feedback, high-cut, mix |
| `builtin.reverb` | Algorithmic reverb (Freeverb-style) | Size, damping, width, mix |

On Aux Tracks, effects default to 100 % wet.

---

## 8. User interface

Detailed in [docs/UI_WINDOWING.md](docs/UI_WINDOWING.md).

| ID | Requirement |
|----|-------------|
| `UI-1` | Central dockspace with Transport Bar, Timeline View, Mixer View; Piano Roll and Plugin Windows on demand |
| `UI-2` | Every panel has a "Detached (Independent Window)" toggle; state and geometry are persisted |
| `UI-3` | Transport Bar: Play, Stop, Rec, BPM, CPU load, xrun counter |
| `UI-4` | Timeline: 1:1 Audio/Instrument tracks + optional Aux lanes, MIDI/Audio clips, GPU zoom, snap |
| `UI-5` | Mixer: strips synced 1:1 with the Timeline, Aux Returns section, Send knobs, Master; visual distinction Source / Aux / Master |
| `UI-6` | Piano Roll: note and velocity editor, opened by double-clicking a MIDI clip, detachable |
| `UI-7` | Plugin Window: native X11 host window, always detachable |
| `UI-8` | Smooth GPU meters (Peak/RMS) at display refresh rate |
| `UI-9` | Dark high-contrast theme, crisp fonts, vector rendering |
| `UI-10` | Target ≥ 60 FPS |

---

## 9. Plugin hosting

Detailed in [docs/PLUGIN_HOSTING.md](docs/PLUGIN_HOSTING.md).

| ID | Requirement |
|----|-------------|
| `PL-1` | `PluginScanner` runs as a separate process so a faulty plugin cannot crash the DAW during scanning |
| `PL-2` | Scan paths: `~/.clap`, `/usr/lib/clap`, `/usr/local/lib/clap`, `$CLAP_PATH`, `~/.vst3`, `/usr/lib/vst3`, `/usr/local/lib/vst3` — including yabridge wrappers |
| `PL-3` | `ClapHost` first, then `Vst3Host`; loadable into Instrument slots and FX Insert slots on Source, Aux and Master |
| `PL-4` | `PluginWindow` passes its X11 Window ID to `clap_plugin_gui->set_parent()` / `IPlugView::attached()` |
| `PL-5` | POSIX FDs and timers (`clap_host_posix_fd_support`, `clap_host_timer_support`, VST3 `IRunLoop`) are integrated in the UI event loop |
| `PL-6` | Plugin state is saved into the project |

### 9.1 Out-of-process hosting

Any plugin instance (or configurable group) MAY run in a lightweight child executable, `baccan-plugin-worker`.

| ID | Plane | Mechanism |
|----|-------|-----------|
| `SB-1` | Control | Unix domain socket: load `.so/.vst3/.clap`, state chunks, GUI open/resize |
| `SB-2` | Audio data | POSIX shared memory (`shm_open` + `mmap`) with float32 multichannel buffers and the block's MIDI/parameter events |
| `SB-3` | Sync | Lightweight semaphores / futex with safety timeout: if a plugin freezes or crashes, the engine auto-bypasses the slot without stopping playback |

v0.1 ships only the IPC skeleton (M4); full sandboxing is post-0.1.

---

## 10. AI layer

Detailed in [docs/AI_LAYER.md](docs/AI_LAYER.md).

### 10.1 Layer 1 — Control & Compositional (embedded MCP server)

| ID | Requirement |
|----|-------------|
| `AI-1` | MCP server compliant with JSON-RPC 2.0, on a dedicated service thread |
| `AI-2` | Transports: stdio, local Unix socket, local HTTP SSE (loopback only); plus an internal client |
| `AI-3` | Every mutation goes through the `CommandBus` (thread safety + undo/redo for every AI action) |
| `AI-4` | The server can be disabled in settings |

#### Resources (read-only)

| URI | Content |
|-----|---------|
| `baccan://project/summary` | BPM, time signature, length, track list (Audio, Instrument, Aux), transport state |
| `baccan://tracks/{track_id}` | Kind, clips, MIDI notes, strip parameters, active Sends, plugin chain |
| `baccan://plugins/{instance_id}/parameters` | All exposed parameters with id, name, normalized value and display string (e.g. `Cutoff: 1240 Hz`) |
| `baccan://mixer/routing` | Full Source → Sends (Pre/Post) → Aux → Master matrix and recent Peak/RMS levels in dBFS |

#### Tools

| Tool | Arguments |
|------|-----------|
| `transport_set_state` | `playing`, `bpm`, `position_beats` |
| `track_create` | `name`, `kind` (`instrument` \| `audio` \| `aux`), `color` |
| `clip_create_midi` | `track_id`, `start_beat`, `length_beats`, `notes_array` |
| `plugin_load` | `track_id`, `slot_role` (`instrument` \| `insert_fx`), `slot_index`, `plugin_id`, `replace` (needed to swap an effect) |
| `plugin_set_param` | `instance_id`, `param_id`, `normalized_value` |
| `mixer_set_strip` | `track_id`, `gain_db`, `pan`, `mute`, `solo` |
| `send_set_routing` | `source_track_id`, `aux_track_id`, `enabled`, `gain_db`, `pre_fader` |

`AI-5` — Built-in devices are addressable by `plugin_id` (e.g. `builtin.basic_synth`).

### 10.2 DSP helpers

`AI-6` — `AiDspWorkerPool` offers model-free analysis through MCP (audio-to-MIDI, a split into frequency bands, level and equalizer suggestions). Results reach the project through the `CommandBus`, with no impact on the RT thread. No model runs inside the application ([D-027](docs/DECISIONS.md#d-027--no-generative-ai-inside-the-application-unreleased)).

---

## 11. Extension SDK

Detailed in [docs/EXTENSION_SDK.md](docs/EXTENSION_SDK.md).

| ID | Requirement |
|----|-------------|
| `EX-1` | Extensions are `.so` files in `~/.config/baccan-studio/extensions/`, loaded by `ExtensionManager` |
| `EX-2` | Each exports `baccan_extension_init(const BaccanHostApi*)` and `baccan_extension_shutdown(void)` |
| `EX-3` | `dispatch_json_command` shares the command engine with MCP — extensions get the same safe primitives (tracks, Sends, MIDI, mixer, plugins) |
| `EX-4` | Extensions run on the UI thread, never on the audio thread |
| `EX-5` | An example extension `hello_baccan_ext.so` registers a custom panel |

```c
#define BACCAN_EXT_API_VERSION 1

typedef struct BaccanHostApi {
    uint32_t api_version;
    void (*register_action)(const char* action_id, const char* label,
                            void (*callback)(void* user_data), void* user_data);
    void (*register_custom_panel)(const char* panel_id, const char* title,
                                  void (*render_cb)(void* imgui_ctx, void* user_data),
                                  void* user_data);
    bool (*dispatch_json_command)(const char* json_cmd, char* response_buf, size_t buf_size);
} BaccanHostApi;

bool baccan_extension_init(const BaccanHostApi* host);
void baccan_extension_shutdown(void);
```

---

## 12. Persistence

| ID | Requirement |
|----|-------------|
| `PS-1` | Projects are saved as `.baccan` files: a ZIP container whose `project.json` (nlohmann/json) has `"format": "baccan-project"` and a mandatory `format_version`; text projects (`.baccan.json`) are still read |
| `PS-2` | Save → load round-trip MUST be lossless |
| `PS-3` | A `.baccan` file embeds the audio of every clip (ZIP container, D-014); text projects reference audio by path (relative to the project folder when possible) |
| `PS-4` | Plugin state is stored as base64 blobs |
| `PS-5` | UI layout (docked/detached panels, geometry) is persisted per user in `~/.config/baccan-studio/` |
| `PS-6` | Offline render to WAV (added for First Playable, [D-008](docs/DECISIONS.md#d-008--first-playable-gate-built-in-devices-and-wav-export)) |

Draft schema: [docs/PROJECT_FORMAT.md](docs/PROJECT_FORMAT.md).

---

## 13. Quality & verification

| ID | Requirement |
|----|-------------|
| `QA-1` | Each milestone ends with a clean build and green tests before the next starts |
| `QA-2` | `SpscQueue` has dedicated concurrency unit tests |
| `QA-3` | RT thread allocation-freedom is verified (malloc hooks in debug and/or RealtimeSanitizer) |
| `QA-4` | Project round-trip has an automated test |
| `QA-5` | MCP is validated end-to-end by `tools/test_mcp_client.py` |
| `QA-6` | CI builds and tests on every push to `main` and on PRs |

---

## 14. Glossary

| Term | Meaning |
|------|---------|
| **Source Track** | Audio Track or Instrument Track — produces signal |
| **Aux / Return Track** | Track fed only by Sends, used for parallel effects |
| **Channel Strip** | Mixer representation of a track (1:1) |
| **Send** | Pre/Post-fader tap from a Source Track to an Aux Track |
| **Detached** | A panel living in its own OS window instead of the main dockspace |
| **Graveyard** | Queue of objects removed from the RT graph, destroyed off the RT thread |
| **Execution plan** | Immutable, pre-allocated description of the DSP graph, swapped atomically |
| **First Playable** | The post-M3 build that can produce a short song with built-in devices only |
