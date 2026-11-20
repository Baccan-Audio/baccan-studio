# Feature audit (after M20)

Date: 2026-11-20. Method: reading the code (data model, `CommandBus`, panels, engine, MCP tools),
not running every feature by hand. Legend: ✅ present · ◐ partial · ❌ missing. "Evidence" names
where to look. Use this file to decide the next milestones; update it when a gap is closed.

## 1. MIDI and notes

| Feature | State | Evidence / notes |
|---------|-------|------------------|
| Piano roll: add, move, resize, delete notes; multi-select; copy / cut / paste; duplicate; transpose (arrows, Shift = octave); velocity lane | ✅ | `piano_roll_view.cpp` (shortcuts, `EditVelocity`) |
| Snap 1/8 … 1 beat | ✅ | piano roll toolbar |
| **Quantize** (selection / clip), swing, groove, humanize | ❌ | no `quantize` anywhere in `src/` |
| Scale highlight / scale snap, ghost notes, chord tools | ❌ | not found |
| **CC, pitch-bend and aftertouch lanes** in clips | ❌ | `MidiNote` is the only event type in `ClipModel` |
| **MIDI recording** into a clip (live performance) | ❌ | recording is audio only (`RecordingSession`) |
| MIDI file import / export (`.mid`) | ❌ | no SMF code |
| MIDI input from hardware | ◐ | `handle_midi_message_rt` handles note on/off and CC 120/123 only; **no pitch bend, mod wheel, sustain pedal, aftertouch, program change** |
| MIDI routing | ◐ | all hardware MIDI goes to one "active" track (`active_midi_track_id`); no per-track input / channel |
| MIDI learn (map a controller to a parameter) | ❌ | zero references |

## 2. Audio clips

| Feature | State | Evidence / notes |
|---------|-------|------------------|
| Import WAV / MP3 / FLAC / Ogg, drag from the Browser, waveform in the clip | ✅ | `wav_io.cpp`, `BACCAN_WAV_PATH` drag and drop |
| Move, resize (right edge), delete, multi-select | ✅ | `timeline_view.cpp` |
| Time-stretch / varispeed per clip (`playback_rate`, `preserve_pitch`) | ◐ | model and DSP exist (`audio_stretch.*`); no UI to set them (FLP import and MCP only) |
| **Split clip**, **copy / paste / duplicate clips**, rename clip | ❌ | Timeline shortcuts are only Select all, Esc, Delete; no split command in `CommandBus` |
| Trim from the left edge | ❌ | `source_offset_beats` exists, but only the right edge can be dragged |
| **Fades, crossfades**, clip gain, normalize, reverse | ❌ | `ClipModel` has no gain or fade fields |
| Warp markers, comping (takes) | ❌ | not found |
| "+ Audio Clip" button | ◐ | creates a demo tone (`make_demo_ram_wav_clip`), a leftover; real import is drag and drop |

## 3. Timeline and arrangement

| Feature | State | Evidence / notes |
|---------|-------|------------------|
| Add / rename / mute / solo / arm / delete tracks; markers; loop region; snap; zoom | ✅ | `timeline_view.cpp`, M14 |
| Track reorder, duplicate, colour change, height | ❌ | no commands (`remove_track` is the only structural one) |
| Track groups / folders | ❌ | |
| **Tempo map** (tempo changes), **time-signature changes** | ❌ | one `bpm` and one signature in `TransportModel`; the signature is displayed but cannot be edited |
| Tempo automation | ❌ | automation targets are strip gain, pan and device parameters only |
| Automation editing in the UI | ◐ | the lane button cycles gain → pan → **one fixed device parameter** (id 3); any other parameter needs MCP / CLI (`set-automation`) |
| Automation recording (write / touch / latch) | ❌ | |
| Undo / redo | ✅ | `CommandBus`, 256 steps; no history panel |
| Vertical zoom, zoom to fit, scrub | ❌ | |

## 4. Mixer and routing

| Feature | State | Evidence / notes |
|---------|-------|------------------|
| Strips (1:1 with tracks), fader, pan, mute, solo, meters, 4 inserts, aux sends pre / post, master | ✅ | `mixer_view.cpp`, `audio_graph.cpp` |
| Audio input selection, record arm, input monitoring | ✅ | M17 |
| **Sidechain** | ❌ | zero references |
| **Group / bus tracks**, per-track output routing | ❌ | every source goes to the Master (SPEC RO invariants: 1:1 plus Aux only) |
| **Plugin delay compensation** | ❌ | VST3 ABI declares `getLatencySamples()`, the engine never uses it |
| Freeze / bounce in place, export stems per track | ❌ | stems exist only as the AI tool `ai_separate_stems` (3-band split of a clip) |
| Loudness / spectrum meters in the UI | ◐ | LUFS / FFT analysis exists in the AI layer (MCP `analyze`), not as a panel |
| Phase invert, trim, pan law, solo-safe | ❌ | |

## 5. Devices and plugins

| Feature | State | Evidence / notes |
|---------|-------|------------------|
| Built-in instruments: Multi-Wave Synth (unison, filter, LFO, glide), 16-pad Drum Machine and Sampler | ✅ | `plugins/baccan-synth`, `plugins/baccan-drums` |
| Built-in effects: Chorus, 3-band EQ and Drive, Compressor / Limiter, Delay, Reverb | ✅ | `plugins/baccan-fx`, `builtin.*` |
| Melodic sampler (play a sample across the keyboard), filter / phaser / flanger / distortion effects | ❌ | |
| CLAP, VST3, Windows plugins via yabridge; out-of-process hosting; state saved in the project; generic parameter UI | ✅ | M4, M10 |
| **Save / load user presets** (any plugin, including third-party) | ❌ | only factory presets (`preset_count()` / `load_preset()`); no "save preset" |
| LV2 hosting | ❌ | not hosted; common on Linux |
| Multi-output instruments, sidechain input on effects | ❌ | |
| Plugin search by category / favourites | ◐ | Browser has a text search; no categories or favourites |

## 6. Project and workflow

| Feature | State | Evidence / notes |
|---------|-------|------------------|
| New / Open / Save / Save As, recents, unsaved prompt, autosave and recovery, `.baccan` file type | ✅ | M20, D-013 |
| Export WAV (range, sample rate, 16 / 24 / 32f) | ✅ | M20 |
| Export MP3 / FLAC / Ogg, dither, normalization | ❌ | `write_wav_file` is the only writer |
| Project templates, project settings dialog (default tempo, sample rate) | ◐ | only "empty song" and "demo" |
| Self-contained project (audio embedded) | ❌ | planned: ZIP container, D-013 |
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

1. **Containers and codecs (M21, in progress):** `.baccan` archive with embedded audio, FFmpeg input for AAC / M4A / Opus / AIFF / …, export to FLAC / Ogg / Opus / MP3 / AAC (D-014).
2. **Everyday editing (M22):** timeline clip copy / paste / duplicate / **split** / left-edge trim, clip fades and gain, track reorder / duplicate / colour, quantize, MIDI recording, MIDI input completeness (pitch bend, mod wheel, sustain), user presets for every plugin.
3. **Mixing depth (M23):** group / bus tracks and output routing, sidechain, plugin delay compensation, freeze / bounce, export stems, LUFS / spectrum panels.
4. **Musical structure (M24):** tempo map and signature changes, tempo automation, automation editor for any parameter plus automation recording, CC / pitch-bend lanes, MIDI import / export, MIDI learn.
5. **Reach (later):** LV2, themes, customizable shortcuts, melodic sampler.
