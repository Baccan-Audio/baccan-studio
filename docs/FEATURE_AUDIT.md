# Feature audit (after M20)

Date: 2026-11-20 (statuses updated after M21 and M22). Method: reading the code (data model, `CommandBus`, panels, engine, MCP tools),
not running every feature by hand. Legend: ✅ present · ◐ partial · ❌ missing. "Evidence" names
where to look. Use this file to decide the next milestones; update it when a gap is closed.

## 1. MIDI and notes

| Feature | State | Evidence / notes |
|---------|-------|------------------|
| Piano roll: add, move, resize, delete notes; multi-select; copy / cut / paste; duplicate; transpose (arrows, Shift = octave); velocity lane | ✅ | `piano_roll_view.cpp` (shortcuts, `EditVelocity`) |
| Snap 1/8 … 1 beat | ✅ | piano roll toolbar |
| **Quantize** (selection / clip) | ✅ | M22: `CommandBus::quantize_notes`, Piano Roll button / `Ctrl+U`, MCP `midi_quantize` |
| Swing, groove, humanize | ❌ | not started |
| Scale highlight / scale snap, ghost notes, chord tools | ❌ | not found |
| **CC, pitch-bend and aftertouch lanes** in clips | ◐ | M25 stage 4 + M26: CC, pitch-bend and channel-pressure lanes (`ClipModel::controllers`, Piano Roll lane menu, SMF round trip); polyphonic pressure ❌ |
| **MIDI recording** into a clip (live performance) | ✅ | M22: arm an Instrument track, **Record**; RT capture at audio-block resolution |
| MIDI file import / export (`.mid`) | ◐ | M25 stage 2: `core/midi_file.*`, File menu, MCP `midi_import` / `midi_export`; notes, tempo, signatures (controllers and bend in stage 4) |
| MIDI input from hardware | ◐ | M22: notes, pitch bend, mod wheel, sustain; M26: channel pressure (built-in synth, CLAP via MIDI events, VST3 via `IMidiMapping`); no polyphonic pressure / program change |
| MIDI routing | ◐ | all hardware MIDI goes to one "active" track (`active_midi_track_id`); no per-track input / channel |
| MIDI learn (map a controller to a parameter) | ✅ | M25 stage 5: `audio/midi_learn.*`, right-click *MIDI learn* on knobs / faders / pan / sends, mappings in the project; absolute CCs only |

## 2. Audio clips

| Feature | State | Evidence / notes |
|---------|-------|------------------|
| Import WAV / MP3 / FLAC / Ogg (+ AAC, ALAC, Opus, WMA, AIFF, … via FFmpeg), drag from the Browser, waveform in the clip | ✅ | `wav_io.cpp`, `BACCAN_WAV_PATH` drag and drop |
| Move, resize (right edge), delete, multi-select | ✅ | `timeline_view.cpp` |
| Time-stretch / varispeed per clip (`playback_rate`, `preserve_pitch`) | ◐ | model and DSP exist (`audio_stretch.*`); no UI to set them (FLP import and MCP only) |
| **Split clip**, **copy / paste / duplicate clips**, rename clip | ✅ | M22: `Ctrl+B`, `Ctrl+C/X/V/D`, clip menu; MCP `clip_*` |
| Trim from the left edge | ✅ | M22: drag the left edge, `clip_trim_start` |
| **Fades**, clip gain | ✅ | M22: handles + sliders, applied in playback and export; crossfades, normalize, reverse ❌ |
| Warp markers, comping (takes) | ❌ | not found |
| "+ Audio Clip" demo button | ✅ | M22: removed; import by drag and drop from the Browser |

## 3. Timeline and arrangement

| Feature | State | Evidence / notes |
|---------|-------|------------------|
| Add / rename / mute / solo / arm / delete tracks; markers; loop region; snap; zoom | ✅ | `timeline_view.cpp`, M14 |
| Track reorder, duplicate, colour change | ✅ | M22: track header menu; track height ❌ |
| Track groups / folders | ❌ | |
| **Tempo map** (tempo changes), **time-signature changes** | ✅ | M25 stage 1 (D-017): `core::TempoMap`, tempo strip in the Timeline ruler, MCP `tempo_*` / `signature_*` |
| Tempo automation | ◐ | tempo points with ramps edit the tempo map (M25 stage 1); knob-style automation lane for tempo not needed |
| Automation editing in the UI | ✅ | every lane shown, *Add…* menu (volume, pan, send levels, any device parameter), add / drag / delete points, delete one or all lanes; curve shapes ❌ |
| Automation recording (write / touch / latch) | ◐ | M25 stage 3: Write and Touch (`AutomationRecorder`, lane override in the engine); latch ❌, no live preview of the curve while recording |
| Undo / redo | ✅ | `CommandBus`, 256 steps; no history panel |
| Vertical zoom, zoom to fit, scrub | ❌ | |

## 4. Mixer and routing

