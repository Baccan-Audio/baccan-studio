# Development progress log (hand-off)

> **Purpose:** let any developer or AI agent resume work in a new session without prior context.
> Update this file at every step (start of a task, decisions, end of a task, before committing).
> Rules for agents: [AGENTS.md](../AGENTS.md). Plan: [ROADMAP.md](../ROADMAP.md).

## Current state (keep at the top, overwrite as you go)

- **Released:** `v0.4.0-alpha.2` (M22 everyday editing; local tag until pushed). Before it: `v0.4.0-alpha.1` (M21). Before it: `v0.3.0-alpha.8` (M19 native Wayland). **Not yet pushed:** `main` and tag `v0.3.0-alpha.8` are local only (M19 issue not yet closed).
- **Release goal:** `v0.3.0` = first publishable release = milestones **M14 → M20** (see ROADMAP).
- **Current milestone:** **M25 musical structure** (`v0.4.0-alpha.6`), stage 1 (tempo map) done, stages 2-5 open (see ROADMAP). M24 is released as `v0.4.0-alpha.5`. Next candidates: mixer depth (bus/group tracks, sidechain, plugin delay compensation, freeze/stems) and musical structure (tempo map, automation editor), see `docs/FEATURE_AUDIT.md`. `v0.3.0` (M14–M20) is tagged on the `release/0.3.0` branch (commit 847bc5b plus the final version string); `main` continues with 0.4.0-alpha.
- **Current task:** see "Log" below (last entry).
- **Next tasks:** M20 release readiness (see ROADMAP; includes the optional yabridge installer step, D-011).

## How to build, test, run

```bash
cmake --preset release && cmake --build build/release -j$(nproc)   # also: debug, asan
ctest --test-dir build/release -j8                                  # all tests must pass
./run.sh                                                            # GUI (prefers PipeWire libjack)
./build/release/baccan-studio --help                                # CLI options
```

Useful verification tricks (no mouse needed):

- Separate instance that does not touch the user's session:
  `--config-dir=/tmp/x --mcp-socket=/tmp/x/mcp.sock`
- Screenshots: `--frames=120 --screenshot=/tmp/x/shot.bmp` (+ `--settings=SECTION` to open a
  Settings page); works with Vulkan and OpenGL.
- Drive the app through MCP: `python3 tools/baccan_ctl.py --socket /tmp/x/mcp.sock status`, or
  `McpClient` from `tools/baccan_ctl.py` in a Python snippet (`call_tool`, `read_resource`).
- Engine telemetry (backend, rate, buffer, CPU, xruns): `baccan://project/summary` → `engine`.
- Crashes: run under `gdb -batch -ex run -ex 'thread apply all bt 15' --args …`; memory bugs:
  `cmake --build build/asan --target baccan-studio` (the `baccan-plugin-worker` target does not
  link under the asan preset: UBSan vptr vs `-fno-rtti`, pre-existing).
- Careful with `pkill -f PATTERN`: it also matches your own shell command line. Kill by PID.

## Architecture pointers (most edited files)

| Area | Files |
|------|-------|
| App shell, menus, frame loop, settings apply | `src/ui/app_shell.cpp` |
| Renderer (Vulkan / OpenGL) | `src/ui/renderer*.{hpp,cpp}` |
| Settings window / model | `src/ui/settings_window.*`, `src/core/app_settings.*` |
| Timeline / Piano roll / Mixer | `src/ui/panels/*.cpp` |
| Project model, undo/redo | `src/core/project_model.*`, `src/core/command_bus.*`, `src/core/project_io.cpp` |
| Audio engine (JACK/PipeWire), graph | `src/audio/audio_engine.*`, `src/audio/audio_graph.*` |
| Plugins (CLAP/VST3/yabridge/Wine) | `src/plugins/*` |
| MCP server (+ HTTP) | `src/ai/mcp_server.cpp`, `src/ai/mcp_http.cpp` |
| FL Studio import | `src/core/flp_reader.*`, `src/core/flp_import.*` |
| CLI | `tools/baccan_ctl.py` |

