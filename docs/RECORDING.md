# Recording (M8, M17)

Baccan records microphones, instruments and line sources through JACK / PipeWire.

## Inputs

The engine exposes **8 mono inputs** `Baccan Studio:in_1` … `in_8`. By default they are connected
to the physical capture ports in order (first microphone → `in_1`, …). Settings → Audio → Input 1…8
connects any capture port (another interface, another application) to any input; positions are
kept in `settings.json` (`audio.input_ports`, `""` = not connected).

## Per-track input

Every **Audio** track has its own input (Mixer strip, under the FX slot):

| Control | Meaning |
|---------|---------|
| **In N+M / In N** | Stereo pair or mono input (mono is recorded to both channels) |
| **R** | Record arm |
| **IN** | Input monitoring: hear the input through the track (FX, fader, sends) |
| meter | Live input level (orange when armed, red near clipping) |

Saved in the project (`tracks[].input` = `first_channel`, `stereo`, `monitor`; `armed`).

## Recording

- **Rec** (transport bar) records **every armed Audio track at the same time**, each from its own
  input. If nothing is armed, the first Audio track is armed (or an "Audio 1" track is created).
- **Count** — count-in: one bar of metronome clicks before the transport starts (works from the
  very beginning of the song; nothing is recorded during the count-in).
- **Punch** — keeps only what is recorded inside the loop region; while punch-recording the
  transport plays straight through the region instead of looping.
- **Stop** / Rec again → each take becomes a WAV file and an audio clip at the position where the
  recording started (one undo step per take).
- Takes are written to `<project folder>/<project name> Recordings/` (or
  `~/.config/baccan-studio/recordings/` for an unsaved project).

## Automation (MCP / CLI)

| MCP tool | CLI |
|----------|-----|
| `track_arm {track_id, armed}` | `baccan_ctl.py arm TRACK on\|off` |
| `track_set_input {track_id, first_input (1-8), stereo, monitor}` | `baccan_ctl.py input TRACK N [--mono] [--monitor on\|off]` |
| `transport_record {action: start\|stop, count_in, punch}` | `baccan_ctl.py record start [--count-in] [--punch]` / `record stop` |

## Implementation notes

- RT side (`AudioEngine::capture_input_rt`): per-input peak meters; while capturing, every input
  frame is pushed to a lock-free SPSC queue (`InputFrame`, 8 floats) — no allocation on the RT
  thread; a collector thread appends the used channels to per-input vectors.
- Count-in is an engine state (`EngineCommand::StartCountIn`): clicks are generated without
  moving the transport; when it ends (on a block boundary) the transport starts and capture begins.
- Monitoring: `AudioGraph::mix_monitor_inputs_rt` adds the inputs of monitored tracks into their
  strips before Stage 1, so inserts, fader, pan and sends apply.
- Workflow shared by UI and MCP: `src/audio/recording_session.*`.