| Feature | State | Evidence / notes |
|---------|-------|------------------|
| Strips (1:1 with tracks), fader, pan, mute, solo, meters, 4 inserts, aux sends pre / post, master | ✅ | `mixer_view.cpp`, `audio_graph.cpp` |
| Audio input selection, record arm, input monitoring | ✅ | M17 |
| **Sidechain** | ✅ | M24 stage 2: `DeviceInstanceModel::sidechain_track_id`, `ProcessContext::sidechain_l/r`, Bus Compressor, CLAP second input port, VST3 aux bus, MCP `plugin_set_sidechain` |
| **Group / bus tracks**, per-track output routing | ✅ | M24 stage 1 (D-016): `Group` track kind, `output_track_id`, mixer *Out:* selector, track menu, MCP `track_set_output` / `track_group` |
| **Plugin delay compensation** | ✅ | M24 stage 3: `AudioDevice::latency_samples()`, per-edge delay lines in `GraphPlan`, CLAP / VST3 hosts, export alignment; sidechain keys and live monitoring not compensated |
| Freeze, render in place (track or selected clips), clip mute, export stems per track | ✅ | M24 stage 4: `audio/track_render.*`, `TrackModel::frozen`, `ClipModel::muted`, File ▸ Export Stems…, MCP `track_freeze` / `track_bounce` / `clip_set_muted` / `export_stems` |
| Loudness / spectrum meters in the UI | ✅ | M24 stage 5: `core/loudness.*` (BS.1770-4), `audio/master_analysis.*`, Loudness panel, MCP `baccan://master/loudness` |
| Phase invert, trim, pan law, solo-safe | ❌ | |

## 5. Devices and plugins

| Feature | State | Evidence / notes |
|---------|-------|------------------|
| Built-in instruments: Multi-Wave Synth (unison, filter, LFO, glide), 16-pad Drum Machine and Sampler | ✅ | `plugins/baccan-synth`, `plugins/baccan-drums` |
| Built-in effects: Chorus, 3-band EQ and Drive, Compressor (with a soft limiter stage, not a brickwall), Limiter (look-ahead true-peak brickwall), Delay, Reverb | ✅ | `plugins/baccan-fx`, `builtin.*` |
| Preset player: sound packs and SFZ instruments (subset) | ✅ (unreleased) | [PLAYER.md](PLAYER.md) |
| Melodic and multisample sampler (Baccan Sampler: record, slice, zones) | ✅ (unreleased) | [SAMPLER.md](SAMPLER.md) |
| Filter / phaser / flanger / distortion effects | ❌ | |
| CLAP, VST3, Windows plugins via yabridge; out-of-process hosting; state saved in the project; generic parameter UI | ✅ | M4, M10 |
| **Save / load user presets** (any plugin, including third-party) | ✅ | M22: Presets… menu, `plugin_save_preset` / `plugin_list_presets` |
| LV2 hosting | ❌ | not hosted; common on Linux |
| Multi-output instruments, sidechain input on effects | ◐ | sidechain input done (M24 stage 2: Bus Compressor, CLAP, VST3); multi-output instruments not |
| Plugin search by category / favourites | ◐ | Browser has a text search; no categories or favourites |

## 6. Project and workflow

| Feature | State | Evidence / notes |
|---------|-------|------------------|
| New / Open / Save / Save As, recents, unsaved prompt, autosave and recovery, `.baccan` file type | ✅ | M20, D-013 |
| Export WAV (range, sample rate, 16 / 24 / 32f) | ✅ | M20 |
| Export MP3 / FLAC / Ogg / Opus / AAC | ✅ | M21 (FFmpeg); dither, normalization ❌ |
| Project templates, project settings dialog (default tempo, sample rate) | ◐ | only "empty song" and "demo" |
| Self-contained project (audio embedded) | ✅ | M21: `.baccan` container, D-014 |
| Import: FL Studio `.flp` | ✅ | M16 |
| Import: MIDI files, other DAW formats (Ableton, Reaper, Ardour) | ❌ | |

## 7. UI and platform

| Feature | State | Evidence / notes |
|---------|-------|------------------|
| Docking, detaching panels (X11), layouts, GPU rendering (Vulkan / OpenGL), HiDPI | ✅ | M1, M13 |
| Native Wayland | ◐ | panels float in the main window; plugin editors via XWayland (D-012) |
| Customizable keyboard shortcuts | ❌ | fixed in code |
| Themes (light / other colour schemes), UI localization | ❌ | one dark theme, English only |
| Accessibility (screen reader, keyboard-only operation) | ❌ | Dear ImGui limitation |
| Tap tempo, time-signature editor, metronome settings (volume, sound) | ❌ | only on / off click |
| Ableton Link / OSC / MIDI clock sync | ❌ | |

## 8. Already strong (differentiators)

- Whole-session control by AI / scripts through MCP and the CLI; every action undoable.
- Real-time-safe engine with PipeWire / JACK and direct ALSA; out-of-process plugin sandbox.
- Windows plugins through yabridge, FL Studio import, multi-input recording with count-in and punch.

## 9. Suggested order

1. **Containers and codecs (M21, done):** `.baccan` archive with embedded audio, FFmpeg input for AAC / M4A / Opus / AIFF / …, export to FLAC / Ogg / Opus / MP3 / AAC (D-014).
2. **Everyday editing (M22, done):** timeline clip copy / paste / duplicate / **split** / left-edge trim, clip fades and gain, track reorder / duplicate / colour, quantize, MIDI recording, MIDI input completeness (pitch bend, mod wheel, sustain), user presets for every plugin.
3. **Expressive editing (M23, implemented):** glide notes, Reset / Type value on every control, merge clips.
4. **Mixing depth (M24):** group / bus tracks and output routing, sidechain, plugin delay compensation, freeze / bounce, export stems, LUFS / spectrum panels.
5. **Musical structure (M25):** tempo map and signature changes, tempo automation, automation editor for any parameter plus automation recording, CC / pitch-bend lanes, MIDI import / export, MIDI learn.
6. **Reach (later):** LV2, themes, customizable shortcuts.
