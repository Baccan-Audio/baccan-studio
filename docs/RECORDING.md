# Recording (M8, M17)

Baccan records microphones, instruments and line sources through JACK / PipeWire.

## Inputs

The engine exposes **8 mono inputs** `Baccan Studio:in_1` … `in_8`. By default they are connected
to the physical capture ports in order (first microphone → `in_1`, …). Settings → Audio → Input 1…8
connects any capture port (another interface, another application) to any input; positions are
kept in `settings.json` (`audio.input_ports`, `""` = not connected).

## Choosing a microphone

Ports are shown as people name them, not as the sound server lists them. The pickers (a track's
input button in the Mixer, and the ports in Settings → Audio) group the sources by what they are:

| Group | What is in it |
|-------|---------------|
| **Microphones and audio interfaces** | The capture channels of every sound card, USB interface and webcam microphone (Left, Right, Mono, Input 1…), one entry per device |
| **Other applications** | Programs that send audio through JACK / PipeWire |
| **Computer output (loopback)** | "Monitor of …": what the computer is playing, to record it |
| **Cameras and capture cards**, **System helpers** | Video devices and PipeWire helper nodes |

Only the first group is shown at first; tick **Show everything** for the rest, or type in the search
box. In the Mixer, pick a channel (or **Stereo pair**) and Baccan maps it to a free engine input,
connects it and points the track at it, all in one step; the mapping is saved in `settings.json`
(`audio.input_ports`), the track keeps pointing at the engine input in the project. With 8 engine
inputs in use, free one in Settings → Audio. With the direct ALSA backend there is one capture
device, chosen in Settings → Audio (sound cards are listed once each; *Show advanced ALSA devices*
adds the raw ALSA plugins).

## Per-track input

Every **Audio** track has its own input (Mixer strip, under the output menu):

| Control | Meaning |
|---------|---------|
| **Mono / Stereo** | One input, heard in the centre and stored as a one-channel file, or a pair (left and right). Switching to mono keeps the first input of the pair unless only the second one carries signal |
| source menu | The microphone or interface channel(s) to record; the tooltip names the left and right ports |
| **R** | Record arm |
| **IN** | Input monitoring: hear the input through the track (FX, fader, sends) |
| meters | Live input level: one bar for mono, left above right for stereo (orange when armed, red near clipping) |

Saved in the project (`tracks[].input` = `first_channel`, `stereo`, `monitor`; `armed`).

A microphone on one input of a stereo track is heard on one side only: use **Mono**. For a take already
recorded that way, right-click the clip and choose **Convert to mono → Left / Right channel only**.

## Recording

- **Record** (the circle in the Transport) records **every armed Audio track at the same time**, each from its own
  input. If nothing is armed, the first Audio track is armed (or an "Audio 1" track is created).
- **Count-in** (the timer icon; in a narrow window in the ⋮ menu) — one bar of metronome clicks before the transport starts (works from the
  very beginning of the song; nothing is recorded during the count-in).
- **Punch** (the arrow-to-a-line icon; in a narrow window in the ⋮ menu) — keeps only what is recorded inside the loop region; while punch-recording the
  transport plays straight through the region instead of looping.
- **Stop** / Record again → each take becomes a WAV file and an audio clip at the position where the
  recording started (one undo step per take).
- Takes are written to `<project folder>/<project name> Recordings/` (or
  `~/.config/baccan-studio/recordings/` for an unsaved project).

## Takes and the tempo

A take remembers the project tempo (and any tempo changes) it was recorded to and **follows the
project tempo** afterwards: at another BPM it stays on its beats with the same pitch. A take during
which the tempo was edited keeps its natural speed. See *Audio and the tempo* in the
[user guide](USER_GUIDE.md) and D-022.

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
