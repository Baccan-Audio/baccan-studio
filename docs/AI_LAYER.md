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
- Dedicated service thread; transports: **stdio**, **Unix socket**, **local HTTP SSE** (`127.0.0.1` only).
- An internal client also exists (for extensions and built-in AI features).
- **Every mutation goes through the `CommandBus`**: thread safety is guaranteed and every AI action can be undone.

### Resources (read-only)

| URI | Content |
|-----|---------|
| `baccan://project/summary` | BPM, time signature, length, track list (Audio, Instrument, Aux), transport state |
| `baccan://tracks/{track_id}` | Kind, clips, MIDI notes, strip parameters, active Sends, plugin chain |
| `baccan://plugins/{instance_id}/parameters` | Plugin parameters: id, name, normalized value, display string (e.g. `Cutoff: 1240 Hz`) |
| `baccan://mixer/routing` | Source → Send (Pre/Post) → Aux → Master matrix, recent Peak/RMS levels in dBFS |

### Tools

| Tool | Arguments | Notes |
|------|-----------|-------|
| `transport_set_state` | `playing`, `bpm`, `position_beats` | |
| `track_create` | `name`, `kind`, `color` | `kind` ∈ `instrument`, `audio`, `aux` |
| `clip_create_midi` | `track_id`, `start_beat`, `length_beats`, `notes_array` | |
| `plugin_load` | `track_id`, `slot_role`, `slot_index`, `plugin_id` | `slot_role` ∈ `instrument`, `insert_fx`; built-ins via `builtin.*` ids |
| `plugin_set_param` | `instance_id`, `param_id`, `normalized_value` | |
| `mixer_set_strip` | `track_id`, `gain_db`, `pan`, `mute`, `solo` | |
| `send_set_routing` | `source_track_id`, `aux_track_id`, `enabled`, `gain_db`, `pre_fader` | |

Full JSON input/output schemas will be defined in M5 under `docs/mcp/`, generated from code where possible.

### Security

- No network exposure by default: local socket / loopback only.
- The MCP server can be fully disabled in settings.

### Acceptance test

`tools/test_mcp_client.py` connects to Baccan Studio, creates an Instrument Track and a reverb Aux Track, sets the Send, inserts a chord progression and starts playback.

## Layer 2 — AI DSP workers (post-0.1)

`AiDspWorkerPool`: background job manager that talks to local AI runtimes, passing file paths or audio buffers rendered in RAM.

Future use cases: stem separation, audio-to-MIDI, sample generation, smart mixing.
Results come back into the Timeline as new tracks **through the CommandBus**, with zero impact on the audio thread.
