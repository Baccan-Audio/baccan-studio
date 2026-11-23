# AI layer — two-layer architecture

> Normative requirements: [SPEC.md §10](../SPEC.md#10-ai-layer).

```mermaid
flowchart TB
    Agent["External AI agents (IDE, desktop, scripts)"] -- "MCP / JSON-RPC 2.0" --> MCP
    subgraph L1["Layer 1 · Control & Compositional"]
        MCP["McpServer (dedicated thread)"]
    end
    subgraph L2["Layer 2 · Generative & DSP workers (post-0.1)"]
        Pool["AiDspWorkerPool"]
        RT2["Local runtimes: ONNX Runtime, Ollama, custom models"]
        Pool <-- "IPC / gRPC / local HTTP" --> RT2
    end
    MCP --> CB["CommandBus"]
    Pool --> CB
    CB --> PM["ProjectModel (Undo/Redo)"]
```

## Layer 1 — Embedded MCP server (M5)

- Implements the [Model Context Protocol](https://modelcontextprotocol.io/) over JSON-RPC 2.0.
- Dedicated service thread; transports: **stdio**, **Unix socket**, **local HTTP** on `127.0.0.1` (Streamable HTTP `POST /mcp` + legacy SSE `GET /sse`; off by default, see [SETTINGS.md](SETTINGS.md#mcp-http-transport)).
- The server (socket + HTTP) can be enabled/disabled and configured in **Settings → MCP / AI**.
- An internal client also exists (for extensions and built-in AI features).
- **Every mutation goes through the `CommandBus`**: thread safety is guaranteed and every AI action can be undone.
- **Main-thread dispatch (GUI):** the Unix-socket service thread never touches `ProjectModel` directly. Requests are queued and executed by `McpServer::pump_main_thread_requests()`, called once per UI frame, so MCP mutations cannot race with panels reading the model. Headless/stdio and unit tests dispatch inline.
- **Socket ownership:** `start_unix_socket_server()` refuses a path on which another live instance is listening (use `--mcp-socket=PATH`), replaces only stale sockets, and `stop()` unlinks the file only if it is still the one it created.

### Resources (read-only)

| URI | Content |
|-----|---------|
| `baccan://project/summary` | BPM, time signature, length, track list (Audio, Instrument, Aux), transport state |
| `baccan://tracks/{track_id}` | Kind, clips, MIDI notes, strip parameters, active Sends, plugin chain |
| `baccan://plugins/{instance_id}/parameters` | Plugin parameters: id, name, normalized value, display string (e.g. `Cutoff: 1240 Hz`) |
| `baccan://settings` | Application settings: audio, MIDI, plugins, MCP, UI, library |
| `baccan://mixer/routing` | Source → Send (Pre/Post) → Aux → Master matrix, recent Peak/RMS levels in dBFS |

### Tools

| Tool | Arguments | Notes |
|------|-----------|-------|
| `transport_set_state` | `playing`, `bpm`, `position_beats` | |
| `track_create` | `name`, `kind`, `color` | `kind` ∈ `instrument`, `audio`, `aux` |
| `track_rename` | `track_id`, `name` | |
| `track_remove` | `track_id` | Also removes Sends targeting the track |
| `clip_create_midi` | `track_id`, `start_beat`, `length_beats`, `notes_array` | Note positions are relative to the clip start |
| `clip_create_audio` | `track_id`, `audio_path`, `start_beat`, `length_beats`, `source_offset_beats` | WAV on an Audio track; `length_beats` defaults to file length at the current tempo |
| `clip_delete` | `track_id`, `clip_id` | |
| `clip_split` | `track_id`, `clip_id`, `at_beat` | Returns `new_clip_id` (the right-hand clip) |
| `clip_duplicate` | `clips` (`[{track_id, clip_id}]`), `offset_beats` | Copies right after the selection (or shifted) |
| `clip_paste` | `clips`, `at_beat`, `target_track_id` | Copies keep their spacing; MIDI → instrument, audio → audio tracks |
| `clip_rename` | `track_id`, `clip_id`, `name` | |
| `clip_trim_start` | `track_id`, `clip_id`, `new_start_beat` | Left-edge trim, right edge stays |
| `clip_set_audio_params` | `track_id`, `clip_id`, `gain_db`, `fade_in_beats`, `fade_out_beats` | Audio clips; applied in playback and export |
| `clip_merge` | `track_id`, `clip_ids` | Merges into the leftmost clip (returns its `clip_id`); MIDI always, audio only when seamless pieces of one source |
| `track_merge_clips` | `track_id` | "Merge all": MIDI → one clip, audio → every seamless run; returns `merged_away` |
| `midi_set_glide` | `track_id`, `clip_id`, `note_ids`, `bend_start`, `bend_end` | Semitones (±48) from the note's pitch at its start / end; 0, 0 = plain note. `clip_create_midi` items accept the same keys; `project_get` notes report them when non-zero |
| `midi_quantize` | `track_id`, `clip_id`, `grid_beats`, `strength`, `note_ids` | Omitted `note_ids` = all notes; returns `changed` (false when every note was already on the grid) |
| `track_create` | `name`, `kind` (`instrument` \| `audio` \| `aux` \| `group`), `color` | `group` = bus track (M24) |
| `track_set_output` | `track_id`, `output_track_id` | Routes a Source / Group track to a Group (0 = Master); loops and non-Group targets are rejected. `baccan://mixer/routing` reports `output_track_id` per track |
| `track_group` | `track_ids`, `name` | New Group where the first track is, all given tracks routed into it; returns `group_track_id` |
| `plugin_set_sidechain` | `track_id` (0 = Master) + `slot_index`, or `instance_id`; `key_track_id` | Keys an FX insert from a Source track (0 clears). Only for plugins with `supports_sidechain` (catalog / parameters resource; first-party: Baccan Bus Compressor). Key = the track's signal after its inserts, before its fader |
| `track_freeze` / `track_unfreeze` | `track_id` (+ `tail_beats`, default 4) | Freeze renders the track after its inserts (before the fader) into the project's recordings folder and plays it instead of the instrument and inserts; clips and devices stay locked until unfrozen. One undo step each |
| `track_bounce` | `track_id`, `tail_beats` | Same render into an audio clip on a new Audio track next to the original (fader, pan, output, sends copied); the original is muted. Returns `new_track_id` |
| `export_stems` | `directory`, `format` (wav16 \| wav24 \| float32 \| flac \| ogg \| opus \| mp3 \| aac), `sample_rate`, `include_master`, `include_groups`, `include_aux` | One file per Source / Group / Aux track (post-fader, aligned, mute and solo ignored) plus the Master mix; returns the files |
| `loudness_reset` | - | Restarts the Master loudness measurement. Read the values from the resource `baccan://master/loudness`: `momentary_lufs`, `short_term_lufs`, `integrated_lufs`, `loudness_range_lu`, `true_peak_dbtp`, `sample_peak_dbfs`, `spectrum` (64 bands, 20 Hz to 20 kHz); `null` = not measurable yet |
| `track_move` | `track_id`, `to_index` | Index within the source or aux group |
| `track_duplicate` | `track_id` | Source tracks; returns `new_track_id` |
| `track_set_color` | `track_id`, `color_rgba` | |
| `plugin_list_presets` | `track_id`, `slot_index` (or `instance_id`) | Factory and user presets of the slot's plugin |
| `plugin_save_preset` | `track_id`, `slot_index`, `name` | User preset (parameters + plugin state); same name replaces |
| `plugin_delete_preset` | `track_id`, `slot_index`, `name` | |
| `track_arm` | `track_id`, `armed` | Record arm (Audio tracks: record the input; Instrument tracks: record played MIDI) |
| `track_set_input` | `track_id`, `first_input` (1–8), `stereo`, `monitor` | See [RECORDING.md](RECORDING.md) |
| `transport_record` | `action` (`start`/`stop`), `count_in`, `punch` | Records every armed Audio track (take → WAV + clip) and the notes played on an armed Instrument track (→ MIDI clip) |
| `transport_set_loop` | `enabled`, `start_beat`, `end_beat` | Loop region (omitted fields kept) |
| `marker_add` | `beat`, `name`, `color` | Timeline section marker; markers are listed in `baccan://project/summary` |
| `marker_update` | `marker_id`, `beat`, `name`, `color` | Move / rename / recolour |
| `marker_delete` | `marker_id` | |
| `settings_set` | `patch` or `path` + `value` | Changes application settings (merge-patch); read them from `baccan://settings` — see [SETTINGS.md](SETTINGS.md) |
| `project_import_flp` | `path`, `sample_dirs` | Imports an FL Studio `.flp` (one undo step), returns a conversion report — see [FLP_IMPORT.md](FLP_IMPORT.md) |
| `plugin_load` | `track_id`, `slot_role`, `slot_index`, `plugin_id` | `slot_role` ∈ `instrument`, `insert_fx`; built-ins via `builtin.*` ids |
| `plugin_load_preset` | `track_id`, `slot_index`, `preset_name` or `preset_index` | User presets (by name) and factory presets |
| `plugin_set_param` | `instance_id`, `param_id`, `normalized_value` | |
| `mixer_set_strip` | `track_id`, `gain_db`, `pan`, `mute`, `solo` | |
| `send_set_routing` | `source_track_id`, `aux_track_id`, `enabled`, `gain_db`, `pre_fader` | |
| `automation_record_mode` | `mode` (`off` \| `write` \| `touch`) | Automation recording: while the project plays, every fader, pan, send-level and plugin-parameter change is recorded into that parameter's lane; the take is one undo step when the pass ends. `automation_set_lane` also accepts `target` `send_gain` (+ `send_index`) |
| `midi_set_controller` | `track_id`, `clip_id`, `kind` (`cc` \| `pitch_bend`), `number`, `points` (`{beat, value}`, value 0..1, beat relative to the clip) | Draws a CC (1 = mod wheel, 11 = expression, 64 = sustain ...) or pitch-bend curve in a MIDI clip; replaces the lane, an empty list removes it. The instrument receives the events while the clip plays (built-in synth: mod wheel, sustain, bend; CLAP / VST3 as MIDI). `project_get` clips list their `controllers` |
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

### Security

- No network exposure by default: local socket / loopback only.
- The MCP server can be fully disabled in Settings → MCP / AI; the HTTP transport is off by default, loopback-only and rejects non-loopback `Host`/`Origin`.

### Acceptance test

`tools/test_mcp_client.py` connects to Baccan Studio, creates an Instrument Track and a reverb Aux Track, sets the Send, inserts a chord progression and starts playback.

## Layer 2 — AI DSP workers (post-0.1)

`AiDspWorkerPool`: background job manager that talks to local AI runtimes, passing file paths or audio buffers rendered in RAM.

Future use cases: stem separation, audio-to-MIDI, sample generation, smart mixing.
Results come back into the Timeline as new tracks **through the CommandBus**, with zero impact on the audio thread.
