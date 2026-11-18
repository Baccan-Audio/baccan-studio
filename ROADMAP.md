# Roadmap — Baccan Studio v0.1.0-alpha

> **Living document.** Update it in every PR that completes (or changes) an item.
> Each checkbox maps to a GitHub issue in the matching [milestone](https://github.com/daino-selvatico/baccan-studio/milestones).
> Update rules at the bottom of this file and in [CONTRIBUTING.md](CONTRIBUTING.md).

**Last updated:** 2026-11-18 · **Current milestone:** v0.1.0-alpha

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

## Post-0.1 backlog (out of scope for the alpha)

Items mentioned in the spec but **not** covered by M1–M5:

- [ ] Direct **ALSA** backend as hardware fallback
- [ ] Full **out-of-process** hosting (`baccan-plugin-worker` with shm + futex data plane, auto-bypass on freeze/crash) — M4 only ships the skeleton
- [ ] **AI Layer 2** — `AiDspWorkerPool` (stem separation, audio-to-MIDI, smart mixing via ONNX/Ollama)
- [ ] **Browser** view (files/samples/plugins)
- [ ] Audio recording from interface inputs
- [ ] Multi-core execution of graph Stage 1
- [x] Metronome (delivered early in M3/M4), [ ] advanced loop points
- [ ] Vulkan rendering backend ([D-002](docs/DECISIONS.md#d-002))
- [ ] Native Wayland support (no XWayland)
- [ ] Automation lanes
- [ ] Packaging (Flatpak / AppImage / AUR)

---

## How to update this file

1. Every PR that completes an item ticks it `[x]` **in the same PR** and closes the matching issue.
2. If an item changes scope, edit the text and log the reason in [docs/DECISIONS.md](docs/DECISIONS.md).
3. New items discovered during development: add them to the right milestone (and open an issue) or to the Backlog.
4. Bump the "Last updated" date and the status table at the top.
5. When a milestone closes: pre-release tag + [CHANGELOG](CHANGELOG.md) entry.