Invariants that bit us before (read before touching those areas):

- MCP requests run on the **UI thread** (`McpServer::pump_main_thread_requests`); never mutate
  `ProjectModel` from another thread. Side effects that stop MCP transports must be deferred.
- `PanelHost` keeps references into `AppSettings::panels` → never replace that map wholesale.
- Iterating `engine.graph().strips()` while issuing CommandBus edits invalidates iterators
  (`MixerView` snapshots pointers).
- VST3: host context must outlive plugin objects; pass the plugin's real bus layout; never call
  `createView()` / `getParamStringByValue()` per UI frame (IPC to Wine with yabridge).

## Log (newest last)

- 2026-11-19 — M12 Settings, FLP import, MCP HTTP, VST3/yabridge fixes → `v0.3.0-alpha.1`.
- 2026-11-19 — M13 Vulkan renderer (+ OpenGL fallback, D-010) → `v0.3.0-alpha.2`.
- 2026-11-19 — ROADMAP: v0.3.0 release plan M14–M20 (added M17 multi-source recording and M20
  release readiness: file dialogs, recent projects, autosave, packaging, user docs). Started M14.
- 2026-11-19 — M14 step 1 done: `MarkerModel` + `ProjectModel::markers` (sorted by beat), CommandBus
  `add_marker / update_marker(coalesce) / delete_marker`, `.baccan.json` "markers" array, tests
  `[m14]`. Next: Timeline ruler UI (marker lane, loop strip, time strip), shortcuts, transport
  bar loop button, MCP/CLI, FLP time markers.
- 2026-11-19 — M14 done → `v0.3.0-alpha.3`: ruler with marker lane + loop strip + time strip
  (`TimelineView::handle_ruler`, `draw_ruler_popups`), global shortcuts in `AppShell::draw_frame`
  (Ctrl+L, Ctrl+M, Ctrl+←/→), transport *Loop* button, MCP/CLI tools, FLP markers (event 148/205).
  Gotcha found while testing: if a test config has `mcp.enabled=false`, `baccan_ctl.McpClient`
  silently spawns a headless instance instead of failing — check the socket file exists first.
- 2026-11-19 — M15 step 1 done: async VST3 instantiation (`AudioGraph::sync_slot`, loader
  threads, `poll_async_loads()` called each UI frame via `AudioEngine::poll_async_loads`; slots
  show "Loading..."), pre-activation on the loader thread + idempotent `Vst3Host::activate`,
  `has_gui` hint from the scan cache, thread-safe `PluginEventLoop`. Nexus: `plugin_load` 1230 ms
  → 4 ms, worst UI round-trip during load 4 ms, 0 xruns. CLAP stays synchronous (spec).
  Next M15 steps: UI frame profiling (many tracks/clips), idle frame cap, CPU/xrun in transport bar.
- 2026-11-19 — M15 done → `v0.3.0-alpha.4`: idle throttling `AppShell::Impl::throttle_wait_ms()`
  (+ `McpServer::set_wake_callback` → `SDL_EVENT_USER`), setting `idle_power_saving`. Measured UI
  frame cost ~0.4 ms CPU on big FLP imports (no hotspot). Started M16.
- 2026-11-19 — M16 step 1: FL automation clips → Automation Lanes. Format: automation points in
  event 234 (17-byte header, u32 count, 24-byte points: f64 delta-beats, f64 value, f32 tension),
  links in event 227 (u16@2 source channel, u16@8 parameter, u16@10 destination; see
  `flp::RemoteController`). Channel/insert volume & pan → StripGain/StripPan lanes; master, tempo,
  plugin params reported. Next: MP3/OGG/FLAC decoding, time-stretch/pitch, track names/colours.
