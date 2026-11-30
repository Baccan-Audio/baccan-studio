# Architecture

> Normative requirements live in [SPEC.md](../SPEC.md); this document explains how the pieces fit together.

## Big picture

```mermaid
flowchart TB
    subgraph UI["UI thread (SDL3 + ImGui)"]
        Panels["Panels: Transport, Timeline, Mixer, Piano Roll, Plugin Windows"]
    end
    subgraph Ctrl["Control"]
        CB["CommandBus (Undo/Redo)"]
        PM["ProjectModel"]
    end
    subgraph Ext["External inputs"]
        MCP["McpServer (dedicated thread)"]
        EXT["ExtensionManager (.so)"]
    end
    subgraph RT["Real-time audio thread (JACK/PipeWire)"]
        AE["AudioEngine::process"]
        AG["AudioGraph: Source → Group → Aux → Master"]
    end
    Maint["Maintenance thread (graveyard)"]
    AIW["AiDspWorkerPool (Layer 2, post-0.1)"]
    Worker["baccan-plugin-worker (child processes)"]

    Panels --> CB
    MCP --> CB
    EXT --> CB
    CB --> PM
    PM -- "immutable execution plan + EngineCommand (SPSC)" --> AE
    AE --> AG
    AE -- "telemetry: meters, playhead (atomics / SPSC)" --> Panels
    AE -- "removed nodes (SPSC graveyard)" --> Maint
    AG -. "shm + futex" .-> Worker
    AIW --> CB
```

## Modules

| Module | Path | Responsibility |
|--------|------|----------------|
| **core** | `src/core/` | `SpscQueue`, `CommandBus`, `ProjectModel` |
| **audio** | `src/audio/` | `AudioEngine`, `AudioGraph`, `Transport`, `ChannelStrip`, built-in devices |
| **plugins** | `src/plugins/` | `PluginScanner`, `ClapHost`, `Vst3Host`, `sandbox_ipc` |
| **ui** | `src/ui/` | `AppShell`, theme, panels |
| **extensions** | `src/extensions/` | `ExtensionManager` |
| **ai** | `src/ai/` | `McpServer` (Layer 1), `AiDspWorker` (Layer 2) |
| **worker** | `worker/` | `baccan-plugin-worker` executable |
| **sdk** | `include/baccan_sdk/` | Public C header for extensions |

## Thread model

| Thread | Role | May block? | May allocate? |
|--------|------|:---:|:---:|
| **UI / main** | SDL3 loop, ImGui rendering, CommandBus, plugin GUI events (POSIX FDs/timers) | Yes (sparingly) | Yes |
| **Audio RT** | `AudioEngine::process(nframes)` | **No** | **No** |
| **MCP** | JSON-RPC I/O; forwards requests to the CommandBus | Yes | Yes |
| **Maintenance** | Drains the graveyard queue, destroys nodes | Yes | Yes |
| **Scanner** | Separate process for plugin scanning | — | — |
| **Plugin worker** | Child processes for sandboxed plugins | — | — |

> The `CommandBus` is the **only** mutation point of the `ProjectModel`. UI, MCP and extensions produce commands; the bus applies them, records undo, and pushes a new execution plan or an `EngineCommand` to the audio engine.

## Background work

Slow work leaves the UI thread wherever the rules allow it ([ACTIVITY.md](ACTIVITY.md)). Every job,
whichever thread runs it, is listed in `core::JobRegistry` (thread-safe, never used by the audio
callback), which the activity indicator, `baccan://activity` and the slow-frame logger read.

| Thread | Role |
|--------|------|
| **Project I/O worker** (`SerialWorker` in `ProjectWorkflow`) | Writes saves and autosaves, reads opened projects, one at a time and in order |
| **Background tasks** (`core::BackgroundTasks`) | Offline renders of projects of Baccan's own devices (exports, `export_mix`, `audio_analyze`, stems) |
| **Settings writer** | Writes `settings.json` serialised on the UI thread |
| **Wine search** (Settings window) | Walks Wine prefixes for Windows plugins |

Work that must stay on the UI thread (third-party plugins: creation, state, renders that create
them) goes through `core::AfterFrameQueue`: it runs right after a frame that shows the job. MCP
requests can answer later (`McpServer::defer_reply`): the client waits, the UI thread does not.

## Life of a change (example: create a track)

```mermaid
sequenceDiagram
    participant S as UI / MCP / Extension
    participant CB as CommandBus
    participant PM as ProjectModel
    participant AE as AudioEngine (RT)
    participant M as Maintenance
    S->>CB: TrackCreate(name, kind, color)
    CB->>PM: apply + push undo
    CB->>CB: rebuild execution plan (heap, main thread)
    CB->>AE: atomic swap of plan pointer
    AE->>M: old plan → graveyard queue
    M->>M: delete off the RT thread
```

## Repository layout

See [SPEC.md §5.2](../SPEC.md#52-repository-layout).
