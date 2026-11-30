# Audio engine

> Normative rules: [SPEC.md §4.1, §6, §7](../SPEC.md#41-real-time-audio-safety).

## Backends

- **Primary:** libjack — on modern systems it runs on PipeWire via `pipewire-jack` (no PipeWire-specific code).
- **Fallback:** direct ALSA (`libasound`), used when no JACK / PipeWire server answers (M18).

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

### Pitch-edited clips (Baccan Tune)

An audio clip with pitch edits plays through a `TuneSlot` (`src/audio/tune_slot.hpp`) held by the
execution plan. The render worker publishes immutable `TuneVersion`s (processed pieces over the clip's
buffer) with one atomic pointer exchange; once per block the audio thread takes the newest one,
crossfades 12 ms from the previous version and retires that to the graveyard (if the queue is full it
keeps it and retries). The slot outlives plan swaps, so edits never need a new plan. Details:
[PITCH_EDITOR.md](PITCH_EDITOR.md#the-live-preview).

### Clips that follow the tempo (D-022)

The execution plan holds, per followed clip, a `core::ClipTimeline` (the clip's own copy of the tempo
map and of the source tempo): the audio thread asks it which source second belongs to a frame, with no
allocation. A clip that keeps its pitch also has a `StretchSlot` (`src/audio/tempo_stretch.hpp`), the
same protocol as `TuneSlot`: the worker of `TempoStretchService` publishes a rendering with one atomic
exchange, the audio thread crossfades 12 ms and retires the old one to the graveyard. A rendering
carries its `ClipWarp`, so it is read by source position and stays in time under any later tempo;
without one the source is read directly (pitch follows speed). Offline engines (export, freeze,
bounce, stems) have no service: they render synchronously with the same function and cache while they
synchronise.

### Range preview (Audio Editor)

`start_range_audition` previews part of a clip's buffer through the sample preview path (after the
master, outside the mixing graph). The holder is published and retired like any audition; a looping
range wraps the read position on the audio thread, controlled by one atomic flag, and the engine
reports `{serial, frame}` in one atomic per block for the editor's playhead. The serial tells whether
a later preview replaced it. Details: [AUDIO_EDITOR.md](AUDIO_EDITOR.md).

### Sample slots (drum pads)

A device with `sample_slot_count() > 0` can be given audio while it plays (`AudioDevice::set_sample_slot`, called by `AudioGraph` on every project sync; a no-op for a slot that did not change). The drum machine does it like this, per pad:

1. The non-RT caller wraps the immutable `AudioClipBuffer` in a holder and publishes it with an atomic `exchange`. A holder displaced before the audio thread saw it is deleted by the caller.
2. At the start of the next `process()` the audio thread takes the holder, stops the voices that were reading the previous audio, makes the new holder active and pushes the old one onto a lock-free SPSC retire queue (the device's own graveyard: devices cannot reach the engine's `Graveyard`). If that queue were full the new holder would wait for a later block.
3. The next non-RT call (or the destructor, which runs on the engine's maintenance thread when the device is retired) frees what the queue holds.

The audio thread never allocates, frees, locks or touches a reference count. Decoding and clean-up happen on the calling (UI / MCP) thread. Replacing a sample stops the pad's ringing voices at once; other pads and unrelated edits are not affected.

### Preset player

`baccan.player` shares the sampler's device base (`zone_instrument.hpp`): same program hand-over. A program of up to 16384 zones is scanned at each note-on (measured below 0.8 ms for a block with a note-on on 2006 zones); round-robin counters live in the program and are touched by the audio thread only. Instruments are decoded on worker threads and applied through the `CommandBus` ([PLAYER.md](PLAYER.md)).

### Sampler programs (zones)

A device with `accepts_sample_zones()` (Baccan Sampler) receives all its zones at once (`set_sample_zones`, a no-op when nothing changed). The caller builds an immutable `sampler::Program` (zone descriptors plus shared ownership of their audio) and publishes it through an atomic pointer; the audio thread adopts it at the start of a block, moves sounding voices to the zone of the same id when its audio is unchanged and fades the others, then hands the old program back through a lock-free ring that the next publish empties. See [SAMPLER.md](SAMPLER.md).

### RT-safety verification

Introduced in M2:

- Test build with `malloc`/`free` hooks that assert when called on the audio thread (Debug).
- Alternatively/additionally: [RealtimeSanitizer](https://clang.llvm.org/docs/RealtimeSanitizer.html) (Clang ≥ 20) with `[[clang::nonblocking]]` on `process()`.
- Xrun counter shown in the Transport Bar.

## Routing: 1:1 model + Aux

### Track kinds

| Kind | Chain |
|------|-------|
| **Instrument Track** | MIDI clips/input → 1 Instrument slot (CLAP/VST3/built-in) → N serial FX Inserts → Fader/Pan → its output (Master or a Group) + Sends |
| **Audio Track** | Audio clips / interface input → N serial FX Inserts → Fader/Pan → its output (Master or a Group) + Sends |
| **Group (bus) Track** | Sum of the tracks routed to it → N FX Inserts → Fader/Pan → its output (Master or another Group) + Sends |
| **Aux / Return Track** | Sum of received Sends → N FX Inserts → Fader/Pan → Master |
| **Master Bus** | Post-fader sum of everything routed to it → Master Inserts → output |

Each Source Track has a unique `track_id` and **exactly one** Channel Strip in the Mixer, sharing name, colour, order, inserts, pan, fader, mute/solo and meter. There is no manual mixer-channel assignment.

### Sends

- Any Source Track can send to **any** Aux Track.
- Each Send has `enabled`, `gain_db`, `pre_fader`.
- Pre-fader taps after inserts, before Fader/Pan. Post-fader taps after Fader/Pan.

### The DSP graph

```mermaid
flowchart LR
    subgraph S1["Sources (parallel waves)"]
        T1["Instrument Track"]
        T2["Audio Track"]
        T3["Audio Track"]
    end
    subgraph S2["Groups (by depth)"]
        G["Drum bus"]
    end
    subgraph S3["Aux"]
        A1["Aux Reverb"]
    end
    subgraph S4["Master"]
        M["Master Bus"]
    end
    T1 -- "output" --> G
    T2 -- "output" --> G
    G -- "output" --> M
    T3 -- "output" --> M
    T1 -. "send pre/post" .-> A1
    T3 -. "send pre/post" .-> A1
    T1 -. "sidechain key" .-> T3
    A1 --> M
```

1. **Sources** — Instrument and Audio tracks. Tracks that do not depend on each other run in parallel; a track used as a sidechain key is processed before the track that reads it (dependency waves).
2. **Groups** — buses, processed by depth so that a Group feeding another Group runs first.
3. **Aux** — each Aux accumulates Send-weighted buffers, runs its inserts and Fader/Pan.
4. **Master** — sums everything routed to it, runs Master inserts, writes the output buffers.

Rules:

- **Output, send and sidechain edges together must form an acyclic graph.** The `CommandBus` rejects any edit that would close a cycle.
- Aux tracks receive only through Sends; Group tracks receive only through output assignment.
- Accumulation into a destination always happens sequentially in plan order, so single-core and multi-core runs are **bit-identical**.
- **Plugin delay compensation:** latency reported by plugins is compensated per routing edge with persistent delay lines, so the whole mix reaches the Master aligned. Export compensates by rendering and discarding the latency.

The reasoning behind these rules is in [DECISIONS.md](DECISIONS.md) (D-016).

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
| Built-in devices | `src/audio/devices/` | Basic Synth, Delay, Reverb (the EQ, compressor, chorus and drum machine are first-party CLAP plugins in `plugins/`) |
