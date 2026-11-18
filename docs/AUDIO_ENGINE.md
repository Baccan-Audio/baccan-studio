# Audio engine

> Normative rules: [SPEC.md §4.1, §6, §7](../SPEC.md#41-real-time-audio-safety).

## Backends

- **Primary:** libjack — on modern systems it runs on PipeWire via `pipewire-jack` (no PipeWire-specific code).
- **Fallback:** direct ALSA (`libasound`) — *post-0.1*, see the ROADMAP backlog.

## Real-time rules

Inside `AudioEngine::process(uint32_t nframes)` and everything called from it, the following are **strictly forbidden**:

| Forbidden | Examples |
|-----------|----------|
| Heap allocation/deallocation | `new`, `delete`, `malloc`, `free`, `std::vector::push_back` beyond capacity, dynamic `std::string`, `std::function` with large captures |
| Blocking locks | `std::mutex`, `pthread_mutex_lock`, `std::condition_variable` |
| I/O and blocking syscalls | disk, sockets, `printf` / synchronous logging |
| Exceptions / RTTI | `throw`, `dynamic_cast`, `typeid` in the DSP module |

### Mandatory communication patterns

| Direction | Mechanism |
|-----------|-----------|
| UI/MCP → Audio | Lock-free **SPSC** queue of fixed-size `EngineCommand`s, or **atomic swap** of an immutable DAG execution plan pre-allocated on the main thread |
| Audio → UI | Atomics or SPSC ring buffers for Peak/RMS meters, playhead, xrun counter, oscilloscopes |
| Audio → Maintenance | SPSC **graveyard** queue: removed nodes/tracks/plugins are destroyed off the RT thread |

### RT-safety verification

Introduced in M2:

- Test build with `malloc`/`free` hooks that assert when called on the audio thread (Debug).
- Alternatively/additionally: [RealtimeSanitizer](https://clang.llvm.org/docs/RealtimeSanitizer.html) (Clang ≥ 20) with `[[clang::nonblocking]]` on `process()`.
- Xrun counter shown in the Transport Bar.

## Routing: 1:1 model + Aux

### Track kinds

| Kind | Chain |
|------|-------|
| **Instrument Track** | MIDI clips/input → 1 Instrument slot (CLAP/VST3/built-in) → N serial FX Inserts → Fader/Pan → Master + Sends |
| **Audio Track** | Audio clips / interface input → N serial FX Inserts → Fader/Pan → Master + Sends |
| **Aux / Return Track** | Sum of received Sends → N FX Inserts → Fader/Pan → Master |
| **Master Bus** | Post-fader sum of Source and Aux → Master Inserts → output |

Each Source Track has a unique `track_id` and **exactly one** Channel Strip in the Mixer, sharing name, colour, order, inserts, pan, fader, mute/solo and meter. There is no manual mixer-channel assignment.

### Sends

- Any Source Track can send to **any** Aux Track.
- Each Send has `enabled`, `gain_db`, `pre_fader`.
- Pre-fader taps after inserts, before Fader/Pan. Post-fader taps after Fader/Pan.

### 3-stage DSP graph

```mermaid
flowchart LR
    subgraph S1["Stage 1 · Sources (parallelizable)"]
        T1["Instrument Track"]
        T2["Audio Track"]
    end
    subgraph S2["Stage 2 · Aux"]
        A1["Aux Reverb"]
        A2["Aux Delay"]
    end
    subgraph S3["Stage 3 · Master"]
        M["Master Bus"]
    end
    T1 -- "post-fader" --> M
    T2 -- "post-fader" --> M
    T1 -. "send pre/post" .-> A1
    T2 -. "send pre/post" .-> A2
    A1 --> M
    A2 --> M
```

1. **Stage 1** — all Source Tracks, independent of each other (multi-core ready, post-0.1).
2. **Stage 2** — each Aux accumulates Send-weighted buffers, runs its inserts and Fader/Pan.
3. **Stage 3** — the Master sums Sources and Aux post-fader, runs Master inserts, writes output buffers.

The graph **rejects cycles** between Aux Tracks (in v0.1 Aux Tracks cannot send to other Aux Tracks).

## Built-in devices

Built-in instruments and effects (`builtin.basic_synth`, `builtin.delay`, `builtin.reverb`) live in `src/audio/devices/`. They implement an internal device interface modelled on CLAP (normalized parameters, note events, activate/process/deactivate), so the Channel Strip hosts built-in and external plugins through the same slot abstraction. Specs: [SPEC.md §7](../SPEC.md#7-built-in-devices).

## Components

| Component | File | Notes |
|-----------|------|-------|
| `SpscQueue<T>` | `src/core/spsc_queue.hpp` | Power-of-two capacity, atomic indices with `acquire/release`, false-sharing padding; concurrency unit tests |
| `AudioEngine` | `src/audio/audio_engine.*` | JACK client, `process` callback, port management |
| `AudioGraph` | `src/audio/audio_graph.*` | Immutable execution plan, pre-allocated buffers |
| `Transport` | `src/audio/transport.*` | Atomic play/stop, BPM, sample/beat position, loop |
| `ChannelStrip` | `src/audio/channel_strip.*` | Instrument slot, inserts, sends, gain, pan, mute/solo, Peak/RMS |
| Built-in devices | `src/audio/devices/` | Basic Synth, Delay, Reverb |