- 2026-11-19 — M16 step 2: MP3/FLAC/Ogg Vorbis decoding (`core::load_audio_file`,
  `is_supported_audio_file`; dr_mp3/dr_flac/stb_vorbis via FetchContent pinned commits, compiled in
  `cmake/audio_decoders_impl.c` outside -Werror). Used by project load, FLP import, Browser, Timeline
  drop, MCP. Fixtures in `tests/data/` (generated with ffmpeg/soundfile).
- 2026-11-19 — M16 step 3: audio clip `playback_rate` + `preserve_pitch` (`core/audio_stretch.*`:
  WSOLA `time_stretch`, cached `playable_audio_buffer`, `clip_read_params` used by the engine and
  the Timeline waveform; varispeed in `AudioGraph`). FLP: rate learned from the item ms window
  (pre-pass per channel), stretch mode from event 215 @108, Sampler root note (event 135) →
  per-note transposition (varispeed) of sampler one-shots. Next: track names/mute, pattern colours.
- 2026-11-19 — M16 done → `v0.3.0-alpha.5`: playlist tracks (238/239), naming rule for generic
  channel names, disabled tracks skipped. Note: one unexplained single ctest failure was seen once
  right after a build (test #50, passes in isolation and in 15 consecutive full runs) — watch for flakes.
- 2026-11-19 — M17 step 1 (engine): 8 mono inputs `in_1..in_8` (`AudioEngine::kMaxInputs`,
  `process_block_inputs`), per-input peak meters, multi-target capture (`begin_recording(targets)`,
  `stop_recording()` → one take per track; legacy single-track API kept), engine count-in
  (`EngineCommand::make_count_in`, capture starts when it ends), input monitoring
  (`TrackModel::input`, `CommandBus::set_track_input`, `AudioGraph::mix_monitor_inputs_rt`).
  Test flakes fixed: live JACK test waits for audible output (PipeWire quantum can be 64), HTTP
  tests use ephemeral ports (`start_http_server(0)`). Next: recording session helper shared by UI
  and MCP, punch, recordings next to the project, UI (inputs/monitor/meters, count-in/punch).
- 2026-11-19 — M17 done → `v0.3.0-alpha.6`: `audio::RecordingSession` + `start_recording` /
  `stop_recording_and_commit` shared by `TransportBar` and MCP (`transport_record`, `track_arm`,
  `track_set_input`); Mixer input row (input combo, R, IN, meter); Settings → Audio 8 inputs
  (`audio.input_ports` keeps empty placeholders); docs/RECORDING.md. Verified with a real mic.
- 2026-11-19 — Fix after tagging alpha.6 (tag moved to the fix commit): debug-only
  format-truncation error, recording capture queue 4x + dropped-frame counter (the session test
  overflowed the queue by pushing blocks faster than real time). Lesson: gate commit/tag on the
  exit status of build + ctest (`set -e` style), not on printed output.
- 2026-11-19 — M18 done → `v0.3.0-alpha.7`: `AlsaBackend` (`src/audio/alsa_backend.*`),
  `AudioEngine::Backend::{Auto,Jack,Alsa}`, Settings → Audio backend + ALSA device/period
  selectors, ALSA sequencer MIDI, test `[m18]` (0 RT allocs on `default`).
  **Hand-off point:** clean tree on `main`, pushed with tag `v0.3.0-alpha.7`.
  Remaining for `v0.3.0`:
  - **M19 (Native Wayland):** test `video_driver=wayland` with Vulkan & OpenGL, detached panels,
    and verify XWayland plugin windows; document caveats; keep X11/XWayland default until solid.
  - **M20 (Release readiness):** New/Open/Save/Save As dialogs, recent projects, unsaved prompt,
    autosave/crash recovery, Export WAV dialog, window title with modified flag, Help shortcuts,
    AppImage/Flatpak packaging + `.desktop`/icon/MIME, user docs, CI workflow (issue #12), tag `v0.3.0`.
- 2026-11-20 — Nexus (yabridge/Wine) mouse offset investigated: not fixable host-side; Wine ≥ 9.22 + yabridge 5.1.1 on XWayland. Fixed locally by building yabridge master `7529c2d` (PR #462); backup of 5.1.1 in `~/.local/share/yabridge.bak-5.1.1`. Documented in D-011 and PLUGIN_HOSTING.md; ROADMAP M19/M20 updated (optional installer step, no `SDL_GetWindowID()` XID fallback under Wayland). Tip: XTest does not move the pointer on XWayland; use `/dev/uinput` for real pointer tests. Next: M19.
- 2026-11-20 — M19 done → `v0.3.0-alpha.8`: native Wayland verified (Vulkan + OpenGL); ImGui SDL3 backend has no viewports on Wayland, so detached panels float inside the main window (`PanelHost::supports_os_windows`); plugin editors get an XWayland host window created via runtime-loaded libX11 (`PluginWindowManager::poll_x11_events`), refusing to open without XWayland. Verified with Nexus (open/click/close) under `SDL_VIDEODRIVER=wayland`. Test tricks: real pointer events via `/dev/uinput` (XTest does not move the pointer on XWayland), window capture via XGetImage.
  Remaining for `v0.3.0` = **M20** only.
- 2026-11-20 — M20 implemented: `core/project_session.*` (names, recents, autosave pairs `autosave-<pid>.*`), `CommandBus::revision()` (modified flag), `ui/project_workflow.*` (File menu, unsaved prompt, Save As, recovery, Export dialog, autosave timer), `AudioEngine::render_to_wav` + `WavBitDepth`, Help menu, packaging (`packaging/`, `docs/PACKAGING.md`), `docs/USER_GUIDE.md`, yabridge installer script. Verified in the real app with a mouse via `/dev/uinput` and window grabs (see ROADMAP M20 for the list). Gotchas: SDL3 on X11 does not update `_NET_WM_NAME` when the title contains multibyte characters (use ASCII in the title); XTest does not move the pointer under XWayland. Also verified: closing a retired device's open plugin editor (undo of a plugin load while Nexus' editor is open: `PluginWindowManager::close_orphans` + `AudioGraph::retire_device` detaches the GUI first), non-ASCII project names in the title (`ui/window_title.*` writes `_NET_WM_NAME` itself), a broken `.baccan.json` passed positionally starts the app with an error banner. Not done: Flatpak build, CI run, driving the native SDL file dialogs (Save As / Export file choosers) automatically; the AppImage built here links against this machine's glibc, distribute only the CI-built (ubuntu-24.04) artifact.
- 2026-11-20 — Project file type `.baccan` (D-013): `kProjectExtension`/`kLegacyProjectExtension`, `is_legacy_project_file`, `"format": "baccan-project"` in `project_io` (rejects other values, accepts none), dialog filters `baccan;json`, legacy Save → Save As, MIME globs for both, demo renamed. Next idea: ZIP container (same extension) for self-contained projects.
- 2026-11-20 — M21 done → `v0.4.0-alpha.1`: `core/zip_archive.*` (own ZIP reader/writer, zip64, streaming, zlib), `core/asset_cache.*` (cache root, content-addressed assets, per-project work dir, GC), `core/project_container.cpp` (container save/load), `core/audio_codecs.*` (FFmpeg decode + FLAC/Ogg/Opus/MP3/AAC encode), `.baccan` = container by default (text still readable, sniffed by magic), recordings of container projects go to the work dir, autosave writes text. Gotchas: FFmpeg dev packages must be the system ones (pkg-config libdir /usr/lib/...; Linuxbrew has its own ffmpeg on PATH); `ProjectModel::source_dir` (not serialized) lets a container save find relative audio of old text projects; AppImage grows to ~65 MB with FFmpeg and its codec libraries.
- 2026-11-20 — M22 done → `v0.4.0-alpha.2`: `core/command_bus_edit.cpp` (split/trim/duplicate/paste/rename/params/quantize, track move/duplicate/colour), `ClipModel::gain_db/fade_*` applied in `AudioGraph` mix loop (shared by live and offline), `NoteEventType::PitchBend/ControlChange` + `AudioEngine::midi_message_to_command`, BasicSynth bend/mod/sustain, CLAP MIDI events (VST3 skips them), MIDI capture (`begin_midi_capture`, `recording_session.cpp`), `core/user_presets.*` + `audio/device_presets.*`, timeline/piano roll/device panel UI, MCP tools + `baccan_ctl.py`. Gotchas: right-click on a clip no longer deletes; plugin state buffer is 16 MiB; timeline fade handles and context menus were checked by screenshot only (the real mouse interferes with uinput).
- 2026-11-23 — M23 implemented (release checks pending): `core/param_text.*` + `widgets::value_context_menu` (Reset / Type value on knobs, fader, pan, sends, BPM, clip sliders; plugin parsing via `AudioDevice::parse_param_text`), `MidiNote::bend_start/bend_end` + `NoteEventType::NoteTuning` (schedule staircase in `AudioGraph`, BasicSynth per-voice tuning, CLAP note expression, `baccan.synth` wrapper forwards MIDI + tuning), Piano Roll glide mode (`Ctrl+G`), `CommandBus::merge_clips/merge_track_clips` (+ UI, MCP, CLI). Submodules `baccan-synth` and `baccan-drums` have local commits that must be pushed BEFORE the pointer commit is pushed (fresh clones break otherwise). Test tools used: `/dev/uinput` pointer + `XGetImage` window grab (ctypes) under `SDL_VIDEODRIVER=x11`; a `kill -9` of a test instance leaves an autosave that shows the recovery dialog on the next start. Not verified by ear: glide on real instruments (only offline renders measured).
- 2026-11-23 — M24 stage 1 (Group tracks + output routing, D-016): `TrackCategory/TrackKind::Group`, `TrackModel::output_track_id` (JSON key `output` only when non-zero), `ProjectModel::can_route_to/sanitize_routing`, `CommandBus::set_track_output/group_tracks` (+ Group deletion reroutes children), `AudioGraph` plan with `routed`/`groups`/`group_sends` and RT mute/solo resolution over the routing tree, mixer *Out:* selector, timeline *+ Group* and track menu, MCP `track_set_output`/`track_group`, CLI `track output|group`. Tests `[m24]`. Next: stage 2 (sidechain) -- sources become waves, keep the cycle check shared with outputs/sends.
- 2026-11-23 — M24 stage 2 (sidechain): `DeviceInstanceModel::sidechain_track_id` (JSON `sidechain`), `ProjectModel::can_sidechain` (+ sanitize on load), `CommandBus::set_sidechain` (deleting the key clears it), `AudioDevice::supports_sidechain`, `ProcessContext::sidechain_l/r`, `ChannelStrip::set_sidechain` (atomic key pointers, wired in `sync_from_project`), `GraphPlan::source_wave_ends` (waves by key level; source buffers are now cleared at the END of `process_rt` because Groups / Aux / Master inserts may read them), Bus Compressor detector (submodule `baccan-fx`, must be pushed before the pointer), CLAP 2nd input port in `ClapHost` + `baccan-fx` wrapper, VST3 aux bus in `Vst3Host`, MCP `plugin_set_sidechain`, CLI `sidechain`, Device Rack *Key:* combo. Tests: dummy CLAP `tests/plugins/dummy_clap_sidechain.cpp`. Gotcha: `baccan-fx.clap` has an undefined `BasicSynth` symbol when dlopen'ed standalone (it only loads inside the app / pre-existing), so host tests use the dummy plugin. Next: stage 3 PDC.
- 2026-11-23 — M24 stage 3 (PDC): `AudioDevice::latency_samples/refresh_latency`, `ClapHost` (latency ext + host `changed`), `Vst3Host` (`getLatencySamples`, `restartComponent` flags), `audio/delay_line.hpp`, `GraphPlan` edge delays (`RoutedStrip::out_delay`, `ResolvedSend::delay`, `aux_out_delay`, `total_latency_samples`), `AudioGraph::delay_for_edge` (persistent lines keyed by `EdgeKey`, replaced ones retired via graveyard) and `poll_latency_changes()` (called each frame from `app_shell.cpp`), offline export renders `latency` extra frames and drops them, mixer *PDC* label, MCP `engine.pdc_latency_samples`. Tests `[pdc]` (the stale-audio test was mutation-checked: without `process_silence` it fails). Known limits: sidechain keys are not delay-compensated, live monitoring is delayed by the PDC amount, VST3 latency untested with a real plugin. Next: stage 4 (bounce / freeze / stems).
- 2026-11-23 — M24 stage 4 (bounce / freeze / stems): `audio/track_render.*` (`capture_tracks` = one offline pass with `StripCapture` taps on the strips, PDC undone per strip via `AudioGraph::output_latency_of`; `render_track_clip`, `freeze_track`, `bounce_track`, `export_stems`), `ChannelStrip::set_frozen/set_capture`, `TrackModel::frozen/frozen_clips` (JSON `frozen`, `frozen_clips`, same clip serializer), `CommandBus::freeze_track/unfreeze_track/bounce_track` + the freeze lock in `CommandBus::execute` (clips / instrument / inserts of a track frozen before and after are immutable; sidechain keys exempt), File ▸ Export Stems… (`ProjectWorkflow`, native folder dialog), Timeline track menu, MCP + CLI. Rendered files go to the recordings folder (float WAV). Verified live: stems before and after freezing differ by < 1e-6 (mix identical). Next: stage 5 (LUFS / spectrum panels), then the M24 acceptance run.
- 2026-11-23 — M24 stage 5 (loudness / spectrum): `core/loudness.*` (`LoudnessMeter`: K-weighting derived per sample rate and verified equal to the published 48 kHz coefficients, 100 ms steps, gating, LRA, true peak), `audio/master_analysis.*` (wait-free ring written by `AudioEngine::process_block_inputs`, `pump()` on the main thread each frame, radix-2 FFT spectrum), `ui/panels/loudness_panel.*` (docked as a tab next to the Mixer), MCP `baccan://master/loudness` + `loudness_reset`. Tests `[loudness]`. Gotcha: building / testing with `-j$(nproc)` (24) killed the machine once (OOM, exit 137); use `-j6`. Remaining for M24: acceptance run (release, debug, asan, no-FFmpeg, fresh clone), submodule `baccan-fx` push before `main`, tag `v0.4.0-alpha.5` only after asking.
- 2026-11-23 — M24 acceptance run done (release, debug, asan, no-FFmpeg, fresh clone all green). Waiting for the go-ahead to push `baccan-fx` + `main` and tag `v0.4.0-alpha.5`. Ko-fi link added (`.github/FUNDING.yml`, README).
- 2026-11-23 — M25 stage 1 (tempo map, D-017): `core/tempo_map.*` (immutable, analytic ramps, bars), `TransportModel::tempo_points/signature_points` (JSON written only when non-empty, normalised on load), `GraphPlan::tempo` (the audio thread converts with the active plan's map: `AudioGraph::rt_tempo_map()`, `Transport::advance(n, map)` and the `beat_position(map)` family; the map-less overloads use `Transport::ui_map_` and are main-thread only), exact MIDI frame offsets and real-time audio playback in `schedule_segment_rt`, metronome / count-in / MIDI capture / recording take placement, split / trim / merge through `TempoMap::base_beats_between`, `CommandBus::set/delete/move/update_tempo_point` + `set/delete_signature_point`, tempo strip in `timeline_view.cpp`, MCP / CLI. Verified: a render of the demo plus split / varispeed audio clips before and after the engine switch is bit-identical (max diff 0.0) -- keep that check (`/tmp` scripts are not in the repo: export_stems before / after) when touching scheduling again. `EngineCommand::make_bpm` is now a no-op (tempo travels in the plan). Next: stage 2 (MIDI import / export).
- 2026-11-23 — M25 stage 2 (MIDI files): `core/midi_file.*` (SMF reader with running status, FIFO note pairing, format 0 split by channel, bounds-checked and fuzzed; writer format 1 at 960 ppq; ramps exported as a 1/8-beat staircase), `CommandBus::import_midi` (one undo step), File ▸ Import / Export MIDI File (`ProjectWorkflow`), MCP `midi_import` / `midi_export`, CLI. Controllers / bend: stage 4. Next: stage 3 (automation editor + recording).
- 2026-11-23 — M25 stage 3 (automation): `AutomationTargetKind::SendGain` (model, JSON, engine, MCP), `CommandBus::set_edit_observer` / `notify_edit` (fader, pan, send level, device param + `mixer_set_strip`), `audio/automation_recorder.*` (passes per target, merged into the lane with `set_automation_lane_points` = one undo step, Touch ends 0.4 s after the last edit), engine lane override (`EngineCommand::AutomationOverride`, `AudioGraph::set_lane_override_rt`), *Target...* menu in `timeline_view.cpp`, *Auto* button in the transport bar, MCP `automation_record_mode`, CLI `record-automation`. Test-tool gotcha: the screen is now 3840x1080 (was 5120x1440): set `SW`/`SH` for `uitool.py` and grab the window with its real size. Next: stage 4 (CC / pitch-bend lanes).
- 2026-11-23 — M25 stage 4 (controller lanes): `ControllerKind/ControllerPoint/ControllerLane` + `ClipModel::controllers` (JSON `controllers` only when present, pitch bend `number` forced to 0 on load), `CommandBus::set_controller_lane/add/move/delete_controller_point`, split / trim / merge carry the curves (`split_controllers`), `AudioGraph` compiles lanes into the MIDI schedule (7-bit CC / 14-bit bend steps, at most every 1/64 beat) + `TrackSchedule::controller_resets` emitted with all-notes-off, SMF import (thinned) / export (staircase), Piano Roll lane menu + curve editing, MCP `midi_set_controller`, CLI `controller`. No new `NoteEventType` was added (submodules untouched). Next: stage 5 (MIDI learn).
- 2026-11-23 — M25 stage 5 (MIDI learn): `MidiMappingModel` / `ProjectModel::midi_mappings` (JSON `midi_mappings` only when present; removed with their track), `CommandBus::add/remove/clear_midi_mapping`, `AudioEngine::handle_midi_message_rt` queues bound / learning control changes (SPSC, per-CC channel bitmask table set by the main thread) instead of forwarding them to the instrument, `audio/midi_learn.*` (learn state, applies values through the bus with coalescing and the engine commands, 0.35 s pause ends an undo step), `ValueMenuHooks::menu_extra` + `ui/midi_learn_menu.hpp`, MCP tools + `baccan://midi/mappings`, CLI `midi-learn`. Not verified with real hardware: only injected CCs. Shared MCP helper `resolve_param_target` now serves `automation_set_lane` and the learn tools. Remaining for M25: acceptance run (release, debug, asan, no-FFmpeg, fresh clone), then ask before pushing / tagging `v0.4.0-alpha.6`.
- 2026-11-23 — M25 acceptance run done (release, debug, asan, no-FFmpeg, fresh clone green; baseline render still bit-identical). No submodule was touched in M25, so only `main` and the tag need pushing, after the user's go-ahead.

