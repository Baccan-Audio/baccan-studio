# Decision log

Lightweight format: each decision has a stable ID, a status and a rationale.
Statuses: **Accepted** · **Proposed** · **Open** · **Superseded**.

---

## D-001 — License: GPL-3.0

- **Status:** Accepted (2026-11-18)
- **Decision:** the project is released under the **GNU GPL v3.0** (text in [LICENSE](../LICENSE)).
- **Notes:**
  - The repository stays **private** until there is minimally working software; it will be made public afterwards.
  - Dependency compatibility: SDL3 (zlib), Dear ImGui (MIT), nlohmann/json (MIT), CLAP (MIT), vst3sdk (MIT since 3.8) → all GPL-3.0 compatible.
  - Open: whether the **Extension SDK** header should carry a more permissive license or exception for non-GPL extensions. See D-005.

## D-002 — Rendering backend for M1

- **Status:** Accepted (2026-11-18)
- **Context:** the spec calls for Vulkan with an OpenGL 4.6 fallback. The ImGui OpenGL3 backend is simpler to bring up and supports multi-viewport without friction; Vulkan needs more setup code (a swapchain per viewport).
- **Decision:** M1 ships on **OpenGL** (4.6 core requested, 3.3 core fallback). Vulkan becomes a selectable backend later (tracked in the ROADMAP backlog). Rendering code stays behind `AppShell` so the backend can be swapped.
- **Update (M13, 2026-11-19):** superseded by [D-010](#d-010--vulkan-renderer-with-opengl-fallback-m13).

## D-003 — Test framework

- **Status:** Accepted (2026-11-18)
- **Options:** Catch2 v3, GoogleTest, doctest.
- **Decision:** **Catch2 v3**, fetched via `FetchContent`, tests registered with CTest through `catch_discover_tests`.

## D-004 — Drawing API for extension panels

- **Status:** Open
- **Context:** `register_custom_panel` passes `void* imgui_ctx`, tying extensions to the exact Dear ImGui version of the core.
- **Options:** (a) document the ImGui version and accept the constraint; (b) own C drawing API; (c) both.

## D-005 — Extension SDK licensing

- **Status:** Open
- **Context:** under plain GPL-3.0, extensions loaded as `.so` in the same process are likely derivative works.
- **Options:** SDK header under MIT, or a GPL linking exception for extensions.

## D-006 — X11 video backend under Wayland

- **Status:** Accepted (from the spec)
- **Decision:** on Wayland, use XWayland (`SDL_HINT_VIDEO_DRIVER="x11"`), configurable, for multi-monitor positioning and XID embedding of plugin GUIs. Details in [UI_WINDOWING.md](UI_WINDOWING.md).

## D-007 — Scope of the first milestone release (M0–M5)

- **Status:** Accepted
- **Decision:** out of scope for that first release: direct ALSA backend, full out-of-process sandbox (skeleton only), AI Layer 2, Browser view, audio recording, automation. Full list in the [ROADMAP](../ROADMAP.md) backlog.

## D-008 — First Playable gate, built-in devices and WAV export

- **Status:** Accepted (2026-11-18)
- **Context:** the first real objective is a basic working DAW that can produce a short song with a built-in synth, before any third-party plugin hosting.
- **Decision:**
  - Promote the spec's "internal test synth" to a proper built-in instrument, **Baccan Basic Synth** (`builtin.basic_synth`), plus built-in Delay and Reverb (SPEC §7).
  - Built-in devices share a CLAP-like internal device interface so M4 hosting reuses the same slots.
  - Add **offline WAV export** to M3 (not in the original draft) so a song can actually leave the DAW.
  - Define the **First Playable** gate at the end of M3 (ROADMAP).

## D-009 — Repository language

- **Status:** Accepted (2026-11-18)
- **Decision:** all repository content (docs, code, comments, commits, issues) is in **English**. The original Italian draft is kept unchanged in `docs/reference/` as an archive.

## D-010 — Vulkan renderer with OpenGL fallback (M13)

- **Status:** Accepted (2026-11-19)
- **Context:** SPEC ST-6 asks for Vulkan with an OpenGL fallback; D-002 postponed it. Rendering is now isolated behind `ui::Renderer` (`src/ui/renderer*.cpp`).
- **Decision:**
  - Setting `renderer` = `auto` (default) | `vulkan` | `opengl`, overridable with `--renderer=` / `$BACCAN_RENDERER`. `auto` tries Vulkan and falls back to OpenGL when the loader, driver, surface or swapchain is unavailable (the window is recreated with the right flags). Changing it applies at the next start.
  - Vulkan device selection prefers the **integrated GPU** (it usually drives the panel on laptops/APUs, saves power and avoids waking a dedicated GPU for a 2D UI); `vulkan_gpu` (device-name substring) overrides it from Settings → Interface.
  - Vulkan support is optional at build time (`find_package(Vulkan)`); without it a stub keeps OpenGL-only builds working.
  - Present mode: FIFO with VSync, MAILBOX/IMMEDIATE without (swapchain rebuilt at runtime). The main swapchain has `TRANSFER_SRC` usage so `--screenshot` works on both backends.
- **Update (2026-11-23):** the integrated-first rule applies to **laptops** only (a real battery in `/sys/class/power_supply`; wireless mice report `scope=Device` and do not count). On a desktop the **discrete GPU** is preferred: the monitors are normally wired to it, and presenting from the integrated GPU to a window on another GPU's output made RADV crash inside `vkCreateSwapchainKHR` (an uncatchable segfault). Because such a crash cannot be handled, `auto` now writes `<config>/vulkan-init.lock` before the Vulkan attempt and removes it afterwards: if the lock is still there at the next start the previous attempt crashed and `auto` uses OpenGL (message on stderr) until Vulkan is chosen explicitly (setting, `--renderer=vulkan`, `$BACCAN_RENDERER`), which removes the lock and retries.
- **Consequences:** both backends render the same ImGui draw data, including detached panels (multi-viewport, backend-managed swapchains). Plugin editor windows are plain X11/SDL windows and are unaffected.

## D-011 — Windows plugin editors: yabridge from source, X11-only embedding (M19/M20)

- **Status:** Accepted (2026-11-20)
- **Context:** with Wine 10.0 and yabridge 5.1.1 under XWayland (GNOME/mutter), embedded Windows editors (reFX Nexus) registered mouse input as if the window were at screen position (0,0). Verified with real pointer events (`/dev/uinput`): moving the editor window made clicks land at the wrong widget. Synthetic `ConfigureNotify` events sent from Baccan (to the host window and every descendant, incl. the Wine window) reached Wine with correct root coordinates but were ignored, and `editor_coordinate_hack` / `editor_xembed` did not help, so the defect is not fixable host-side. Upstream: Wine regression since 9.22 ([Wine #57603](https://bugs.winehq.org/show_bug.cgi?id=57603)); fixed in yabridge master by [PR #462](https://github.com/robbert-vdh/yabridge/pull/462) (merged 2026-01-11), not yet part of a release (latest is 5.1.1, 2024-11-04).
- **Decision:**
  - No workaround code in Baccan. Windows plugin support requires a yabridge build containing PR #462 (verified with master `7529c2d`).
  - The (optional) installer builds a pinned yabridge commit from source on the user's machine (GPL-3: no binaries are redistributed), with backup/restore of `~/.local/share/yabridge`, a dependency check and no implicit `sudo`. It prefers an official release newer than 5.1.1 when available.
  - Native Wayland (M19) does not change this: Wine/yabridge editors are X11 windows embedded by reparenting into an X11 parent, so plugin windows stay on XWayland.
- **Consequences:** Windows plugins work on Wayland sessions through XWayland; a pure-Wayland build must provide an XWayland path for plugin windows or refuse to open them.

## D-012 — Native Wayland: floating panels instead of detached OS windows (M19)

- **Status:** Accepted (2026-11-20)
- **Context:** M19 asked for native Wayland "with detached panels". ImGui's SDL3 backend does not enable platform viewports on Wayland (no global mouse state, clients cannot position windows), so no extra OS windows can be created (verified: one viewport only, with Vulkan and OpenGL).
- **Decision:** reduced acceptance. On drivers without platform viewports a "detached" panel is a **floating window inside the main window** (button *Float*); the persisted `detached` flag means "not docked" there, geometry saved on X11 is clamped into the main window. Plugin editors are unaffected: they use X11 windows created on XWayland (D-011). X11/XWayland remains the default.
- **Consequences:** real detached OS windows on native Wayland would require a patched SDL3 backend with virtual viewport positions (compositor-managed windows, per-window mouse coordinates). Tracked as a possible follow-up.

## D-013 — Own project file type: `.baccan` (post-M20)

- **Status:** Accepted (2026-11-20)
- **Context:** projects were plain JSON named `*.baccan.json`, which the system treats as a generic JSON document. A DAW project should be a type of its own. `.bsp` was considered and rejected: it is the extension of Quake / Half-Life / Source maps (and has an IANA media type for Valve maps), so file managers would associate it with games. A search for `.baccan` found no existing use.
- **Decision:**
  - The extension is `.baccan`, MIME `application/x-baccan-project` (glob `*.baccan`, plus the legacy glob `*.baccan.json` so old files keep their association).
  - Level 1 (done): the content stays UTF-8 JSON text, now with `"format": "baccan-project"` (other values are rejected, a missing member is accepted for legacy files). Text keeps projects diffable and inspectable by tools and AI agents, and needs no new dependency.
  - Legacy `.baccan.json` files open normally; Baccan only writes `.baccan`. *Save* on a legacy project goes through *Save As…* (default name `.baccan`) so it never overwrites a possibly newer file silently.
  - Level 2 (planned): a ZIP container (`project.json` + embedded audio) under the same extension, to make projects self-contained. It needs a ZIP library and a working-folder model for recordings; the loader will detect the variant from the first bytes (ZIP magic vs `{`).
- **Consequences:** the format identity is ours and can evolve without renaming; readers must keep accepting both extensions.

## D-014 — `.baccan` becomes a self-contained archive by default (M21)

- **Status:** Accepted (2026-11-20). Supersedes the "text by default" part of D-013.
- **Context:** D-013 shipped `.baccan` as JSON text and planned a ZIP container later. The product owner dislikes the way FL Studio leaves a project's audio outside the project file by default, and wants wide codec support on input. A project should be one file that can be moved, backed up and opened elsewhere.
- **Decision:**
  - `.baccan` is a ZIP archive: `project.json` (the existing format) plus every audio source of the project (original bytes, stored uncompressed when already compressed, zip64-safe). Save and Save As always write it. The loader detects the variant by magic bytes (`PK\x03\x04` archive, `{` text), so text `.baccan` and legacy `.baccan.json` files still open.
  - Audio is extracted on open to a content-addressed cache, never into the user's folders. Recordings of a container project are written to a per-project working directory and embedded at save time, so takes are never stored twice. Autosave stays light: it writes the text form that references the working/cache files.
  - FFmpeg is a required dependency of the audio layer (decode everything, encode FLAC / Ogg / Opus / MP3 / AAC where the linked FFmpeg has the encoder); `-DBACCAN_WITH_FFMPEG=OFF` gives a minimal build with only the built-in decoders.
- **Consequences:** projects are no longer plain text in git (`unzip -p song.baccan project.json` still extracts the JSON; MCP/CLI keep working on the live model). Third-party sample libraries (Kontakt, …) are outside the project and cannot be embedded.

## D-015 — Glide notes are per-note tuning events (M23)

- **Context:** the user wants notes that slide in pitch, drawn in the Piano Roll, without recording pitch-bend events or an automation clip.
- **Decision:** `MidiNote` gets `bend_start` / `bend_end` (semitones, ±48): a straight line in semitones between them over the note. Split, left-trim and merge recompute the ends so the curve is preserved. Playback compiles the curve into `NoteEventType::NoteTuning` events (`key` = the note, `velocity` = semitones) at most 1/32 beat apart and at most ~0.2 semitone per step; the instrument smooths them (built-in synth: one-pole 4 ms per voice, first event applies instantly). Hosted plugins: CLAP `CLAP_NOTE_EXPRESSION_TUNING` with `note_id = -1` + key; VST3 is not supported yet (needs note ids and `INoteExpressionController`).
- **Why not pitch bend:** it is channel-wide, so one gliding note would detune a whole chord; per-note tuning keeps polyphony correct.
- **Consequences:** `NoteEventType` gained a value (every `switch` over it, including the submodules, needs a case); a glide has no hold segment yet; a plugin without tuning support plays the note flat.

## D-016 — Group tracks, output routing and the mixing graph (M24)

- **Status:** Accepted (2026-11-23)
- **Context:** M24 adds group (bus) tracks, sidechain keying and delay compensation. SPEC RO-2 / RO-4 and AGENTS invariant 4 describe a fixed Source → Aux → Master topology. Relaxing them silently would let code drift away from the documented invariants.
- **Decision:**
  - Aux is unchanged: it receives **only** through sends and always outputs to the Master.
  - A new **Group** kind receives **only** through output assignment (`output_track_id` of Source / Group tracks) and has inserts, fader, pan, sends and an output of its own. Groups have no clips and no instrument. The 1:1 strip-per-track rule (RO-1) is unchanged; "no manual mixer-channel assignment" (RO-4) now means a track cannot be bound to a *different* strip, while choosing where a strip's *output* goes is allowed.
  - RO-3 generalises: **output, send and sidechain edges together must form an acyclic graph.** Setting an edge that closes a cycle is rejected by the CommandBus.
  - The plan is compiled into topological waves: Sources (parallel, ordered by sidechain dependencies) → Groups by depth → Aux → Master. Accumulation into a destination always happens sequentially in plan order, so single-core and multi-core runs stay bit-identical.
- **Sidechain (stage 2):** the key is the key track's signal after its own inserts and before its fader, so muting the key track or pulling its fader down does not change the ducking. Only Source tracks can be keys (they are processed first); Source tracks are therefore scheduled in dependency waves and their buffers are cleared at the end of the block, after Groups, Aux and Master have read them.
- **Plugin delay compensation (stage 3):** latency is a property of devices (`AudioDevice::latency_samples()`, cached, RT-safe; CLAP latency extension and VST3 `getLatencySamples` are re-read on the main thread when the plugin announces a change, which recompiles the plan). Compensation is applied per routing edge with persistent delay lines keyed by (source, destination, kind), so unrelated edits never flush them. The whole mix is `total_latency` late at the Master; export compensates by rendering and discarding that many frames. Sidechain keys and live input monitoring are not compensated (documented limits).
- **Consequences:** old builds ignore `output_track_id` and would flatten the routing to the Master; the JSON key is written only when non-zero so ordinary projects stay readable by older builds.

## D-017 — Tempo map, signature changes and the beat convention (M25)

- **Status:** Accepted (2026-11-23)
- **Context:** the project had one `bpm` and one displayed signature; `beats_to_samples` and ~15 other call sites assumed a constant tempo.
- **Decision:**
  - **Beats are quarter notes.** A bar is `num * 4 / den` beats long (6/8 = 3 beats, 7/8 = 3.5). Before M25 the ruler counted `num` beats per bar whatever the denominator; nothing stored `den != 4`, so the change is free for existing projects. The standard MIDI file stores tempo per quarter note too.
  - **`core::TempoMap`** is an immutable value: tempo points (`beat`, `bpm`, optional *ramp* = linear change of the tempo with the beat up to the next point) and signature points (on bar starts), with exact beat <-> seconds <-> samples conversion (ramps integrated analytically). `TransportModel::bpm` / `time_sig_*` stay the values at beat 0, so projects without extra points are byte-identical in meaning and file.
  - **Publication:** the map travels in the `GraphPlan` like every other RT-visible structure. The audio thread converts with the active plan's map; the main thread (UI, offline setup) with the engine-side copy made in `sync_from_project`. `Transport::set_bpm` / `EngineCommand::make_bpm` no longer set a second, independent tempo.
  - **One tempo mechanism:** the "tempo" automation target of stage 3 edits the map's points and ramps; there is no separate tempo lane model.
  - **Audio clips play in real time.** Source position (seconds) = `(T(b) - T(clip start)) * rate + source_offset_beats * 60 / base_bpm`, `base_bpm` = tempo at beat 0 (same as before for a constant tempo). Split, left trim and the merge test convert beat distances to "base beats" through the same map (`TempoMap::base_beats_between`), so pieces of a clip cut across a tempo change still play seamlessly and merge back.
  - **BPM field** edits the tempo at beat 0; points further along are edited in the tempo lane.
- **Consequences / limits:** audio clips that were time-stretched to the old tempo at import (FLP import, `playback_rate != 1`) and AI audio-to-MIDI keep assuming a constant tempo. VST3 / CLAP receive the tempo at the start of each block.
- **Update (D-022):** clips that *follow* the tempo no longer play in real time; the rule above still holds for every other audio clip. A tempo edit now re-expresses their `source_offset_beats` so that it stays the same time in the file.

## D-018 — Editors drawn by the host for first-party devices (M26)

- **Status:** Accepted (2026-11-24)
- **Context:** the first-party devices only had the generic Device Rack knobs. Analyzers (spectrum, scope) and a pitch editor need a real interface: curves, drag interactions, big displays. Third-party CLAP / VST3 plugins draw their own X11 GUI, but a first-party plugin would then need its own toolkit and a second GPU renderer, and the Extension SDK's `render_cb` (D-004) leaves the ImGui-version question open.
- **Decision:** a first-party device that wants an editor returns `true` from `AudioDevice::has_imgui_editor()`; the **UI layer** draws it with the application's own Dear ImGui (`src/ui/panels/plugin_editors.*`, drawing code in the plugin repository's `analyzer_ui.*`, linked into the application). The editor is a normal floating / dockable ImGui window, opened from the Device Rack (*Open editor*). The device exposes thread-safe read access to what the editor needs (e.g. `SignalTap`, a wait-free stereo ring); the audio thread never touches ImGui and the editor never blocks the audio thread. Every parameter change made in an editor goes through `CommandBus::set_device_param` (undoable, coalesced) and the engine, exactly like a Device Rack knob, so MCP / CLI parity (AGENTS invariant 7) is unchanged.
- **Why not CLAP `gui` for these:** it would duplicate the renderer, fonts and theme and could not share the host's GPU path; the editors are only needed for in-process first-party devices.
- **Consequences:** a first-party device with an editor is built into the application (the analyzers are not in `baccan-fx.clap`); the editor code depends on the application's Dear ImGui version. If third parties ever need the same, the Extension SDK gets a versioned ImGui-context contract (D-004) rather than a second mechanism.
- **Update (2026-11-25, more analyzers):** measurements that must see every sample (meter holds and maxima, correlation and spectrogram history, a freeze) read the `SignalTap` through a cursor, and the application calls `AudioDevice::pump_analysis()` once per frame for every such device, editor open or not and also while minimised. All of it stays on the UI thread; audio that was overwritten before it was read (a UI blocked for about a second at 48 kHz) is detected, and the meter says so. The spectrogram is a view of Baccan Spectrum, not a device of its own: both pictures share FFT size, channel, range and slope, and one window can show them over one frequency axis. A trigger such as the meter's *Reset* is a parameter that acts when it crosses the middle, so MCP, the CLI and automation can use it; the editor's button resets the readings without touching the project.

## D-019 — Local AI runs as out-of-process jobs, applied through the CommandBus (M27)

- **Status:** Superseded by D-027 (2026-11-30): the code and its design documents were removed.

## D-020 — Baccan Tune renders time-domain, per edited segment, outside the audio thread (M26)

- **Status:** Accepted (2026-11-25), implementation decision of stages 3 and 4; the sound is still to be judged by ear.
- **Context:** pitch edits must be heard from the timeline while notes are dragged, without the audio thread ever waiting, and an export must equal what was heard.
- **Decision:**
  - **TD-PSOLA** for voiced audio and similarity-search overlap-add (onsets locked) for unvoiced audio; **no phase vocoder** for monophonic material, no new dependency.
  - Only **edited segments** are processed; everything else is the source itself (bit identical). Any range of a segment renders to the same samples, so preview, finished render and offline export are one algorithm at one quality.
  - Live: a worker publishes immutable **versions** into a per-clip slot (one atomic exchange); the audio thread crossfades and retires them through the graveyard. Offline engines render synchronously while they synchronise.
  - Renders are a cache in memory, never saved in the project; pitch drags use the normal engine resync (measured cheap).
- **Consequences:** polyphonic material (stage 6) will need another renderer behind the same segment interface; until a clip's first render is ready (after loading, or after a rate change) it plays its own audio.

## D-021 — Harmony voices are pitch-edited clip copies; one key conversion (M26)

- **Status:** Accepted (2026-11-25), implementation decision of Baccan Tune stage 5; the sound is still to be judged by ear.
- **Context:** the harmony tools need extra voices from a melody that stay editable, and the project has two key types: `core::MusicalKey` / `KeyMode` (the symbolic analysis, major or minor) and `tune::Scale` / `ScaleType` (13 scales).
- **Decision:**
  - **The types stay separate.** `tune/` has no dependency on the model, and the analysis cannot name modes. There is exactly one conversion, `core::tune_scale_of` (major → `Major`, minor → `NaturalMinor`; the analysis also counts a raised seventh in minor keys, which the voices pick up from the chords), next to `core::chord_pitch_mask`.
  - **Suggested key:** the project's analysed key first, then the clip's seven-note scale, then the key analysed from the melody; never a default presented as a suggestion; always editable.
  - **A voice is a new audio track with a copy of the clip** (shared audio buffer) carrying its own `PitchEdit`, created by one compound command. No rendered or mixed-down audio is written; a "stack" is a Group track.
  - **Tuning:** voices that move by steps of the key land exactly on its notes; unisons, octaves and semitone intervals keep the singer's tuning.
  - **Chords** (from MIDI) change a voice's note only where the sung note is a chord note and the voice's is not, by at most two semitones.
  - Sends and output are copied from the source track; inserts and automation are not (plugin instances and their state would multiply; group the tracks to share effects).
- **Consequences:** rendering, preview, export, freeze, save and editing needed no new path; many voices on long clips queue on the single render thread; voices do not follow later edits of the melody. Unifying the key types, or suggesting the editor's own scale from the analysis, stays possible through the same conversion.

## D-022 — Audio clips follow the project tempo through the tempo their audio was made at

- **Status:** Accepted (2026-11-25), implementation decision; the sound is measured on synthetic signals and still to be judged by ear.
- **Context:** a take recorded at 120 BPM stayed unchanged when the project went to 144. A clip stored only a constant `playback_rate`, applied once at import, and nothing recorded the tempo audio was made at.
- **Decision:**
  - A clip stores **what its audio is** (`source_tempo`: a BPM and, for audio made across tempo changes, further points, counted from the first sample) and **whether it follows** (`follow_tempo`). The speed is derived, never stored: timeline beat `b` plays source beat `offset + b - start`. `source_offset_beats` of a followed clip counts source beats, so split, trim and merge are plain beat arithmetic and the length in beats does not change with the tempo.
  - **One mapping** (`core::ClipTimeline`, `core::ClipWarp`) serves the engine, offline renders, the waveform and Baccan Tune.
  - **Defaults:** audio made in the application follows (recordings, freeze / bounce renders); imported files and projects saved before do not. A take recorded while the tempo was being edited does not. Switching following on without a known source tempo assumes the clip is right as it plays now.
  - **Switching keeps the audio:** changing the mode or the source BPM keeps the same part of the file and recomputes offset, length and fades. One exception: when the clip's beats, counted at the stated source tempo, end exactly at the end of the file, they are a take's own beats and stay.
  - **Keeping the pitch** uses the WSOLA stretch along the tempo map, over the whole source: pieces of a split share one rendering and join exactly. Attacks are copied to their place on the warp and no other segment may take them along (the plain algorithm moved drum hits by up to 20 ms and lost some above 1.5x). The older fixed-rate `time_stretch` is unchanged, so existing stretched clips sound as before.
  - **Renderings are derived data**, outside the model and the project file: a worker (`TempoStretchService`) makes them, publishes them into a per-clip slot the audio thread crossfades from (the pattern of D-020), and offline engines make them synchronously with the same function and cache. While none fits, the clip reads its source at the right speed (or an older rendering at the corrected one): always in time, pitch off.
  - **Baccan Tune edits act on the source, the stretch comes after**, so a tempo change repeats neither analysis nor pitch render. Cost: the live preview of a note edit on a followed clip playing at another tempo is the whole clip's stretch (about 1.5 s per 5 minutes).
- **Consequences / limits:** stretch quality is that of WSOLA (chords, very low bass and large ratios get rough); no warp markers: a take whose timing drifted from the click keeps its drift; frozen audio is stretched rather than re-rendered; the Pitch Editor draws a clip crossing a tempo change at its average speed; older versions of the application open new projects but ignore following.

## D-023 — Voice processor and graphical equalizer: appended parameters, dynamic SVF cleaners

- **Status:** Accepted (2026-11-25), implementation decision; the sound is still to be judged by ear.
- **Context:** the equalizer had seven knobs, a crude fixed-shape 3-band section and no graphics; projects, presets and automation address its parameters by id. Speech needs sibilance and plosive reduction that acts only while they happen.
- **Decision:**
  - **The equalizer keeps parameters 0–6 and their code.** Six parametric bands are appended (ids 7–36), off by default and skipped while off, so old material is bit exact; no "mode" switch. The editor offers both, and its curve comes from the filters' own coefficients.
  - **One filter type** for everything new: the trapezoidal state-variable filter (`svf.hpp`), stable under modulation and exactly transparent at 0 dB, so a dynamic filter that is not acting changes nothing.
  - **Baccan Voice** is one device with a fixed order (high-pass, de-plosive, gate, compressor, tone, de-esser). It has a **constant 5 ms latency** for the de-plosive look-ahead (measured: a lone pop −22 dB with it, −7 dB without), reported through `latency_samples()` / the CLAP latency extension.
  - Detectors are relative (share of high-frequency energy; low-band dominance and burst), so they do not depend on the recording level.
  - **Editors** follow D-018 (drawn by the host). Unlike the analyzers, both devices are also in `baccan-fx.clap`, whose DSP headers need no UI. Gestures that move several values use `core::set_device_params_gesture` (one coalesced undo step on the CommandBus).
- **Consequences:** a user preset that does not list a first-party parameter now sets it to its default (`apply_user_preset`). New bands or stages must be appended, never renumbered.

## D-024 — The Audio Editor writes a new file per edit, for one clip (unreleased)

- **Status:** Accepted (2026-11-25), implementation decision of the Audio Editor.
- **Context:** an Edison-like editor changes samples, but files on disk may be shared (split pieces, other projects), edits must be undoable through the `CommandBus` (invariant 3), and the clip model plays a whole decoded buffer.
- **Decision:**
  - **No file is rewritten.** An edit that changes samples writes a new WAV holding what the clip plays plus 5 s on each side, and repoints only that clip (`CommandBus::edit_clip_audio`); trim and split only move the clip's window.
  - **Positions are samples of the source at its own speed**, mapped by `core::clip_tune_map`; stretched clips are stretched again afterwards.
  - **Clips that follow the tempo** (D-022) keep offset and length in beats of the source; the source tempo of a new file is counted from its first sample, with its changes left on their audio.
  - **Pitch edits** stay with operations that keep the audio in place (notes shift with the cropped file). Operations that move audio (cut, delete, paste, reverse) are refused until the user prints the edits into the audio.
  - **Work happens on worker threads**; the main thread applies the result only if the clip is unchanged. MCP never waits: clients poll.
- **Consequences:** pieces become independent once edited; no separate edit-list format or project change is needed; memory and disk grow with every edit of a long clip (the undo history holds the buffers and files are not collected), which a later change should address.

## D-025 — One sampling engine, two instruments; zones are project data (unreleased)

- **Status:** Accepted (2026-11-25). The two-face design was approved by the maintainer; the split below is the implementation decision.
- **Context:** the application needs a professional sampler and, later, a preset player with sound packs. Both play mapped samples. First-party instruments must be fully controllable (invariant 7), changes undoable (invariant 3) and the audio thread real-time safe (invariant 1).
- **Decision:**
  - **One engine** (`baccan_sampler/engine.hpp` in the `baccan-synth` repository) that takes an immutable *program* of plain zones and engine settings, and knows nothing about the project, the host or files. Baccan Sampler (`baccan.sampler`) is its first adapter; the preset player (name TBD, M31) will be the second.
  - **Programs are swapped whole** through an atomic pointer with a retire ring (as the drum pads do, D-014 / M29, but one object for all zones). Sounding notes move to the same zone of the new program when its audio is unchanged, else they fade out.
  - **Two layers of settings:** the sound (envelopes, filter, voices, tuning, LFO) is ordinary self-describing device parameters with factory presets; the zones are project data (`DeviceInstanceModel::samples` with a `SampleZone`) edited through `CommandBus` commands and their own MCP tools and resource, not parameters.
  - **Credits are sample data** (`SampleCredit`: author, source, licence on `SampleSlotModel`, so drum pads have them too): every instrument of ours shows who made its sounds, also for CC0 material.
  - **Effects are not inside the instrument:** the sampler window drives its track's insert slots (the existing Baccan effects), so no DSP is duplicated or coupled between the plugin repositories.
  - **Modulation is a small fixed matrix** (four slots as ordinary parameters), so presets, automation and MCP see it without a new data type.
  - **Zone positions are frames of the file**, which is never modified; sampler zones apply no load-time processing (unlike drum pads), so positions stay valid. Zones are embedded in `.baccan` like pad samples (D-014).
  - **Destructive edits reuse the Audio Editor** on a zone seen as a clip; the new file replaces the old one in every zone of that sampler, with the points moved.
  - Windowed-sinc interpolation with banks per transposition range, exact at the sample's own pitch.
- **Consequences:** the drum machine keeps its own, simpler slots; a zone change rebuilds and republishes the program (cheap: pointers only); preset packs need a few engine additions (per-zone envelopes, SFZ choke groups) but no second engine; samples are held in memory (no streaming yet).

## D-026 — The preset player: loaded instruments are shared, immutable zone banks with their credits (unreleased)

- **Status:** Accepted (2026-11-25), implementation decision of M31. The player's shown name is still open.
- **Context:** instruments from packs and SFZ files have up to thousands of zones, which are loaded whole and never edited one by one; projects must open without the pack; every sound must be credited; other people's files are untrusted.
- **Decision:**
  - **Zones in an immutable bank** (`DeviceInstanceModel::bank`, a shared pointer to a vector) next to the sampler's own `samples`; `slots()` reads either. Project copies and undo steps share the bank. Saving writes the same JSON as the sampler, so embedding in `.baccan` is unchanged.
  - **The sound's reference** (authors, source, version, licence, requests, what was not reproduced, presets) is project data beside the zones.
  - **One zone format** for projects and pack manifests; the engine gained per-zone envelopes with hold, `group` / `off_by`, round robin by count, random layers and per-zone velocity sensitivity.
  - **Packs without complete credits are refused**; SFZ files, which carry none, take them from files beside the library and otherwise say they are unstated.
  - **SFZ is a subset** and every opcode or region not reproduced is reported.
  - **Decoding runs on worker threads**; the result is applied on the main thread through one `CommandBus` command. Consecutive loads on a track coalesce into one undo step, so passed-over sounds are freed.
  - **Persisted and public names are neutral** (`baccan.player`, `player_*`); the shown name is one constant.
- **Consequences:** memory grows with the instrument and with undo history across different instruments; expressive features of larger SFZ libraries are missing until the engine has them; distribution of packs is a later milestone.

## D-027 — No generative AI inside the application (unreleased)

- **Status:** Accepted (2026-11-30), the maintainer's decision.
- **Context:** the music generated by the integrated ACE-Step backend was not usable, and the local models tried for an in-app assistant did not reach the thresholds set beforehand.
- **Decision:** the AI panel, the job manager and worker protocol, the model manager, the GPU probe, the ACE-Step worker and their MCP / CLI surface are removed. The MCP server, the CLI, the plugins and the model-free DSP helpers stay (AGENTS.md invariant 7). The project harmony analysis moved to `src/core/project_harmony.*`. The `provenance` of generated clips is no longer read or written: a project that has it opens normally and drops it when saved.
- **Consequences:** a later attempt starts from a new design, with models made for the task.

## D-028 — Third-party instruments through saved plugin states and declarative definitions (unreleased)

- **Status:** Proposed (2026-11-30), waiting for the maintainer.
- **Context:** an AI client should be able to "add the violins of Nucleus (Kontakt)". The libraries are on the disk as the vendor's own files (`.nki`, `.nksn`), Kontakt has no API to load a file from the host, and other people have other plugins and libraries, or none. A simulated file drop (XDnD) onto Kontakt's window reached its drop target through Wine but was refused (Kontakt's library view; see PLUGIN_HOSTING.md).
- **Decision:**
  1. The unit of reuse is a **saved preset**: the plugin's own state (`getState` / CLAP state), as a project stores it, plus an optional description (`meta`: category, instrument, articulation, range, keyswitches, controllers, ...). Presets of every plugin are listed without loading them (the reader stops at `state_b64`), and one is put on a track in **one undo step** (`CommandBus::install_device`: a new device carrying parameters and state). Format 1 files keep working.
  2. **Which files exist** comes from **declarative definitions** (JSON, shipped in `assets/instrument-definitions/` plus a user folder): library sources (folders, or two named fields of a vendor's list file), include / exclude globs, naming rules by regular expressions, the plugin's names, and the steps shown to the person. No vendor, plugin or path is in the C++ code.
  3. A catalogue entry without a preset is loaded **once by a person** in the plugin's window and **captured**; afterwards it is one step. Baccan never parses, writes or synthesises a vendor's file format or plugin state, and does not click inside a plugin's window.
  4. **The state decides.** Beside it a preset keeps only the parameters set from Baccan (a plugin that has not processed them does not have them in its state), and applying it replaces the project's settings of that slot. Writing a full list of parameters back silenced a Kontakt instrument. Parameters that stand for MIDI controllers (VST3 `IMidiMapping` targets) are never saved nor written: reFX Nexus reports 0 for "MIDI CC 0|7" and writing it back silenced the plugin.
- **Consequences:** the first use of each instrument needs a person. Definitions and descriptions can be shared (docs/INSTRUMENT_DEFINITIONS.md); plugin states, vendor content, licence data and personal paths cannot. A captured Kontakt state restores its instrument and samples (checked on 30 November 2026 with one Nucleus patch, by measurement; the maintainer has still to confirm it by ear).

## D-029 — Headless is a mode of the one binary, not a second program (unreleased)

- **Status:** Proposed (2026-12-15), waiting for the maintainer.
- **Context:** scripts and AI agents should make, save and render songs on machines without a display or a sound card, including ARM64 boards (Raspberry Pi 5). `--mcp-stdio` already ran the MCP server without `SDL_Init`, and `--project … --export-wav` already rendered offline; the project host behind `project_new` / `project_open` (`ui::ProjectWorkflow`) lives in `baccan_ui` and uses ImGui for its window-side dialogs.
- **Decision:** headless use is `baccan-studio --mcp-stdio` (and the CLI flags), driven by `tools/baccan_ctl.py --headless` or any MCP client; no separate UI-less executable or `BACCAN_BUILD_UI=OFF` option for now. The same binary is built for x86_64 and aarch64; machine-specific code is chosen at compile time (`Vst3Host::kBundleArchDir`), and floating-point expressions are never contracted into FMA (`-ffp-contract=off`), so both CPUs compute the same samples. The Debian trixie container (`packaging/docker/Dockerfile.build`) is the reference build environment for ARM64. Tools that need the window refuse with a reason in a headless session (as before).
- **Consequences:** one code path for every project edit (invariant 3), no duplicated project host; the headless binary still links SDL3, OpenGL and Vulkan, so a server needs their runtime libraries but no display. A UI-less build would need the project host split out of `ProjectWorkflow` first.
