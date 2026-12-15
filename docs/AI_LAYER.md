# AI layer — the embedded MCP server

> Normative requirements: [SPEC.md §10](../SPEC.md#10-ai-layer).

External AI assistants, scripts and extensions control Baccan through the Model Context Protocol. No model
runs inside the application ([D-027](DECISIONS.md#d-027--no-generative-ai-inside-the-application-unreleased)).

```mermaid
flowchart TB
    Agent["External AI agents (IDE, desktop, scripts)"] -- "MCP / JSON-RPC 2.0" --> MCP["McpServer (dedicated thread)"]
    MCP --> CB["CommandBus"]
    MCP --> DSP["DSP helpers (model-free)"]
    DSP --> CB
    CB --> PM["ProjectModel (Undo/Redo)"]
```

## Layer 1 — Embedded MCP server (M5)

- Implements the [Model Context Protocol](https://modelcontextprotocol.io/) over JSON-RPC 2.0.
- Dedicated service thread; transports: **stdio**, **Unix socket**, **local HTTP** on `127.0.0.1` (Streamable HTTP `POST /mcp` + legacy SSE `GET /sse`; off by default, see [SETTINGS.md](SETTINGS.md#mcp-http-transport)).
- The server (socket + HTTP) can be enabled/disabled and configured in **Settings → MCP**.
- An internal client also exists (for extensions).
- **Every mutation goes through the `CommandBus`**: thread safety is guaranteed and every AI action can be undone.
- **Main-thread dispatch (GUI):** the Unix-socket service thread never touches `ProjectModel` directly. Requests are queued and executed by `McpServer::pump_main_thread_requests()`, called once per UI frame, so MCP mutations cannot race with panels reading the model. Headless/stdio and unit tests dispatch inline.
- **Socket ownership:** `start_unix_socket_server()` refuses a path on which another live instance is listening (use `--mcp-socket=PATH`), replaces only stale sockets, and `stop()` unlinks the file only if it is still the one it created.

### Rules every tool follows

- **Anything a person can do, a client can do** (AGENTS.md invariant 8). `tools/list` describes every argument;
  `resources/templates/list` the addresses that take an id.
- **No silent success.** An argument the tool does not know refuses the call; a value limited to a range is
  listed in `clamped`; a setter that finds the project already as asked answers `ok` with `changed: false`.
- **No silent failure.** Every refusal has an `error` naming what is missing (with the tracks, clips or
  markers there are), the wrong kind of target, or what the tool needs.
- Every change is a `CommandBus` step; `command_undo` / `command_redo` say which step they took and
  `baccan://history` lists them. Consecutive changes of one parameter share a step (`merge: false` keeps them apart).

### Writing a song

| Tool | Does |
|------|------|
| `project_new`, `project_open`, `project_save` | A blank project or a demo, open, save. Unsaved work is dropped only with `discard_changes: true` |
| `track_create`, `plugin_load`, `sampler_load`, `player_load`, `drums_set_pad_sample` | Tracks, instruments, effects and their sounds |
| `clip_create_midi`, `clip_create_audio`, `clip_move`, `clip_set_length`, `clip_trim_start`, `clip_split`, `clip_merge`, `clip_duplicate`, `clips_delete` | Arrange; `clip_move` also sends clips to another track |
| `midi_add_notes`, `midi_update_notes`, `midi_delete_notes` | Notes of an existing clip, ids kept; one change for many (`transpose`, `move_beats`, `velocity_delta`...) or one per note |
| `plugin_set_param`, `plugin_set_params_batch`, `plugin_load_preset` | Sound design: `normalized_value`, or `value_text` as the parameter shows it ("1.2 kHz", "Low Pass 24"). Switches list `choices` in the parameters resource |
| `mixer_set_strip`, `send_set_routing`, `track_group`, `plugin_set_sidechain`, `automation_set_lane`, `automation_clear_all` | Mix |
| `audio_analyze` | Offline render of a track or the Master: peak, true peak, RMS, LUFS, overs, correlation, third-octave spectrum (what Meter, Spectrum and Vectorscope show) |
| `audio_waveform` | Peaks of a clip or sampler zone and the nearest zero crossing |
| `export_mix`, `export_stems`, `export_video`, `midi_export` | Files |
| `sampler_spread_keys`, `sampler_move_slice` (sliced samplers only), `drums_update_pad`, `player_cancel`, `transport_audition` | The remaining editor actions |
| `midi_edit_controller_point` | Add, move or delete one point of a controller curve |
| `audio_preview`, `transport_panic` | Play a file or a clip for the person to hear; release stuck notes and stop previews |
| `analyzer_read` | The live readings of a Baccan Meter (peaks, hold, RMS, true peak, overs; its `reset` parameter clears them), a Bus Compressor or a Limiter (`reset: true` clears their maxima). The Limiter reports its ceiling, input and output true peaks, gain reduction, `over` / `overs` / `safety_clips`, the look-ahead and its latency, the output loudness and `bypassed` |
| `autosave_recover`, `autosave_discard` | Crash recovery (`baccan://autosaves`) |
| `extension_action_run` | The Extensions menu (`baccan://extensions`); needs the window, refused over HTTP |
| `plugin_scan` | Look for installed plugins again, as Settings → Plugins; needs the window |
| `layout_list`, `layout_save`, `layout_load`, `layout_rename`, `layout_delete`, `layout_reset` | Named layouts of the panels, as View → Layouts ([UI_WINDOWING.md](UI_WINDOWING.md#layouts)). `layout_save` overwrites only with `replace: true`; save, load and reset need the window; changes are refused over HTTP (as `settings_set`). `baccan://layouts`, and `baccan://window` for the main window's size and state |

Positions in a clip count from the first sample it plays, in `audio_waveform`, `audio_clip_info`,
`audio_clip_edit` and `audio_preview` alike; in a sampler zone they count the file. `snap_to_zero` moves
the given positions to zero crossings. A `value_text` in a unit the parameter does not use is refused.
`export_mix` takes an absolute path and a standard sample rate. What is still out of reach is listed in
[AUDIT_MCP.md](AUDIT_MCP.md).

`baccan://player/map` gives the keys and velocities of every player zone. `tools/test_mcp_song.py` makes a song
from nothing with every first-party plugin through these tools and is part of `ctest`.

### The command line

`tools/baccan_ctl.py` reaches **every tool and resource**: `tools [WORD]`, `do TOOL --argument value ...`,
`call TOOL '{json}'`, `resources`, `read URI`, and `batch FILE` (one JSON step per line, later steps use
earlier replies as `$id.field`). It talks to the running application; without one it stops, unless
`--headless` (or `--binary`) asks for a separate session with a temporary configuration, which loses its
project unless a step saves it. That session runs `--binary`, `$BACCAN_BINARY`, the checkout's build, or
`baccan-studio` on `PATH`; `--log FILE` keeps its stderr. Headless use on a server or a Raspberry Pi:
[HEADLESS.md](HEADLESS.md).

```bash
python3 tools/baccan_ctl.py do midi_update_notes --track-id 2 --clip-id 1 --transpose 12
```

### Resources (read-only)

| URI | Content |
|-----|---------|
| `baccan://project/summary` | BPM, time signature, length, track list (Audio, Instrument, Aux), transport state, `play_scope` (the whole song, or the clip playing alone), the project `file` (null when never saved) and `unsaved_changes` |
| `baccan://tracks/{track_id}` | Kind, clips, MIDI notes, strip parameters, active Sends, plugin chain |
| `baccan://plugins/{instance_id}/parameters` | Plugin parameters: id, name, normalized value, display string (e.g. `Cutoff: 1240 Hz`) |
| `baccan://settings` | Application settings: audio, MIDI, plugins, MCP, UI, library |
| `baccan://autosaves` | Autosaves left by instances that did not close cleanly |
| `baccan://extensions` | Actions that extensions added to the menu |
| `baccan://layouts` | Named layouts of the panels (name, file, date, window size then, panels shown / hidden / in their own windows), the files that could not be read with the reason, the most kept (50), the one loaded last |
| `baccan://window` | The main window: size and pixel size, maximised, full screen, position (not on Wayland), video driver, UI scale; `saved` = what the next start opens with. `available: false` with the reason in a headless session |
| `baccan://mixer/routing` | Source → Send (Pre/Post) → Aux → Master matrix, recent Peak/RMS levels in dBFS |
| `baccan://analysis/harmony` | Key, chords per bar and progression of the project's MIDI; select with `?tracks=1,2&clips=3` ([Project harmony](#project-harmony)) |
| `baccan://player/credits` | Every preset player: the loaded sound (authors, source, licence, requests, what was not reproduced) and the author, source and licence of every sample in use ([Preset player](#preset-player-m31)) |
| `baccan://sampler/zones` | Every Baccan Sampler: layout, credits, and each zone (file, key and velocity ranges, root, tune, points, loop, flags, `credit`) ([Sampler](#sampler-m30)) |
| `baccan://drums/pads` | Every drum machine: its 16 pads (index, name, MIDI note), the sample each holds (file, path, `missing`, clean-up, duration, `credit`) and the ids of the pad's sample parameters ([Drum pads](#drum-pads-m29)) |

### Drum pads (M29)

| Tool | Arguments | Notes |
|------|-----------|-------|
| `drums_set_pad_sample` | `track_id`, `pad` (index 0–15, MIDI note 36–51 or name such as `closed_hat`), `audio_path`, optional `remove_dc`, `trim_silence`, `normalize`, `fade`, `author`, `source`, `licence` | The pad plays the file instead of its synth voice. One undo step. Errors (unreadable file, not a drum machine, frozen track, bad pad) change nothing. A relative path resolves in the app's working directory; CLI `drums set-pad TRACK PAD FILE [--trim --normalize --remove-dc --fade]` sends an absolute one |
| `drums_clear_pad_sample` | `track_id`, `pad` | Gives the synth voice back. One undo step. CLI `drums clear-pad TRACK PAD` |

**Designing drum sounds without a model.** An assistant shapes the synth voices with `plugin_set_param` / `plugin_set_params_batch` on `baccan.drums` (parameters 0–19: *Kick Pitch*, *Snare Snappy*, *Hat Decay*, …; read them from `baccan://plugins/{instance_id}/parameters`) or starts from a factory kit with `plugin_load_preset`. Pads with a sample have four more parameters each (*Kick Sample Gain / Tune / Start / Decay*, …). Factory kits leave the pads' samples and sample parameters alone. A synth voice can be turned into a sample for another pad by rendering it: put a note in a MIDI clip, bounce the track, `clip_save_sample`, then `drums_set_pad_sample`.

### Preset player (M31)

Macros and factory presets are `baccan.player`'s parameters (`plugin_*` tools). Instruments are loaded with their own tools ([PLAYER.md](PLAYER.md)); a load is one undo step.

| Tool | Does | CLI (`tools/baccan_ctl.py player ...`) |
|------|------|-----|
| `player_library` | instruments of the sound folders by name and category (`category`, `query`), counts per category, refused packs with the reason | `list [WORDS] [--category C]` |
| `player_load`, `player_status` | load by path, or by the shown or file name (new track without `track_id`); returns credits and differences | `load PATH [ID]`, `load --name NAME`, `status` |
| `player_load_preset` | an instrument's own preset | `preset TRACK NAME` |
| `player_open_editor` | show the window (`sound`, `map`, `about`, `downloads` for *Get sounds*, or a browser category) | `open TRACK [VIEW]` |
| `player_sound_downloads` | verified libraries that can be installed: authors, licence, sizes, `available` / `installed` / `conflict`; nothing is downloaded | `downloads` |
| `player_sound_install` | download (or read a local `archive`), verify SHA-256 and install one library; needs `consent: true`; not an undo step (user data, not the project) | `install ID --yes [--archive ZIP]` |
| `player_sound_status` / `player_sound_cancel` | follow or stop the install (cancelling removes its temporary files) | `install-status`, `install-cancel` |

`player credits` prints who made the loaded sounds and what they ask.

### Preset library and instrument catalogue

Third-party instruments and their presets, for any plugin (CLAP, VST3, Windows plugins through yabridge,
first-party ones). A saved preset holds the plugin's own state plus an optional description (`info`):
`description`, `category`, `tags`, `instrument`, `articulation`, `family`, `library`, `range_low` /
`range_high` (MIDI notes), `keyswitches` (`[{note, name}]`), `controllers` (`[{cc, name}]`). The catalogue lists
the instrument files of installed libraries, found by declarative definitions
([INSTRUMENT_DEFINITIONS.md](INSTRUMENT_DEFINITIONS.md)); nothing vendor-specific is in the code.

| Tool | Does | CLI (`tools/baccan_ctl.py ...`) |
|------|------|-----|
| `preset_library` | every saved preset of every plugin without loading any: `available`, else `reason` (plugin not installed, scan failed, source file gone); filters `query`, `plugin_id`, `category`, `tag`, `library`, `available_only` | `presets list [WORDS]` |
| `preset_apply` | a preset on a track in **one undo step**, loading its plugin when the slot does not hold it (no `track_id`: a new instrument track) | `presets apply ID [--track T]` |
| `plugin_save_preset` | saves a slot's sound; `info` describes it; refused while the plugin loads; returns `preset_id` | `presets save NAME --track T [flags]` |
| `preset_set_info`, `preset_delete` | change a preset's description (merge, `null` removes a field); delete its file | `presets info ID ...`, `presets delete ID` |
| `instrument_catalog` | catalogue entries with `status` **ready** (a preset holds it), **needs_capture**, **unavailable** (+ `reason`), names and fields from paths; `rescan` | `instrument list [WORDS]` |
| `instrument_load` | ready: the preset in one step; needs capture: the plugin on a track, its window opened, the file and the steps for the person, and the `next` call | `instrument load ID [--track T]` |
| `instrument_capture` | saves what the plugin holds as the entry's preset with its names filled in; refused while loading or when the state size has not changed since `instrument_load` or, when the plugin was still starting then, since `plugin_open_editor` first opened it (`force`); otherwise a `warning` says nothing could be compared | `instrument capture ID --track T` |

Resources: `baccan://presets/library` (every preset) and `baccan://instruments/catalog` (definitions,
libraries, counts by status, definition errors). `plugin_open_editor` also opens a third-party plugin's own
window. Parameters that stand for MIDI controllers (VST3 `IMidiMapping` targets such as Nexus's "MIDI CC 0|7")
are marked `midi_controller: true` in `baccan://plugins/{instance_id}/parameters` and are never stored in
presets ([D-028](DECISIONS.md#d-028--third-party-instruments-through-saved-plugin-states-and-declarative-definitions-unreleased)).

"Add the violins of Nucleus": `instrument_catalog {query: "violins nucleus"}` → pick an entry → `instrument_load`.
When it is ready that is all; otherwise ask the person to load the named file in the plugin, then
`instrument_capture`. Baccan cannot see inside a third-party plugin: a capture holds whatever it had loaded.

### Sampler (M30)

The sound (envelopes, filter, drive, LFOs, modulation matrix, voices) is `baccan.sampler`'s parameters: `plugin_set_param`, `plugin_set_params_batch`, `plugin_load_preset`. The samples are zones, with their own tools ([SAMPLER.md](SAMPLER.md)); each change is one undo step.

| Tool | Does | CLI (`tools/baccan_ctl.py sampler ...`) |
|------|------|------|
| `sampler_load` | one file across the keyboard (new sampler track without `track_id`) | `load FILE [--track ID] [--author ...]` |
| `sampler_add_samples` | multisample: a zone per file around its pitch | `add FILE...` |
| `sampler_set_zone`, `sampler_clear_zone` | add, change, credit or remove zones | `set-zone`, `clear-zone` |
| `sampler_slice` | slices on consecutive keys, optional MIDI clip | `slice TRACK` |
| `sampler_send_clip` | what an audio clip plays, into a sampler | `send-clip TRACK CLIP` |
| `sampler_record` | record an input or the live mix into a sampler | `record start\|stop\|status\|cancel` |
| `sampler_resample` | render the loop region (or a range) of a track or the Master | `resample` |
| `sampler_open_editor` | show the window, optionally on a mode or section | `open TRACK [VIEW]` |

`sampler credits` prints who made the sounds of every sampler and drum machine. `audio_clip_info`, `audio_clip_edit` and `audio_editor_open` take `zone_id` instead of `clip_id` to work on a zone's sample.

### Tools

| Tool | Arguments | Notes |
|------|-----------|-------|
| `transport_set_state` | `playing`, `bpm`, `position_beats` | |
| `track_create` | `name`, `kind`, `color` | `kind` ∈ `instrument`, `audio`, `aux` |
| `track_rename` | `track_id`, `name` | |
| `project_set_title` | `title` | Project title stored in the file and shown in the status bar (not the file name). One undo step; empty titles are rejected. CLI `title "My Song"` |
| `project_save` | `path` (optional) | No `path`: saves to the current file (File > Save); fails while the project was never saved or comes from a legacy `.baccan.json`. With `path`: Save As (`.baccan` appended, relative paths resolve in the app's working directory) and the file becomes the current project (modified flag, recent projects). Returns the `path` written. Headless (`--mcp-stdio`) a `path` is required. CLI `save [PATH]` |
| `track_remove` | `track_id` | Also removes Sends targeting the track |
| `clip_create_midi` | `track_id`, `start_beat`, `length_beats`, `notes_array` | Note positions are relative to the clip start. A note is `{pitch, start_beat, length_beats}` with optional `velocity` (default 100), `bend_start`, `bend_end`: `pitch` and `velocity` are whole numbers (0–127, 1–127). Any wrong, missing or unknown field refuses the whole clip with the note's index; a length under 0.05 beats becomes 0.05 and is listed in `clamped` |
| `clip_create_audio` | `track_id`, `audio_path`, `start_beat`, `length_beats`, `source_offset_beats`, `follow_tempo`, `source_bpm` | Audio file on an Audio track; `length_beats` defaults to file length at the current tempo. With `follow_tempo` the clip follows the project tempo (D-022), `source_bpm` saying what the file was made at (else the current tempo) |
| `clip_delete` | `track_id`, `clip_id` | |
| `clip_split` | `track_id`, `clip_id`, `at_beat` | Returns `new_clip_id` (the right-hand clip). `at_beat` is a beat of the timeline, more than 0.0625 beats inside both ends of the clip. A refusal says why (the clip's span, or the track's clips when the id is wrong) |
| `clip_duplicate` | `clips` (`[{track_id, clip_id}]`), `offset_beats` | Copies right after the selection (or shifted). All or nothing: a missing clip or a frozen track refuses |
| `clip_paste` | `clips`, `at_beat`, `target_track_id` | Copies keep their spacing; MIDI → instrument, audio → audio tracks. All or nothing: a clip that does not fit its destination, or a frozen one, refuses |
| `clip_rename` | `track_id`, `clip_id`, `name` | |
| `clip_trim_start` | `track_id`, `clip_id`, `new_start_beat` | Left-edge trim, right edge stays; 0 or more, before the clip's end. Returns `start_beat`, with `clamped` when the audio does not reach that far back |
| `clip_set_audio_params` | `track_id`, `clip_id`, `gain_db`, `fade_in_beats`, `fade_out_beats` | Audio clips; applied in playback and export |
| `clip_set_tempo` | `track_id` + `clip_id` or `clips`; `follow_tempo`, `preserve_pitch`, `source_bpm` | Audio clips and the project tempo (D-022), one undo step; returns `changed` and each clip's settings. `baccan://tracks/{track_id}` reports `follow_tempo`, `source_bpm` and, while following with the pitch kept, `tempo_stretch` (`not_stretched` / `rendering` / `ready` / `failed`). CLI `clip tempo T:C ... [--follow\|--no-follow] [--keep-pitch\|--no-keep-pitch] [--source-bpm B]` |
| `clip_merge` | `track_id`, `clip_ids` | Merges into the leftmost clip (returns its `clip_id`); MIDI always, audio only when seamless pieces of one source |
| `track_merge_clips` | `track_id` | "Merge all": MIDI → one clip, audio → every seamless run; returns `merged_away` |
| `midi_set_glide` | `track_id`, `clip_id`, `note_ids`, `bend_start`, `bend_end` | Semitones (±48) from the note's pitch at its start / end; 0, 0 = plain note. `clip_create_midi` items accept the same keys; `project_get` notes report them when non-zero |
| `midi_quantize` | `track_id`, `clip_id`, `grid_beats`, `strength`, `note_ids` | Omitted `note_ids` = all notes; `strength` 0 to 1. Unknown ids and frozen tracks are refused; returns `changed` (false when every note was already on the grid) |
| `track_create` | `name`, `kind` (`instrument` \| `audio` \| `aux` \| `group`), `color` | `group` = bus track (M24) |
| `track_set_output` | `track_id`, `output_track_id` | Routes a Source / Group track to a Group (0 = Master); loops and non-Group targets are rejected. `baccan://mixer/routing` reports `output_track_id` per track |
| `track_group` | `track_ids`, `name` | New Group where the first track is, all given tracks routed into it; returns `group_track_id` |
| `plugin_set_sidechain` | `track_id` (0 = Master) + `slot_index`, or `instance_id`; `key_track_id` | Keys an FX insert from a Source track (0 clears). Only for plugins with `supports_sidechain` (catalog / parameters resource; first-party: Baccan Bus Compressor). Key = the track's signal after its inserts, before its fader |
| `track_freeze` / `track_unfreeze` | `track_id` (+ `tail_beats`, default 4) | Freeze renders the track after its inserts (before the fader) into the project's recordings folder and plays it instead of the instrument and inserts; clips and devices stay locked until unfrozen. One undo step each |
| `track_bounce` | `track_id`, `tail_beats`, `clip_ids` | Render in place: same render into an audio clip on a new Audio track below the original (fader, pan, output, sends and their automation copied); the original is muted, or with `clip_ids` only those clips are rendered and muted. Returns `new_track_id` |
| `clip_set_muted` | `clips`, `muted` | Mutes (deactivates) or unmutes clips, one undo step |
| `export_stems` | `directory`, `format` (wav16 \| wav24 \| float32 \| flac \| ogg \| opus \| mp3 \| aac), `sample_rate`, `include_master`, `include_groups`, `include_aux` | One file per Source / Group / Aux track (post-fader, aligned, mute and solo ignored) plus the Master mix; returns the files |
| `loudness_reset` | - | Restarts the Master loudness measurement. Read the values from the resource `baccan://master/loudness`: `momentary_lufs`, `short_term_lufs`, `integrated_lufs`, `loudness_range_lu`, `true_peak_dbtp`, `sample_peak_dbfs`, `spectrum` (64 bands, 20 Hz to 20 kHz); `null` = not measurable yet |
| `track_move` | `track_id`, `to_index` | Reorders the track list (it does not pan): index within the source or aux group, a whole number from 0. Returns the `index` the track ended at; one past the last place is limited and listed in `clamped`. A move that would change nothing is an error saying where the track is |
| `track_duplicate` | `track_id` | Source tracks; returns `new_track_id` |
| `track_set_color` | `track_id`, `color_hex` or `color_rgba` | `color_hex` is `"#RRGGBB"` or `"#RRGGBBAA"`; `color_rgba` is the number 0xRRGGBBAA. A fully transparent colour (alpha 0: what 0xRRGGBB or 0 turn into) is refused |
| `plugin_list_presets` | `track_id`, `slot_index` (or `instance_id`) | Factory and user presets of the slot's plugin (user ones with `preset_id` and `info`) |
| `plugin_save_preset` | `track_id`, `slot_index`, `name`, `info` | User preset: the plugin's state plus the parameters set from Baccan, or every parameter for a device without a state; same name replaces. See [Preset library](#preset-library-and-instrument-catalogue) |
| `plugin_delete_preset` | `track_id`, `slot_index`, `name` | |
| `track_arm` | `track_id`, `armed` | Record arm (Audio tracks: record the input; Instrument tracks: record played MIDI) |
| `track_set_input` | `track_id`, `first_input` (1–8), `stereo`, `monitor` | See [RECORDING.md](RECORDING.md) |
| `transport_record` | `action` (`start`/`stop`), `count_in`, `punch` | Records every armed Audio track (take → WAV + clip) and the notes played on an armed Instrument track (→ MIDI clip) |
| `transport_set_loop` | `enabled`, `start_beat`, `end_beat` | Loop region (omitted fields kept) |
| `transport_set_play_scope` | `scope` (`song` / `clip`), `track_id`, `clip_id` | Play everything, or repeat one MIDI clip with its track alone (the Piano Roll's *Song / Clip*). Not saved, ignored by exports; `play_scope` in `baccan://project/summary`; CLI `play-scope` |
| `marker_add` | `beat`, `name`, `color` | Timeline section marker; markers are listed in `baccan://project/summary` |
| `marker_update` | `marker_id`, `beat`, `name`, `color` | Move / rename / recolour |
| `marker_delete` | `marker_id` | |
| `video_set` | `path`, `start_beat`, `offset_seconds`, `opacity` | The project's video for scoring to picture (0.2, [VIDEO.md](VIDEO.md)); omitted fields kept; a new `path` is opened first and refused with the reason when it cannot play. `video` in `baccan://project/summary`; CLI `video set` |
| `video_clear` | — | Removes the video; CLI `video clear` |
| `video_import_sound` | — | The video's sound on a new audio track, lined up with the picture; returns `track_id`, `clip_id`; CLI `video import-sound` |
| `lyrics_set_text` | `text`, `start_beat`, `line_beats` | The song's lyrics for the Teleprompter (0.2, [LYRICS.md](LYRICS.md)), one line per non-empty line; lines that stay keep their timing, new ones follow the line before them. `lyrics` in `baccan://project/summary`; CLI `lyrics set` |
| `lyrics_line_add` | `start_beat`, `length_beats`, `text` | One line; returns `line_id`; CLI `lyrics add` |
| `lyrics_line_update` | `line_id`, `start_beat`, `length_beats`, `text` | Move / resize / retype (omitted fields kept); CLI `lyrics move`, `lyrics length`, `lyrics text` |
| `lyrics_line_delete` | `line_id` | CLI `lyrics rm` |
| `lyrics_clear` | — | Removes every line; CLI `lyrics clear` |
| `settings_set` | `patch` or `path` + `value` | Changes application settings (merge-patch; refused over the HTTP transport); read them from `baccan://settings` — see [SETTINGS.md](SETTINGS.md). An unknown setting, a wrong type or an unknown choice is refused; a number out of range is limited and listed in `clamped` |
| `project_import_flp` | `path`, `sample_dirs` | Imports an FL Studio `.flp` (one undo step), returns a conversion report — see [FLP_IMPORT.md](FLP_IMPORT.md) |
| `plugin_load` | `track_id`, `slot_role`, `slot_index`, `plugin_id`, `replace` | `slot_role` ∈ `instrument`, `insert_fx`; `plugin_id` from `baccan://plugins/catalog` (the old `builtin.*` ids still work), an empty string empties the slot. An unknown or missing id is an error, which lists the built-in ids for that kind of slot (`valid_plugin_ids`); a slot that refuses (no such track, an effect-only track, a frozen one) says why. **Effects are never swapped unasked:** without `slot_index` (0–3) an effect goes into the first free slot, and a slot that holds one is refused, naming it and the free slots, unless `replace` is true; emptying a slot needs its `slot_index`. A track has one instrument, so loading one swaps it. `replaced` (`plugin_id`, `instance_id`) says what left the slot. CLI `load-plugin --track T --slot S [--replace]` |
| `plugin_load_preset` | `track_id`, `slot_index`, `preset_name` or `preset_index` | User presets (by name) and factory presets |
| `plugin_open_editor` | `track_id` + `slot_index`, or `instance_id`; `open` (default true) | Shows or hides the editor window of a first-party effect (Spectrum, Scope, Vectorscope, Meter, Equalizer, Voice) or a third-party plugin's own window (`window`: `baccan` or `plugin`). Needs the application window; changes nothing in the project. CLI `open-editor`. A Baccan Meter is reset by flipping its `reset` parameter (0 ↔ 1) with `plugin_set_param`. A Baccan Scope is frozen with `freeze` 1; set `position` 1 to view the newest signal |
| `plugin_set_param` | `instance_id`, `param_id` or `param_name`, `normalized_value` or `value_text`, `merge` | `normalized_value` is 0–1, never Hz, dB or seconds; outside that range is an error. `value_text` is the value as the parameter shows it: a unit it does not use is refused, a number beyond its range is listed in `clamped`. In `plugin_set_params_batch` one bad value refuses the whole batch |
| `mixer_set_strip` | `track_id`, `gain_db`, `pan`, `mute`, `solo` | `gain_db` -60 to 6, `pan` -1 to 1. A value outside is limited; the reply holds the applied values and lists it in `clamped` |
| `send_set_routing` | `source_track_id`, `aux_track_id`, `enabled`, `gain_db`, `pre_fader` | `gain_db` -60 to 6, limited and listed in `clamped` like the strip |
| `automation_set_lane` | `track_id`, `target` (`gain_db` \| `pan` \| `send_gain` \| `device_param`), `points` (`{beat, value}`), `send_index`, `slot_role` / `slot_index`, `param_id` or `param_name`, `enabled` | Replaces the lane. `value` is **normalized 0–1**: volume and send level 0 = -60 dB, 0.909 = 0 dB, 1 = +6 dB; pan 0 = left, 0.5 = centre, 1 = right; `device_param` = the parameter's normalized value. A value outside is an error and nothing changes. So are a missing `points`, an unknown argument or target, and a point without `beat` and `value`; `automation_clear_lane` removes a lane |
| `automation_record_mode` | `mode` (`off` \| `write` \| `touch`) | Automation recording: while the project plays, every fader, pan, send-level and plugin-parameter change is recorded into that parameter's lane; the take is one undo step when the pass ends. `automation_set_lane` also accepts `target` `send_gain` (+ `send_index`) |
| `midi_set_controller` | `track_id`, `clip_id`, `kind` (`cc` \| `pitch_bend` \| `channel_pressure`), `number`, `points` (`{beat, value}`, value 0..1, beat relative to the clip) | Draws a CC (1 = mod wheel, 11 = expression, 64 = sustain ...) or pitch-bend curve in a MIDI clip; replaces the lane, an empty list removes it. The instrument receives the events while the clip plays (built-in synth: mod wheel, sustain, bend; CLAP / VST3 as MIDI). `project_get` clips list their `controllers` |
| `midi_learn_set` | `track_id` (0 = Master), `target` (`gain_db` \| `pan` \| `send_gain` \| `device_param`), `slot_role` / `slot_index`, `param_id` or `param_name`, `send_index`, `cc`, `channel` (omit = any) | Binds a hardware controller (absolute CC 0..127 -> the parameter's 0..1) to a parameter; one mapping per parameter; one undo step; saved in the project. A bound controller is not sent to the instrument |
| `midi_learn_start` / `midi_learn_cancel` | same target arguments | Puts a parameter in learn state: the next control change from the hardware is bound to it |
| `midi_learn_remove` | `mapping_id` (omit = clear all) | |
| `midi_inject_cc` | `cc`, `value`, `channel` | Behaves like the hardware sent that control change (moves a bound parameter / completes a learn); for tests and scripts. Mappings: resource `baccan://midi/mappings` |
| `midi_import` | `path`, `replace_tempo` (default true) | Standard MIDI File (format 0 / 1) -> one Instrument track + MIDI clip per track (format 0: per channel); with `replace_tempo` the file's tempo changes and time signatures replace the project's map. One undo step; returns `track_ids` |
| `midi_export` | `path` | The project's MIDI clips -> SMF format 1 (960 ticks per quarter note), tempo map and signatures in the first track, one track per Instrument track. Glides, controllers and audio are not exported |
| `tempo_set_point` | `beat`, `bpm`, `ramp` | Tempo map (D-017): beat 0 = the base tempo, `ramp` moves the tempo linearly to the next point; a point at an existing beat is replaced. The map is `tempo_points` / `signature_points` in `baccan://project/summary` |
| `tempo_delete_point` / `tempo_move_point` | `beat` / `from_beat`, `to_beat` | |
| `signature_set` / `signature_delete` | `beat`, `numerator`, `denominator` / `beat` | Time-signature change from the bar containing `beat` (snapped to the bar start); beat 0 = the initial signature. A bar is `numerator * 4 / denominator` quarter-note beats |

Full JSON input/output schemas will be defined in M5 under `docs/mcp/`, generated from code where possible.

### Background work (`baccan://activity`, `activity_cancel`)

`baccan://activity` lists what the application does in the background (saves, opening, renders,
the plugin scan, audio edits, pitch analysis, instrument loads...) with progress, whether a job can
be cancelled and whether it holds the UI thread, plus the latest slow UI frames. `activity_cancel`
`{id}` asks a job to stop; it is refused, with the reason, for an unknown id, a job that ended or one
that cannot stop. CLI: `baccan_ctl.py activity [--watch SECONDS] [--json] [--cancel ID]`.

In the window, `project_save`, `project_open`, `project_new` (demo songs), `autosave_recover`,
`export_mix`, `audio_analyze` and `export_stems` answer once the work is done, but the work no longer
holds the UI thread; tool calls queued while a project opens wait until it is in place. A request
dropped because the application quits gets an error instead of no answer. Over `--mcp-stdio`
nothing changed. See [ACTIVITY.md](ACTIVITY.md).

### Security

- No network exposure by default: local socket / loopback only.
- The MCP server can be fully disabled in Settings → MCP; the HTTP transport is off by default, loopback-only and rejects non-loopback `Host`/`Origin`.

### Acceptance test

`tools/test_mcp_client.py` connects to Baccan Studio, creates an Instrument Track and a reverb Aux Track, sets the Send, inserts a chord progression and starts playback.

## Baccan Tune (pitch editing)

| Name | Kind | Purpose |
|------|------|---------|
| `baccan://tune/{track_id}/{clip_id}` | resource | Analysis state, scale and notes of an audio clip (reading never starts an analysis) |
| `tune_analyze`, `tune_cancel` | tool | Start / cancel the background pitch analysis; returns at once |
| `tune_get_notes` | tool | Same as the resource; `all` also lists notes outside the part the clip plays |
| `tune_set_note`, `tune_split_note`, `tune_merge_notes`, `tune_correct`, `tune_reset` | tool | Edit notes, **one undo step** each. Playback follows once rendered: `render` in the reply and in `tune_get_notes` says how far it is (`up_to_date`) |
| `tune_open_editor` | tool | Show the editor window on a clip with notes selected (needs the app window) |
| `tune_suggest_harmony` | tool | Read only: suggested key (project MIDI, else the clip's scale, else the melody) and the other candidates, the chords under the clip, voice presets and interval names |
| `tune_create_harmony` | tool | Harmony voices from an analysed clip: one new audio track per voice, **one undo step**; `preset` or `voices`, `key` / `scale`, `follow_chords`, `timing_ms`, `pitch_cents`, `seed`, `group`. Returns the new track and clip ids with each voice's `render` state ([PITCH_EDITOR.md](PITCH_EDITOR.md#stage-5-harmony-tools)) |
| `tune_send_to_vocoder` | tool | The clip's corrected notes (rounded to semitones) as a MIDI clip on an instrument track with a Baccan Vocoder keyed from the voice, **one undo step**; sending again updates that track. `mute_voice` (default true), `octave` -2..2. Returns the vocoder's track, clip and instance ids ([PITCH_EDITOR.md](PITCH_EDITOR.md#sending-notes-to-a-vocoder)) |

Workflow: `tune_analyze` → poll the resource until `analysis.state` is `ready` → edit. Times are seconds of
the source recording; `start_beat` / `end_beat` give the timeline position. Arguments:
[PITCH_EDITOR.md](PITCH_EDITOR.md#mcp-and-cli).

## Audio Editor (audio clips)

| Name | Kind | Purpose |
|------|------|---------|
| `audio_clip_info` | tool | Read only: length in samples, channels, speed, tempo following (`follow_tempo`, `source_bpm`), frozen, pitch edits, and peak / true peak / RMS / LUFS / DC of a selection |
| `audio_clip_edit` | tool | Trim, split, cut, delete, paste, silence, fades, gain, normalize, remove DC, reverse, mono, print pitch edits, save sample: **one undo step**, never overwrites a file |
| `audio_edit_status` | tool | State of the latest edit (`running` / `done` / `failed`), its message and file |
| `audio_editor_open` | tool | Show the editor on a clip with a selection (needs the app window) |

Requests never wait on the UI thread: poll while `audio` is `loading`, `measurements.state` is
`measuring` or an edit's `state` is `running`. Positions are samples of the clip's audio at its own
speed. Arguments and behaviour: [AUDIO_EDITOR.md](AUDIO_EDITOR.md).

## Project harmony

Read-only: key and chords of the project's MIDI, analysed without any model (the same analysis suggests the key
of [Baccan Tune's harmony voices](PITCH_EDITOR.md#stage-5-harmony-tools)).

| Name | Kind | Purpose |
|------|------|---------|
| `baccan://analysis/harmony` | resource | `key` (empty when unknown), `key_confidence`, `alternative_key`, `relative_ambiguity`, `key_sections`, `chords[]` (project `bar`, `start_beat`, `length_beats`, `symbol`, `root`, `quality`, `roman`, `confidence`, `implied`), `progression`, `roman_progression`, `range`, `sources[]` (what was used or `excluded`: drums, audio, muted, empty), `warnings` |

- **Selection:** `?tracks=1,2&clips=3` is the union of every clip of those tracks and the listed clips; without
  a query, the whole project. Unknown ids give a warning and no analysis, never the whole project. Anything
  else in the query makes the URI invalid.
- CLI: `python3 tools/baccan_ctl.py harmony [--tracks ID ...] [--clips ID ...]`; `--json` (before `harmony`)
  prints the raw result.

## DSP helpers

`ai_audio_to_midi` (monophonic pitch tracking), `ai_separate_stems` (a split into three frequency bands, not
instrument separation: the result says `method: "band_split"`) and `ai_auto_mix` (loudness-based levels and
equalizer shelves) are ordinary signal processing. They run inside the request and change the project only
through the `CommandBus`.
