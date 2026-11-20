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
| `track_arm` | `track_id`, `armed` | Record arm (Audio tracks) |
| `track_set_input` | `track_id`, `first_input` (1–8), `stereo`, `monitor` | See [RECORDING.md](RECORDING.md) |
| `transport_record` | `action` (`start`/`stop`), `count_in`, `punch` | Records every armed Audio track; on stop each take → WAV + clip |
| `transport_set_loop` | `enabled`, `start_beat`, `end_beat` | Loop region (omitted fields kept) |
| `marker_add` | `beat`, `name`, `color` | Timeline section marker; markers are listed in `baccan://project/summary` |
| `marker_update` | `marker_id`, `beat`, `name`, `color` | Move / rename / recolour |
| `marker_delete` | `marker_id` | |
| `settings_set` | `patch` or `path` + `value` | Changes application settings (merge-patch); read them from `baccan://settings` — see [SETTINGS.md](SETTINGS.md) |
| `project_import_flp` | `path`, `sample_dirs` | Imports an FL Studio `.flp` (one undo step), returns a conversion report — see [FLP_IMPORT.md](FLP_IMPORT.md) |
| `plugin_load` | `track_id`, `slot_role`, `slot_index`, `plugin_id` | `slot_role` ∈ `instrument`, `insert_fx`; built-ins via `builtin.*` ids |
| `plugin_set_param` | `instance_id`, `param_id`, `normalized_value` | |
| `mixer_set_strip` | `track_id`, `gain_db`, `pan`, `mute`, `solo` | |
| `send_set_routing` | `source_track_id`, `aux_track_id`, `enabled`, `gain_db`, `pre_fader` | |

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
