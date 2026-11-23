# Changelog

All notable changes to this project are documented in this file.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/) and the project adheres to [Semantic Versioning](https://semver.org/).
Pre-releases follow the `v0.1.0-alpha.N` scheme (one per milestone, see [ROADMAP.md](ROADMAP.md)).

## [Unreleased]

## [0.4.0-alpha.6] - 2026-11-23

### Added (M25 — musical structure)

- **MIDI learn:** right-click a plugin knob, mixer fader, pan knob or send level, choose *MIDI learn* and move a hardware control; it is bound (saved in the project, undoable) and moves the parameter from then on, instead of reaching the instrument. *Forget MIDI mapping* unbinds. MCP `midi_learn_set` / `midi_learn_start` / `midi_learn_remove` / `midi_inject_cc`, resource `baccan://midi/mappings`, CLI `midi-learn`. Absolute controllers only (no relative encoders, no pick-up).
- **CC and pitch-bend lanes in MIDI clips:** the Piano Roll's bottom lane switches between note velocity, pitch bend, mod wheel, volume, pan, expression, sustain or any CC; draw and edit curves with the mouse. The curves play to every instrument (the built-in synth uses mod wheel, sustain and bend; CLAP / VST3 plugins get MIDI), are restored to rest when playback stops, survive split / trim / merge, and travel in MIDI files (dense controller streams are thinned on import). MCP `midi_set_controller`, CLI `controller`. Aftertouch is not included.
- **Automation editor and recording:** *Target…* in the automation lane header lists every automatable parameter (volume, pan, **send levels**, every instrument and effect knob) instead of cycling through three; remove lanes from the same menu. The *Auto* button in the transport bar records fader, pan, send and plugin-knob moves while playing (*Write* until Stop, *Touch* while you hold a control), as one undo step, with the lane suspended while it is being written. MCP `automation_record_mode`; `automation_set_lane` accepts `send_gain`; tools such as `mixer_set_strip` and `plugin_set_param` are recorded too.
- **MIDI file import / export:** *File ▸ Import MIDI File…* / *Export MIDI File…* for Standard MIDI Files (format 0 and 1): notes, tempo changes and time signatures; MCP `midi_import` / `midi_export`, CLI `midi-import` / `midi-export`. The reader never reads past the data (fuzzed). Controllers, pitch bend and glide are not part of it yet (stage 4 adds controllers and bend).
- **Tempo map and time-signature changes:** a tempo strip at the top of the Timeline ruler (double-click to add, drag, right-click for value / ramp / time signature), the engine, the metronome, recording and export all follow it; linear tempo ramps; bars follow signature changes (3/4, 6/8, 7/8, …). Audio clips play at their natural speed across tempo changes (split / trim / merge keep working across a change). Files without changes are unchanged. MCP `tempo_set_point` / `tempo_delete_point` / `tempo_move_point` / `signature_set` / `signature_delete`, CLI `tempo`. See D-017.

### Changed

- A beat is a quarter note and a bar is `numerator * 4 / denominator` beats (the ruler used to count `numerator` beats whatever the denominator); no stored project is affected. The transport bar's BPM field edits the tempo at beat 0.

## [0.4.0-alpha.5] - 2026-11-23

### Added (M24 — mixing depth)

- **Loudness and spectrum:** a *Loudness* panel (tab next to the Mixer) with momentary, short-term and gated integrated LUFS (ITU-R BS.1770-4 / EBU R 128), loudness range, sample and true peak (4x oversampled), a history graph and a 64-band spectrum of the Master output. The audio thread only copies blocks into a wait-free ring. Checked against EBU Tech 3341 / 3342 style signals and the published K-weighting coefficients. MCP resource `baccan://master/loudness`, tool `loudness_reset`.

- **Freeze, bounce and stems:** *Freeze track* (track menu) renders the track after its instrument and effects and plays the audio instead, bypassing them to save CPU; clips and devices are locked until *Unfreeze track*; a frozen mix is identical to the live one. *Bounce to new audio track* renders into an editable clip on a new track and mutes the original. *File ▸ Export Stems…* writes one aligned file per Source / Group / Aux track plus the master mix. MCP `track_freeze` / `track_unfreeze` / `track_bounce` / `export_stems`, CLI `track freeze|unfreeze|bounce`, `export-stems`.

- **Plugin delay compensation:** plugins report their latency (CLAP latency extension, VST3 `getLatencySamples`; re-read when the plugin announces a change) and the engine delays every shorter parallel path (tracks, Groups, sends, Aux returns) so everything stays in time. The Master strip shows the resulting *PDC* delay (`engine.pdc_latency_samples` in `baccan://project/summary`); exports are aligned to the timeline. Not compensated: sidechain keys and live input monitoring.

- **Sidechain:** an effect insert can be keyed from another Source track (*Key:* in the Device Rack header; MCP `plugin_set_sidechain`, CLI `sidechain`). The Baccan Bus Compressor listens to the key; CLAP plugins with a second non-main input port and VST3 plugins with an auxiliary input bus receive it too (VST3 not verified with a real plugin). The key is the track's signal before its fader; Source tracks are processed in dependency waves (still parallel inside a wave, bit-identical); keying loops are rejected. Not available for out-of-process (sandboxed) hosting or extensions yet.

- **Group (bus) tracks and output routing:** *+ Group* in the Timeline; every Source or Group strip can send its output to the Master or to a Group (*Out:* on the mixer strip, *Output ▸* and *Group into new bus* in the track menu). Groups have inserts, fader, pan, mute/solo and sends of their own, can nest, and run in dependency order; muting a Group silences everything routed through it, soloing one plays all its tracks. Deleting a Group reroutes its tracks in the same undo step. MCP `track_create kind=group`, `track_set_output`, `track_group`, CLI `track output` / `track group`. See D-016.

## [0.4.0-alpha.4] - 2026-11-23

### Added (M23 — expressive editing)

- **Glide notes:** slant a note in the Piano Roll (*Glide* button / `Ctrl+G`, drag the left or right half; double-click flattens) and its pitch slides in a straight line, without recording pitch-bend events or automation. Each note is tuned on its own, so chords stay in tune. Played by the built-in synth and CLAP instruments with note-expression tuning; saved in the project, kept by split / trim / merge, identical in export. MCP `midi_set_glide`, CLI `glide`.
- **Reset / Type value:** right-click any knob, mixer fader, pan, send, BPM or clip gain/fade slider for *Reset to default* and *Type value…* ("1.2 kHz", "-6 dB", "30% L", enum names); plugins parse the text themselves (VST3 / CLAP), built-in devices through an inverse search of their display. Each is its own undo step.
- **Merge clips:** `Ctrl+J` and *Merge all clips* in the track menu. MIDI clips become one (a note cut by a split is healed); audio clips that continue each other are rejoined seamlessly. MCP `clip_merge` / `track_merge_clips`, CLI `clip merge|merge-all`.

### Changed

- The `baccan.synth` CLAP plugin now also receives pitch bend, mod wheel and sustain from the host (it ignored them before).

### Known limits

- Glide is not played by VST3 plugins yet, and CLAP plugins need note-expression tuning support. Merging audio clips from different sources is refused (no bounce yet).

## [0.4.0-alpha.3] - 2026-11-22

Note: the tags `v0.4.0-alpha.1` and `v0.4.0-alpha.2` reference an older `baccan-drums` submodule commit and do not build from a clean clone (the fix is in this release): use `v0.4.0-alpha.3` or later.

### Added

- **VST3 controllers:** pitch bend, mod wheel, sustain and the other MIDI controllers reach VST3 plugins (including Windows plugins through yabridge, e.g. reFX Nexus) through `IMidiMapping`; untrusted mappings (ids that are not parameters, shared ids) are ignored.

### Changed

- VST3 parameters flagged hidden are no longer listed (they stay valid MIDI mapping targets).

## [0.4.0-alpha.2] - 2026-11-20

### Added (M22 — everyday editing)

- **Clip editing:** split (`Ctrl+B`, clip menu), copy / cut / paste / duplicate (`Ctrl+C/X/V/D`), rename, trim from the left edge, audio clip **gain and fades** (handles on the clip, sliders in its menu; applied identically in playback and export). Right-click on a clip now opens a menu instead of deleting it. MIDI notes crossing a split are cut on the left and continue in the right clip.
- **Tracks:** move up / down, duplicate (instrument, effects with state, clips, automation, sends), colour. The leftover "+ Audio Clip" demo-tone button is gone.
- **Piano Roll:** *Quantize* (button, `Ctrl+U`; `Shift`+click = half way) on the selected notes or all notes.
- **MIDI performance input:** pitch bend (±2 semitones), mod wheel (vibrato) and sustain pedal in the built-in synth; CLAP plugins receive them as MIDI events (VST3 notes only, documented).
- **MIDI recording:** arm an Instrument track and press Rec: the played notes become a MIDI clip (count-in and punch aware, one undo step).
- **User presets for every plugin** (built-in and third-party; plugin state included) in the Presets… menu, shared between projects (`~/.local/share/baccan-studio/presets`).
- **MCP / CLI for all of it:** `clip_split`, `clip_duplicate`, `clip_paste`, `clip_rename`, `clip_trim_start`, `clip_set_audio_params`, `midi_quantize`, `track_move`, `track_duplicate`, `track_set_color`, `plugin_list_presets`, `plugin_save_preset`, `plugin_delete_preset`; `baccan_ctl.py clip|track|quantize|preset`.

### Fixed

- Plugin state capture used a fixed 64 KB buffer, so a larger state (sample-based synths) would have been dropped when saving; the buffer is now 16 MiB, reused per thread. Not reproduced with reFX Nexus, whose state is only ~1.7 KB.
- `create_midi_clip` with explicit note ids no longer lets later notes reuse them.

## [0.4.0-alpha.1] - 2026-11-20

### Added (M21 — containers & codecs)

- **`.baccan` is now a self-contained container** (D-014): a ZIP archive with `project.json` and the audio of every clip (original bytes, streamed, zip64-capable), so one file holds the whole project. Text projects (`.baccan.json` and the M20 text `.baccan`) still open; the variant is detected from the first bytes. Opening extracts the audio into a content-addressed cache (`~/.cache/baccan-studio/assets`, garbage-collected after 30 days); recordings of container projects go to a per-project working directory and are embedded at save time; autosave stays light (text form).
- **FFmpeg audio layer:** import of AAC / M4A, ALAC, Opus, WMA, AIFF, WavPack, APE, AC-3 and the audio track of MP4 / MKV / WebM files (the format is probed from the content), used by the Browser, drag and drop, FLP import and MCP; **export** to FLAC, Ogg Vorbis, Opus, MP3 and AAC (bit-rate slider, sample-rate limits handled by resampling, formats greyed out when the encoder is missing) next to WAV 16 / 24 / 32-bit float. `--export-wav=FILE` picks the format from the extension. `-DBACCAN_WITH_FFMPEG=OFF` builds without FFmpeg.
- `File → Export Audio…` replaces *Export WAV…*; `AudioEngine::render_to_wav` takes an `AudioExportFormat`.

## [0.3.0] - 2026-11-20

First publishable release: milestones M14–M20 (loop and markers, performance, FLP import, multi-source recording, direct ALSA, native Wayland, project workflow, packaging). Known limits: the CI has not run yet, the Flatpak manifest is untested, and the native file dialogs of Save As / Export were not driven automatically.

### Added (M20 — release readiness)

- **Project workflow:** File → New (empty song with one instrument track), New Demo Song, Open…, Open Recent, Save, Save As… with native file dialogs; the window title shows the project name and `*` for unsaved changes; New / Open / Quit ask *Save / Don't save / Cancel*; `baccan-studio song.baccan.json` opens a project.
- **Crash recovery:** autosave every 2 minutes while the project has unsaved changes (not while playing or recording); the next start offers *Recover / Discard / Ask later*. Settings → Interface → Autosave.
- **Export WAV dialog:** whole project or loop region, 44.1 / 48 / 88.2 / 96 kHz, 16-bit, 24-bit or 32-bit float (`AudioEngine::render_to_wav`).
- **Help menu:** User Guide (F1), Keyboard Shortcuts, About.
- **Documentation:** [docs/USER_GUIDE.md](docs/USER_GUIDE.md) and [docs/PACKAGING.md](docs/PACKAGING.md).
- **Packaging:** `cmake --install` rules, `.desktop` file, icon, MIME type `application/x-baccan-project`, AppStream metadata; `packaging/appimage/build-appimage.sh` (AppImage built and smoke-tested); experimental Flatpak manifest (never built); tag-triggered release workflow and packaging lint in CI (not run yet).
- **Optional yabridge installer** (`packaging/yabridge/install_yabridge.sh`): builds a pinned yabridge commit from source with backup/restore and no `sudo`, needed with Wine ≥ 9.22 until a release after 5.1.1 (decision D-011).

### Changed

- **Own project file type `.baccan`** (decision D-013): projects are saved as `*.baccan` (still readable JSON text, now with `"format": "baccan-project"`). `.bsp` was rejected because it is the extension of Quake/Half-Life maps. Old `*.baccan.json` projects open as before; *Save* on one opens *Save As…* with the new name and leaves the old file untouched. The demo project is now `assets/demo/first_playable_demo.baccan`; the MIME type covers both globs.
- Plugin editor windows of a device that is retired (project change, track removal, plugin swap) are closed instead of keeping a dangling pointer; the window title is also written as `_NET_WM_NAME` on X11 so project names such as "città" update correctly.
- The window reports the application ID `io.github.Baccan_Audio.BaccanStudio` (Wayland `app_id`).
- Version string has no `-` suffix when `BACCAN_VERSION_SUFFIX` is empty (final releases).

## [0.3.0-alpha.8] - 2026-11-20

### Added

- **Native Wayland (M19):** `video_driver = wayland` verified with the Vulkan and OpenGL renderers. Panels that cannot be detached as OS windows (ImGui SDL3 backend has no viewports on Wayland) become floating windows inside the main window (*Float*). Plugin editors are hosted in X11 windows created on XWayland, so CLAP/VST3 and yabridge/Wine editors keep working; without XWayland they refuse to open instead of receiving a bogus parent id. See [docs/UI_WINDOWING.md](docs/UI_WINDOWING.md).

### Documentation

- Wine 10 + yabridge 5.1.1 mouse offset on XWayland (reFX Nexus): cause, fix (yabridge master containing PR #462) and build recipe in [docs/PLUGIN_HOSTING.md](docs/PLUGIN_HOSTING.md); decision D-011. Optional yabridge installer step added to M20.

## [0.3.0-alpha.7] - 2026-11-19

### Added

- **Direct ALSA backend (M18):** PCM playback and capture (`libasound`, float/S32/S16, up to 8 capture channels) plus ALSA sequencer MIDI input (`src/audio/alsa_backend.*`). Used automatically when no JACK/PipeWire server answers, or selectable in Settings → Audio (`auto` / `jack` / `alsa`) with device, rate, period size and period count controls.

## [0.3.0-alpha.6] - 2026-11-19

### Added

- **Multi-source recording (M17):** 8 mono engine inputs (`in_1..in_8`, mapped in Settings → Audio); per-track input (mono / stereo pair), record arm, input monitoring and input meter in the Mixer; record every armed Audio track simultaneously; engine count-in (**Count**) and punch in/out on the loop region (**Punch**); takes saved as WAV in `<project> Recordings/`. MCP `track_arm`, `track_set_input`, `transport_record`; CLI `baccan_ctl.py arm|input|record`. See [docs/RECORDING.md](docs/RECORDING.md).

### Fixed

- Recording: capture queue enlarged (~5.5 s of slack) and dropped frames are counted and reported (transport bar, MCP `transport_record`) instead of being lost silently.
- Flaky tests: the live-audio test now waits for audible output (PipeWire quanta can be 64 frames); MCP HTTP tests bind ephemeral ports (`start_http_server(0)`).

## [0.3.0-alpha.5] - 2026-11-19

### Added

- **FL Studio import, part 2 (M16):** automation clips → Automation Lanes (channel / insert volume and pan); FL tempo-stretched audio clips keep their timing (`playback_rate` from the item window, WSOLA time-stretch or varispeed); Sampler notes transposed per key; playlist track names and disabled tracks.
- **MP3 / FLAC / Ogg Vorbis** samples everywhere (projects, Browser, Timeline drop, MCP `clip_create_audio`, FLP import) via dr_mp3 / dr_flac / stb_vorbis.
- **Audio clip playback rate:** `playback_rate` + `preserve_pitch` on audio clips (time-stretch rendered once and cached, or varispeed in the engine); MCP `clip_create_audio` accepts both.

## [0.3.0-alpha.4] - 2026-11-19

### Changed

- **Performance (M15):** VST3 / yabridge plugins are instantiated and activated on loader threads in the GUI (slot shows *Loading...*; loading Nexus no longer freezes the UI: 1230 ms → 4 ms); `has_gui` taken from the scan cache; `Vst3Host::activate()` idempotent; thread-safe `PluginEventLoop`. **Power saving when idle** (Settings → Interface, default on): 60/30/10 fps caps when playing / idle / in the background, woken instantly by input and MCP requests.

## [0.3.0-alpha.3] - 2026-11-19

### Added

- **Loop region & markers (M14):** the Timeline ruler now has a marker lane, an editable loop strip and the time strip. Markers: add (double-click / `Ctrl+M`), drag, rename, recolour, delete, jump (click / `Ctrl+←/→`), "loop to next marker". Loop: drag to create / resize / move, double-click or `Ctrl+L` toggle, loop selected clips / whole song / bar; *Loop* button in the transport bar. Markers are undoable (`CommandBus::add_marker / update_marker / delete_marker`) and saved in `.baccan.json`. MCP `transport_set_loop`, `marker_add|update|delete` (markers in `baccan://project/summary`); CLI `baccan_ctl.py loop`, `markers`. FL Studio import maps playlist markers.

### Fixed

- **VST3 `Linux::IRunLoop` IID** was wrong, so plugins (and yabridge) could not obtain the host run loop from `IPlugFrame`. yabridge fell back to "naive GUI function execution", leaving bridged Windows plugin editors (e.g. reFX Nexus) black and unresponsive. The IID now matches the Steinberg SDK and a regression test pins the Linux GUI interface IDs.

## [0.3.0-alpha.2] - 2026-11-19

### Added

- **Vulkan renderer (M13)** with automatic OpenGL fallback ([D-010](docs/DECISIONS.md#d-010)): `ui::Renderer` abstraction, Vulkan device/swapchain via SDL3 + ImGui Vulkan backend with multi-viewport, integrated-GPU-first device selection (Settings → Interface → Vulkan GPU), VSync via present mode, swapchain readback for `--screenshot`. Setting `renderer` (`auto`/`vulkan`/`opengl`), `--renderer=`, `$BACCAN_RENDERER`. The menu bar and startup log show the active renderer and GPU.

## [0.3.0-alpha.1] - 2026-11-19

M12 — Settings & Preferences, FL Studio import, MCP HTTP transport, VST3 / yabridge hosting fixes.

### Added

- **Settings window (M12)** — Edit → Settings… (`Ctrl+,`, `--settings[=SECTION]`), see [docs/SETTINGS.md](docs/SETTINGS.md):
  - **Audio:** backend status (JACK / PipeWire / simulated), requested buffer size & sample rate (`PIPEWIRE_LATENCY` / `PIPEWIRE_RATE`, `jack_set_buffer_size` on plain JACK), output/input port selection, xruns/CPU, *Apply & restart engine*; detection of a lost JACK server (`jack_on_shutdown`).
  - **MIDI:** per-device input selection or "connect all", hot-plug reconnection.
  - **Plugins:** custom CLAP/VST3 folders, background rescan with progress/cancel, crashed/failed list; **Windows plugins in Wine prefixes** (Wine, Bottles, Lutris, PlayOnLinux) with yabridge status and one-click *Add to yabridge & sync*.
  - **MCP / AI:** enable/disable (SPEC AI-4), socket path, **local HTTP transport** (Streamable HTTP `POST /mcp` + legacy SSE `GET /sse`, loopback-only with Host/Origin checks, SPEC AI-2).
  - **Interface:** video driver, VSync, UI scale; **Library:** Browser and FLP sample folders.
  - MCP resource `baccan://settings`, tool `settings_set` (merge-patch / dotted path); CLI `baccan_ctl.py settings [get|set]`.

- **Timeline:** right-click context menu on track headers / empty lane space (Rename, Mute, Solo, Record Arm, **Delete Track**, all undoable).
- **Timeline:** continuous playhead scrubbing — click & drag on the ruler, on the playhead line/handle, or on empty lane space (Shift snaps to grid, auto-scroll at the edges).
- **Timeline:** clip multi-selection (Ctrl+Click toggle, Shift+Click add, Ctrl/Shift+drag box selection, Ctrl+A, Esc, Del) with group move and group delete.
- **Piano Roll:** note multi-selection (Ctrl+Click, Shift+Click, Ctrl/Shift+drag box selection) with group move/resize/velocity edit, plus shortcuts Ctrl+A, Esc, Del, Ctrl+C/X/V (paste at playhead), Ctrl+D (duplicate), Up/Down (transpose, Shift = octave), Left/Right (nudge by snap step).
- `CommandBus` batch APIs `add_midi_notes`, `update_midi_notes`, `delete_midi_notes`, `move_clips`, `delete_clips` so every multi-selection edit is a single undo step.
- **FL Studio import** (`.flp`, FL 12 → 26): **File → Import FL Studio Project**, `--import-flp` / `--flp-samples`, MCP `project_import_flp`, `baccan_ctl.py import-flp`. Converts tempo, channels (mapped to `baccan.synth` presets / `baccan.drums`), patterns, playlist, audio clips (WAV), Sampler one-shots, mixer levels and effects, with a conversion report and remembered sample folders. See [docs/FLP_IMPORT.md](docs/FLP_IMPORT.md).
- **MCP:** new tools `clip_create_audio` (WAV import with `source_offset_beats`), `clip_delete`, `track_rename`, `track_remove`.
- **Audio clips:** `source_offset_beats` (start position inside the source file), persisted in `.baccan.json`, honoured by playback and the Timeline waveform.

### Fixed

- **VST3 hosting:** crash when unloading/scanning bridged Windows plugins (e.g. reFX Nexus via yabridge) — `Vst3Host` destroyed the host context / component handler before terminating the plugin (use-after-free). Teardown now follows the VST3 order; the in-component controller reference is released; the host context implements `IHostApplication`; separate controllers are connected through `IConnectionPoint` and receive the component state.
- **VST3 hosting:** crash in the audio thread as soon as a bridged instrument (reFX Nexus via yabridge) processed audio — the host always passed one stereo input + one stereo output bus. The real bus layout is now queried (`getBusCount` / `getBusInfo`), every bus gets preallocated buffers, only main buses are activated, and the main output is copied to the track (mono → both sides).
- **VST3 performance:** the Device Rack froze the UI and starved the audio thread (repeating buffer) with bridged plugins — every UI frame `has_gui()` created and destroyed a full plugin editor and all parameters were re-formatted through `getParamStringByValue()` (an IPC round-trip to Wine per parameter). The GUI probe is now done once and formatted values are cached until they change (Nexus: ~240 fps, 0 xruns).
- **MCP:** `baccan://project/summary` now includes an `engine` object (backend, sample rate, buffer, CPU load, xruns).
- **VST3 ABI:** `Event` was 56 bytes instead of 48 (union alignment) and `ProcessContext` 104 instead of 112 (`FrameRate` is 8 bytes) — plugins reading note events could overwrite memory. Layouts fixed and guarded by `static_assert`s; the process context now flags tempo / time signature as valid.
- **Plugin scan:** out-of-process scan drains the worker pipe while waiting (Wine helpers inheriting it could block the read) and allows 45 s for yabridge plugins (cold Wine start), 8 s otherwise.
- **Settings → Plugins:** Wine prefixes named `~/.wine-*` / `~/.wine_*` and prefixes referenced by yabridge's `plugin_dirs` are detected.

- **MCP:** crash when driving the GUI over the Unix socket — socket requests mutated `ProjectModel` from the service thread while the UI thread was reading it. Requests are now executed on the UI thread (`McpServer::pump_main_thread_requests()`).
- **MCP:** a second instance (or its shutdown) could delete the socket file of a running instance, leaving it unreachable. Live sockets are no longer stolen and `stop()` unlinks only its own socket.
- **Mixer:** crash when moving a fader / pan / send with many tracks — the edit re-synced the `AudioGraph`, replacing the strips vector while `MixerView::draw()` was iterating it. The mixer now iterates a per-frame snapshot of strip pointers.
- **Timeline:** audio clip waveform is now drawn at the correct time scale (tempo-aware) instead of being stretched over the clip.

## [0.2.0-alpha] - 2026-11-19

First **v0.2.0-alpha** milestone release consolidating **M5.5 → M11** under the **Baccan Audio** (`@Baccan-Audio`) organization:

- **First-Party Plugin Suite (Git submodules + standalone CLAP 1.2.2 bundles, 100 % AI/MCP & CLI controllable):**
  - `baccan-synth` (27-param dual-oscillator multi-wave unison polysynth, 8 presets)
  - `baccan-fx` (5-effect suite: Reverb Pro, Delay Pro, Stereo Chorus, 3-Band EQ & Drive, Bus Compressor & Limiter)
  - `baccan-drums` (16-pad GM MIDI drum machine & WAV sampler, 20 params, 4 factory kits)
- **Production DAW Workflow:** Real-time Automation Lanes (M6), Integrated Browser Panel with zero-alloc WAV audition & drag-and-drop (M7), and Live Stereo Audio Recording from PipeWire/JACK with Arm/Rec & undoable WAV commit (M8).
- **Engine Resilience & Parallelism:** Crash-isolated out-of-process `SandboxedPluginHost` (`baccan-plugin-worker`) and lock-free multi-core Stage 1 `RtThreadPool` in `AudioGraph` (M10).
- **AI Layer 2 & Smart Mixing:** Per-strip LUFS / True Peak / 3-band spectral telemetry (`baccan://mixer/analysis`), `AiDspWorkerPool` (Audio-to-MIDI, 3-Stem Separation, Smart Auto-Mix), full MCP & `tools/baccan_ctl.py` CLI integration (M11).

## [0.2.0-alpha.6] - 2026-11-19

### Added

- **M11 — AI Layer 2 & Smart Mixing (`AiDspWorkerPool` + Spectral/LUFS Telemetry):**
  - Lock-free per-strip loudness (momentary LUFS, True Peak dB) and 3-band spectral energy (`< 250 Hz`, `250–4000 Hz`, `> 4000 Hz`) analyzer in `ChannelStrip` (`AtomicStripAnalyzer`, 0 RT allocations), exposed via MCP resource `baccan://mixer/analysis`.
  - `AiDspWorkerPool` (`src/ai/ai_dsp_worker_pool.*`): background asynchronous job queue (`submit_job`, `job_status`, `wait_for_job`) plus pure-C++ DSP engines for **Audio-to-MIDI** (YIN pitch + RMS onset detection), **3-Stem Separation** (Bass, Mid/Harmonic, High/Percussive with clean reconstruction), and **Smart Auto-Mix** (LUFS balancing + spectral `baccan.eq3` shaping).
  - MCP tools `ai_audio_to_midi`, `ai_separate_stems`, and `ai_auto_mix` (all mutations routed through `CommandBus` with full Undo/Redo) and matching CLI commands (`analyze`, `audio-to-midi`, `separate-stems`, `auto-mix`) in `tools/baccan_ctl.py`.
  - Automated Catch2 test suite in `tests/ai/test_ai_layer2_m11.cpp` verifying 0-allocation RT spectral metering, pitched Audio-to-MIDI transcription, 3-stem WAV separation, and undoable Auto-Mix.

## [0.2.0-alpha.5] - 2026-11-19

### Added

- **M10 — Out-of-Process Plugin Sandboxing & Multi-core Stage 1:**
  - `SandboxedPluginHost` (`src/plugins/sandbox_host.*`): crash-isolated `AudioDevice` wrapper spawning `baccan-plugin-worker` over `SandboxShmChannel` + `SandboxControlSocket` (`LOAD_CLAP`, `LOAD_VST3`, `SET_PARAM`, `PING`, `SHUTDOWN`), automatically dry-bypassing with 0 RT allocations if a hosted plugin crashes or times out.
  - Lock-free `RtThreadPool` (`src/audio/rt_thread_pool.*`) with even/odd atomic generation fencing (TSan/ASan/UBSan clean, 0 RT allocations) wired into `AudioGraph::process_rt()` Stage 1 (`AudioGraph::set_multicore_enabled(bool, worker_count)`), producing bit-identical output to single-threaded execution.
  - Automated crash-isolation and multi-core bit-identity tests in `tests/plugins/test_plugins_m4.cpp` and `tests/audio/test_audio_graph.cpp` (47/47 Catch2 tests passing across GCC Debug/Release and Clang 21).

## [0.2.0-alpha.4] - 2026-11-19

### Added

- **M9 — `baccan-drums` First-Party 16-Pad Drum Machine & Sampler (`Baccan-Audio/baccan-drums` submodule + `baccan-drums.clap`):**
  - 16-pad polyphonic drum synthesizer and optional per-pad WAV sampler (`baccan.drums`) mapped to GM MIDI notes 36–51 (Kick, Rimshot, Analog Snare, Hand Clap, Electric Snare, Low/Mid/High Toms, Closed/Pedal/Open Hi-Hat with closed-hat choke, Crash, Ride, Cowbell, Conga, Shaker) with 0 RT heap allocations.
  - 20 self-describing parameters across 5 groups (`KICK`, `SNARE & CLAP`, `HATS & CYMBALS`, `TOMS & PERC`, `MASTER`) and 4 factory kits (*Classic 808 Analog*, *Punchy 909 Club*, *Lo-Fi Dusty Kit*, *Industrial Crunch*).
  - Standalone CLAP 1.2.2 bundle `baccan-drums.clap` built from the `Baccan-Audio/baccan-drums` Git submodule (`plugins/baccan-drums`).
  - 100 % AI/MCP & CLI inspectability and control (`baccan://plugins/catalog`, `plugin_load_preset`, `plugin_set_param` by slug e.g. `"kick_pitch"`, `tools/baccan_ctl.py`) and BrowserPanel preset integration (45/45 Catch2 tests passing across GCC and Clang 21).

## [0.2.0-alpha.3] - 2026-11-19

### Added

- **M8 — Live Audio Recording (PipeWire/JACK Inputs + Arm/Rec):**
  - Stereo JACK input ports (`in_L`, `in_R`) in `AudioEngine` auto-connected to physical PipeWire/JACK capture ports, feeding a lock-free `SpscQueue<StereoFrame, 65536>` capture ring buffer with 0 RT allocations.
  - Background capture collector thread (`begin_recording_capture`, `stop_recording_capture`) assembling recorded takes into `AudioClipBuffer` and exporting 16-bit PCM stereo WAV files to `~/.config/baccan-studio/recordings/`.
  - Undoable `TrackModel::armed` flag (`CommandBus::set_track_armed`, `.baccan.json` persistence), red **Arm (`R`)** button on Audio tracks in `TimelineView`, live `"REC..."` clip overlay with peak meter, and global **Rec** / **Stop** take commit in `TransportBar`.
  - Automated RT capture & undoable WAV clip test in `tests/audio/test_audio_engine_rt.cpp` (44/44 Catch2 tests passing across GCC Debug/Release and Clang 21).

## [0.2.0-alpha.2] - 2026-11-19

### Added

- **M7 — Integrated Browser Panel & Real-Time Sample Audition:**
  - Lock-free real-time sample audition voice in `AudioEngine` (`start_audition`, `stop_audition`, `is_auditioning`, `mix_audition_rt`) with linear-interpolation resampling and off-RT `Graveyard` buffer retirement (0 RT heap allocations).
  - Dockable and detachable `BrowserPanel` (`src/ui/panels/browser_panel.*`) docked in the left sidebar by default with instant text search, *Refresh*, *Stop* audition button, and 3 tabs: **Samples** (recursive WAV discovery, click to audition, double-click/drag to Timeline), **Plugins** (first-party + scanned CLAP/VST3, double-click/drag to load), and **Presets** (all first-party factory presets, double-click to apply atomically via `CommandBus::set_device_params_batch`).
  - Drag & drop target on `TimelineView` accepting `"BACCAN_WAV_PATH"` (creates an undoable Audio Clip at the snapped beat) and `"BACCAN_PLUGIN_ID"` (loads Instrument/FX onto the target track via `CommandBus`).
  - Automated RT safety test in `tests/audio/test_audio_engine_rt.cpp` (43/43 Catch2 tests passing across GCC Debug/Release and Clang 21).

## [0.2.0-alpha.1] - 2026-11-18

### Added

- **M6 — Automation Lanes:**
  - `AutomationTargetKind`, `AutomationPoint`, `AutomationLane`, and `evaluate_automation_lane()` in `ProjectModel` (`src/core/project_model.*`) with lossless `.baccan.json` serialization/deserialization for all Source and Aux tracks (`src/core/project_io.cpp`).
  - Undoable `CommandBus` automation API (`create_automation_lane`, `remove_automation_lane`, `set_automation_lane_enabled`, `add_automation_point`, `move_automation_point` with drag coalescing, `delete_automation_point`, and atomic `set_automation_lane_points`).
  - Real-time, zero-allocation automation curve evaluation in `AudioGraph::schedule_segment_rt()` via pre-compiled `ScheduledAutomationLane` entries inside immutable `GraphPlan`s, modulating Track Volume, Pan, and any Instrument/FX plugin parameter during both live playback and offline WAV export.
  - Interactive Automation Lanes on `TimelineView` (`src/ui/panels/timeline_view.*`): per-track `A` expand/collapse toggle next to `M`/`S`, target switcher (`Volume`, `Pan`, Instrument/FX params), `On`/`Off` lane bypass, piecewise-linear curve rendering, click to add point, drag to move, and right-click to delete.
  - MCP & CLI automation control: `automation_lanes` exposed in `baccan://tracks/{track_id}`, new MCP tools `automation_set_lane` (with parameter slug/name resolution) and `automation_clear_lane`, plus `set-automation` / `clear-automation` subcommands in `tools/baccan_ctl.py`.
  - Unit & integration tests in `tests/audio/test_automation_m6.cpp` (42/42 Catch2 tests passing across GCC Debug/Release and Clang 21).

## [0.1.5-alpha] - 2026-11-18

### Added

- **M5.5 — First-Party Multi-Wave Synth (`baccan-synth`), FX Suite (`baccan-fx`) & Mandatory AI/MCP + CLI Control:**
  - **Baccan Multi-Wave Synth** (`plugins/baccan-synth`, `baccan.synth` / `builtin.basic_synth` & standalone `baccan-synth.clap`): upgraded 27-parameter 16-voice polyphonic synthesizer featuring Dual PolyBLEP Oscillators (Osc 1 + Osc 2 with independent waveform, octave, fine detune, mix, and Pulse-Width Modulation), 1–7 voice stereo Unison / SuperSaw stack with detune and stereo pan spread, `-1 oct` Sub Oscillator, White Noise generator, Multi-Mode Stereo Cytomic SVF Filter (Low-Pass, High-Pass, Band-Pass, Notch) with pre-filter saturation Drive, LFO (modulating Filter Cutoff and Pitch/PWM), Portamento Glide, and 8 factory presets (*Init Classic Saw*, *Wide SuperSaw Lead*, *Warm Analog Pad*, *Reese Sub Bass*, *Pluck Arp*, *80s Synth Brass*, *PWM Hollow Strings*, *Crystal Bell Keys*).
  - **Baccan FX Suite** (`plugins/baccan-fx`, built-in & standalone multi-plugin `baccan-fx.clap`):
    - **Baccan Reverb Pro** (`baccan.reverb` / `builtin.reverb`): 7 parameters (Room Size, Damping, Width, Mix, Pre-Delay up to 250 ms, Low-Cut, High-Cut) + 5 factory presets.
    - **Baccan Delay Pro** (`baccan.delay` / `builtin.delay`): 7 parameters (Time, Feedback, High-Cut, Mix, Low-Cut, Ping-Pong cross-feedback, Tape Wow/Flutter Modulation) + 5 factory presets.
    - **Baccan Stereo Chorus** (`baccan.chorus`): quadrature LFO stereo modulated chorus & ensemble widener (6 parameters + 4 factory presets).
    - **Baccan 3-Band EQ & Drive** (`baccan.eq3`): Low Shelf (100 Hz), parametric Mid Bell (150–6000 Hz), High Shelf (6000 Hz), soft-clip Drive, and Output Trim (7 parameters + 4 factory presets).
    - **Baccan Bus Compressor & Limiter** (`baccan.compressor`): feed-forward stereo-linked dynamics processor with Threshold, Ratio, Attack, Release, Soft Knee, Makeup Gain, and Parallel Mix (7 parameters + 4 factory presets).
  - **Mandatory First-Party AI / MCP & CLI Control Standard** (codified as Invariant #7 in `AGENTS.md`):
    - New MCP resource `baccan://plugins/catalog` returning complete parameter schemas (`id`, `name`, `slug`, `group`, `unit`, `default_normalized`, `default_display`) and `presets` lists for all first-party and scanned plugins.
    - Enhanced `plugin_set_param` supporting parameter lookup by human name or snake_case `slug` (e.g. `"unison_voices"`, `"cutoff"`, `"Stereo Width"`) and targeting by `instance_id` or `track_id` + `slot_role`/`slot_index`.
    - New MCP tools `plugin_set_params_batch` and `plugin_load_preset` backed by `CommandBus::set_device_params_batch` for single-step atomic Undo/Redo.
    - New CLI utility `tools/baccan_ctl.py` (`catalog`, `status`, `params`, `load-plugin`, `set-param`, `set-batch`, `load-preset`, `undo`, `redo`).
    - Factory Preset combo selector and grouped parameter section headers (`OSC 1`, `OSC 2`, `UNISON & SUB`, `FILTER`, `AMP ENV`, `MOD & GLIDE`, `MASTER`) in `DevicePanel`.

## [0.1.0-alpha] - 2026-11-18

### Added

- **Baccan Studio v0.1.0-alpha complete milestone rollup (M0–M5):**
  - All M1–M5 acceptance gates satisfied across GCC 15 (`Debug` & `Release`) and Clang 21 (`-Wall -Wextra -Werror`, `clang-tidy-21` clean, `markdownlint-cli2` clean, 36/36 Catch2 unit & integration tests passing).
  - Known issues tracked in GitHub: `#12` (GitHub Actions workflow ready; hosted runner minutes exhausted on account) and `#59` (multi-monitor physical drag re-check when a second display is connected).

## [0.1.0-alpha.5] - 2026-11-18

### Added

- **M5 — MCP server (AI Layer 1) & Extension SDK:**
  - Embedded JSON-RPC 2.0 **Model Context Protocol (MCP) server** (`src/ai/mcp_server.*`) running on a dedicated background Unix domain socket thread (`~/.config/baccan-studio/mcp.sock` or `--mcp-socket=PATH`) as well as headless stdio mode (`--mcp-stdio`).
  - Read-only MCP **Resources**: `baccan://project/summary`, `baccan://tracks/{track_id}`, `baccan://plugins/{instance_id}/parameters`, and `baccan://mixer/routing` (including real-time Peak/RMS meter snapshots in dBFS).
  - Mutating MCP **Tools** routing 100 % through `CommandBus` with automatic Undo/Redo: `transport_set_state`, `track_create`, `clip_create_midi`, `plugin_load`, `plugin_set_param`, `mixer_set_strip`, `send_set_routing`, `command_undo`, and `command_redo`.
  - Stable C ABI **Extension SDK** header (`include/baccan_sdk/baccan_extension_api.h`, `BACCAN_EXT_API_VERSION 1`) exposing `register_action`, `register_custom_panel`, and `dispatch_json_command`.
  - `ExtensionManager` (`src/extensions/extension_manager.*`) loading `.so` extensions from `~/.config/baccan-studio/extensions/` and `--extensions-dir=DIR`, hosting their custom panels inside `PanelHost` and exposing their actions in the *Extensions* menu.
  - Example extension `hello_baccan_ext.so` (`extensions/examples/hello_baccan_ext/hello_baccan_ext.cpp`) registering the *Hello Baccan Extension* dockable/detachable panel and an undoable track-creation action.
  - End-to-end Python MCP test client `tools/test_mcp_client.py` validating AI composition (Instrument Track + Aux Reverb + Send + 2-bar chord progression + playback + 9-step Undo/Redo).

## [0.1.0-alpha.4] - 2026-11-18

### Added

- **M4 — CLAP & VST3 plugin hosting, yabridge & X11 GUI:**
  - `baccan-plugin-worker` executable (`worker/plugin_worker_main.cpp`) supporting out-of-process crash-safe plugin probing (`--scan <binary_or_bundle>`) and shared-memory + Unix domain socket worker sessions (`--shm <name> --socket <path>`).
  - `PluginScanner` (`src/plugins/plugin_scanner.*`): out-of-process discovery across standard Linux CLAP/VST3 directories (`~/.clap`, `/usr/lib/clap`, `/usr/local/lib/clap`, `$CLAP_PATH`, `~/.vst3`, `/usr/lib/vst3`, `/usr/local/lib/vst3`, `$VST3_PATH`), automatic `yabridge` wrapper detection, crash quarantine (`ScanStatus::Crashed`), JSON scan cache (`plugins_cache.json`), and unified device factory.
  - `ClapHost` (`src/plugins/clap_host.*`): CLAP 1.2.2 instrument and audio-effect host implementing `AudioDevice` with zero-allocation real-time audio/MIDI/parameter processing, `CLAP_EXT_PARAMS`, `CLAP_EXT_STATE` binary stream save/load, `CLAP_EXT_GUI` (`CLAP_WINDOW_API_X11`), `CLAP_EXT_TIMER_SUPPORT`, and `CLAP_EXT_POSIX_FD_SUPPORT`.
  - `Vst3Host` (`src/plugins/vst3_host.*`, `src/plugins/vst3_abi.hpp`): Linux x86_64 VST3 COM ABI host for native `.vst3` bundles and `yabridge` wrappers (`IComponent`, `IAudioProcessor`, `IEditController`, `IBStream` state persistence, `IPlugView` with `X11EmbedWindowID`, `IPlugFrame`, and `Steinberg::Linux::IRunLoop`).
  - `PluginEventLoop` (`src/plugins/plugin_event_loop.*`): main-thread non-blocking POSIX file-descriptor `poll()` and repeating timer dispatcher integrated into `AppShell::draw_frame()`.
  - `PluginWindowManager` (`src/ui/panels/plugin_window.*`): detachable resizable SDL3 OS windows handing off native X11 Window IDs to hosted CLAP and VST3 plugin editors.
  - Base64 plugin state persistence (`src/core/base64.*`, `AudioGraph::capture_plugin_states`) storing and restoring opaque CLAP/VST3 state streams (`state_b64`) inside `.baccan.json` project files (SPEC `PS-4`).
  - `SandboxShmChannel` & `SandboxControlSocket` (`src/plugins/sandbox_ipc.*`): POSIX shared-memory (`shm_open` + `mmap`) audio/MIDI block transport with automatic dry bypass on worker timeout and Unix domain socket control protocol.
  - Unified plugin browser, *Scan Plugins* button, and *Open GUI / Close GUI* button in `DevicePanel`, plus root `run.sh` launcher, real-time **Metronome** (`Click` toggle in Transport Bar), and **Mute (`M`) / Solo (`S`)** buttons directly on Timeline track headers.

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

[Unreleased]: https://github.com/daino-selvatico/baccan-studio/compare/v0.1.0-alpha...HEAD
[0.1.0-alpha]: https://github.com/daino-selvatico/baccan-studio/compare/v0.1.0-alpha.5...v0.1.0-alpha
[0.1.0-alpha.5]: https://github.com/daino-selvatico/baccan-studio/compare/v0.1.0-alpha.4...v0.1.0-alpha.5
[0.1.0-alpha.4]: https://github.com/daino-selvatico/baccan-studio/compare/v0.1.0-alpha.3...v0.1.0-alpha.4
[0.1.0-alpha.3]: https://github.com/daino-selvatico/baccan-studio/compare/v0.1.0-alpha.2...v0.1.0-alpha.3
[0.1.0-alpha.2]: https://github.com/daino-selvatico/baccan-studio/compare/v0.1.0-alpha.1...v0.1.0-alpha.2
[0.1.0-alpha.1]: https://github.com/daino-selvatico/baccan-studio/releases/tag/v0.1.0-alpha.1
