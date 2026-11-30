# Baccan Sampler

A first-party instrument (`baccan.sampler`) that turns any recording into something playable. How to
use it: [USER_GUIDE.md](USER_GUIDE.md#311-baccan-sampler). Decision record: D-025. Milestone M30 in
the [ROADMAP](../ROADMAP.md); the preset player (M31) and sound packs (M32) reuse the same engine.

## Code map

| What | Where |
|------|-------|
| Sampling engine (host independent): zones, voices, interpolation, envelopes, filter | `plugins/baccan-synth/include/baccan_sampler/{program,engine,interpolator}.hpp` |
| Parameters and factory presets | `plugins/baccan-synth/include/baccan_sampler/parameters.hpp` |
| Device adapter (`BaccanSampler`) | `plugins/baccan-synth/include/baccan_sampler/sampler_device.hpp` |
| Zones in the project (`SampleZone`), limits, loading, ready-made mappings | `src/core/project_model.hpp`, `src/core/sampler_zones.{hpp,cpp}` |
| Commands (one undo step each) | `src/core/command_bus_sampler.cpp` |
| Root key detection, slicing, slice MIDI clip | `src/core/sample_analysis.{hpp,cpp}` |
| Load, multisample, Send to Sampler, slice, record, resample | `src/audio/sampler_service.{hpp,cpp}` |
| Window | `src/ui/panels/sampler_view.{hpp,cpp}` |
| MCP tools and resource; CLI | `src/ai/mcp_sampler.{hpp,cpp}`; `tools/baccan_ctl.py sampler ...` |
| Tests (`[sampler]`) | `tests/audio/test_sampler_engine.cpp`, `tests/audio/test_sampler_audio_edit.cpp`, `tests/core/test_sampler_zones.cpp`, `tests/ai/test_mcp_sampler.cpp`, `tests/ui/test_sampler_ui.cpp` |

## Two layers of settings

- **Sound settings** (envelopes, filter, drive, voices, tuning, LFOs, modulation) are ordinary device
  parameters: 44 of them, self-describing, with factory presets, automatable, controlled with `plugin_set_param` /
  `plugin_load_preset` like every first-party instrument (AGENTS invariant 7). A preset never touches
  the samples.
- **Zones** (which sample plays which notes, and how) are project data. They have their own tools and
  resource, because their number is not fixed and thousands of per-zone parameters would bury the
  catalog.

## Shaping the sound

| Section | What it does |
|---------|--------------|
| Envelopes | amplitude and filter ADSR, drawn and draggable (attack linear; decay and release fall exponentially to -60 dB at their time) |
| Filter | off, low pass 12 / 24 dB, high pass, band pass, notch; cutoff, resonance, envelope amount (±6 octaves), key track, velocity, LFO 1 |
| Drive | tanh saturation before the filter that keeps full scale; 0 leaves the audio untouched |
| LFO 1, LFO 2 | sine, triangle, saw up / down, square, random; rate 0.1..20 Hz, fade-in up to 5 s; every note runs its own from its start. LFO 1 also has fixed vibrato and cutoff depths |
| Modulation matrix | four slots: source, target, amount (-100..+100 %), evaluated every 32 samples per voice |
| Effects | the four insert slots of the sampler's track (Equalizer, Compressor, Reverb, Delay, Chorus, Voice), the same as in the mixer |

Matrix sources: velocity, key (±1 across the keyboard around C4), amp envelope, filter envelope,
LFO 1, LFO 2, mod wheel, channel pressure, random (per note). Targets at amount 100 % with the source
at 1: pitch 48 semitones (the amount is squared, so 50 % = 12), cutoff 6 octaves, resonance the whole
range, level times 0..2, pan hard to one side, sample start (a fraction of the region, read at
note-on, only forward), LFO rates 4 octaves, drive the whole range.

Presets change these settings only. **Drive and resonance can get loud:** drive raises quiet audio.

## Credits

Every sample (a sampler zone, a drum pad) carries `author`, `source` and `licence`, saved in the
project and embedded in `.baccan` with the audio. Text is made valid UTF-8, single-line and capped
(200 / 500 / 200 bytes) on every way in. They follow slicing and Audio Editor edits. Filled
automatically: **a file of a sound library** takes its authors, source and licence from the
`credits.json`, `CREDITS.json` or `SOURCE.json` in its folder or up to ten folders above (the same files
the Player reads; fields given by hand go over them, and nothing is guessed for other files); recordings say where they were recorded; resamples and Master recordings combine the
credits of everything the rendered tracks play; *Send to Sampler*
takes the credit of the same file elsewhere or the file's library. The window shows them under
**About**; MCP gives them per zone and per instrument; `sampler credits` prints them. A preset pack
(M31) will require all three for every sample. Audio clips do not carry credits yet, so bouncing a
sampler track to audio loses them.

## Zones

Up to 512 per sampler. A zone is a file plus:

| Field | Meaning |
|-------|---------|
| key range, velocity range | which notes play it; overlapping zones all sound (layers) |
| root key, tune (±4800 ct), key track | the key that plays the file at its own pitch; key track off: every key plays that pitch |
| gain (-48..+24 dB), pan | |
| start, end | frames of the file; end 0 = the end of the file |
| loop | off, forward, or until release (loops while the note is held, then plays the tail) |
| loop start, loop end, crossfade (0..1000 ms) | the crossfade blends the end of the loop into the audio that leads to its start (linear); it is limited to the audio before the loop start and to the loop length |
| one-shot | plays to the end whatever the note length, never loops |
| reverse | plays the region backwards |
| choke group | a new note of the group fades the earlier notes of the group (3 ms) |
| round-robin group | zones of the group that match a note take turns, one per note |

The files are never modified: trimming, looping and reversing are playback settings. Destructive edits
go through the Audio Editor, which writes new files.

## Engine

- One immutable **program** (all zones and their audio) is handed to the audio thread through an
  atomic pointer and handed back through a lock-free ring; the audio thread never allocates, frees or
  locks. A sounding note whose zone still plays the same audio carries on with the new settings; a
  note whose audio changed fades out over 5 ms.
- 64 voices of polyphony (default 32) in a pool of 96; stealing fades over 3 ms and takes released
  notes first.
- **Interpolation:** polyphase windowed sinc (Kaiser, β 8.6), 32 taps at the sample's own pitch and
  wider with a lower cutoff for upward transposition (up to 128 taps). Up to a ratio of 1.03 the cutoff
  is the Nyquist frequency, so a sample at its own pitch and rate comes out bit for bit.
- Start and end points inside a file get a 0.5 ms fade-in and a 1 ms fade-out against clicks.
- Amplitude and filter ADSR (linear attack, exponential decay and release to -60 dB), state-variable
  filter (low pass 12 / 24 dB, high pass, band pass, notch) with envelope, key tracking, velocity and
  LFO, vibrato (mod wheel and channel pressure add to it), mono and legato with last-note priority and
  glide, pitch bend, sustain pedal, per-note glide notes (D-015). Pitch and filter update every 32
  samples.

CPU at the polyphony limit of 64 voices (release build, 48 kHz, development machine,
`baccan_tests "[sampler-timing]"`): about 8 % of one core at the sample's own pitch without a filter,
11 % a fifth up with the 24 dB filter and a modulation slot, 19 % two octaves up.

### Measured interpolation quality

48 kHz engine, sine sources, from `[audio][sampler][quality]` (the signal-to-error ratio against an
ideal sine; the alias level relative to the source):

| Case | Result |
|------|--------|
| 1 kHz, +7 semitones | 90 dB |
| 3 kHz, +1 octave | 111 dB |
| 5 kHz, -1 octave | 98 dB |
| 12 kHz, -5 semitones | 102 dB |
| 44.1 kHz file, 5 kHz | 102 dB |
| 1 kHz, +2 octaves | 99 dB |
| 18 kHz an octave up (would alias) | -91 dB |
| 15 kHz, +19 semitones | -124 dB |

Limits: the passband narrows when transposing up (the cutoff is 0.92 of the folding frequency), and
above a ratio of 8 (three octaves up) the widest bank is used and some aliasing remains.

## Getting sound in

| Way | What happens |
|-----|--------------|
| *Load sample...*, drop from the Browser | Classic: one zone across the keyboard, root and tune from the pitch when there is one |
| several files, or the Zones view | one zone per file, key ranges spread between the roots (unpitched files get keys from C4 up) |
| *Send to Sampler* (Timeline clip menu) | what the clip plays (trim, gain, fades, stretch, pitch edits) is rendered into a new WAV and loaded |
| Record: an input, inputs 1+2, or the live Master | the engine's capture (no transport needed, exclusive with transport recording, 10 minutes at most) → WAV → zone trimmed to the sound (-45 dBFS), root detected. A silent take is refused |
| Resample loop: Master or a track | offline render of the loop region (post fader) |

Recordings and renders go to `<project recordings folder>/Sampler`; saving a `.baccan` embeds them
(D-014).

**Root detection** uses Baccan Tune's pitch tracker on at most the first 8 seconds: a weighted median
of the voiced frames, rejected when fewer than 60 % of them agree within half a semitone (drums,
noise, chords). The residual cents go into the zone's tune.

## Time spent on the UI thread

Loading, slicing and the buttons that analyse audio run on the UI thread (also over MCP). Measured on
the development machine (release build, `baccan_tests "[sampler-timing]"`):

| Work | Time |
|------|------|
| Root detection, 1 s sample | about 15 ms |
| Root detection, 8 s or longer (the window is capped at 8 s) | about 100 ms (97 to 112 ms) |
| Slicing at transients, 60 s | about 55 ms |
| Slicing at transients, 10 minutes | about 0.4 s |

Decoding a file and rendering a resample come on top and grow with the length. Moving them to a worker
is a later step (ROADMAP).

### Checked on real libraries

A read-only run over 249 files picked at random from nine CC0 libraries kept outside the repository (16 and 24-bit and
32-bit float WAV, FLAC, mono and stereo, 44.1 and 48 kHz): every file loaded with the frame count and rate of its
header, 10 to 45 ms each. Detected roots matched the libraries' own SFZ key centres on the files compared; note that
VSCO 2 CE and VCSL file names call middle C "C3", an octave below the numbering used here, which a name-based mapper
(M32) must allow for.

### What a WAV file says about itself

The `smpl` chunk that sample editors write is read when a file is loaded:

- **Loop:** the first forward loop becomes the zone's loop (the chunk stores the last frame of the loop; the zone stores
  one past it). Alternating and backward loops are not played and are ignored. SFZ players do the same by default.
- **Single-cycle waveforms** (a forward loop over a whole file of up to 8192 frames): root key and tune come from the
  loop length, whatever note the chunk names (the 600-frame Adventure Kid cycles say C4 and sound a D2, 73.5 Hz).
- **Otherwise the unity note** and its fraction set root and tune, before any analysis. 0, 60 and 69 are what editors
  write when nobody set a note, so pitch detection decides for those. In the VCSL library all 180 files with another
  unity note agree with the note in their names.
- Damaged chunks are ignored; the audio still loads.
- A few files declare a loop over a whole long sample (some in VSCO 2 CE); it is followed like any other, switch the
  loop off in the zone if it is not wanted.

## Slicing

Cuts the region of the selected zone (a sampler that is already sliced is cut again over the same
span) at **transients** (the larger of the spectral flux and the rise of the band below 250 Hz, so that kicks
are not drowned by hats and snares; an adaptive threshold, then refined to the start of the attack),
every N **beats** at the sample's tempo, or in **equal parts**. Slices become one-key zones on
consecutive keys from C2 (36), each at its own pitch, one-shot and cutting each other by default.
*Write MIDI* adds a clip that plays them in order, in the same undo step: with *Clip tempo* set to the
sample's tempo the loop follows the project tempo, on *auto* the notes fall where the slices are at the
project tempo. Notes are written at velocity 127 so that the slices play at their recorded level.

## Editing a zone's audio

*Edit audio...* opens the [Audio Editor](AUDIO_EDITOR.md) on the zone: the whole file, positions in
frames of the file. Every operation that changes samples writes a new file and points **every zone of
that sampler that plays the old file** at it, with their points moved by cut, delete and paste, as one
undo step. *Trim* sets the zone's start and end without writing a file. Split, *to new clip* and
*Print pitch edits* do not apply.

## MCP and CLI

Tools: `sampler_load`, `sampler_add_samples`, `sampler_set_zone`, `sampler_clear_zone`,
`sampler_slice`, `sampler_send_clip`, `sampler_record`, `sampler_resample`, `sampler_open_editor`.
Resource: `baccan://sampler/zones` (zones, credits). `sampler_load`, `sampler_add_samples` and
`sampler_set_zone` take `author`, `source`, `licence`. The Audio Editor tools take `zone_id` instead of
`clip_id`. `sampler_spread_keys` lays the key ranges between the roots, `sampler_move_slice` moves a
boundary of a sliced sampler, and `snap_to_zero: true` on `sampler_set_zone` moves the points given in
that call to zero crossings. A multi-file load lists what it could not read in `unread_files`.

```bash
python3 tools/baccan_ctl.py sampler load ~/Music/hit.wav
python3 tools/baccan_ctl.py sampler zones
python3 tools/baccan_ctl.py sampler set-zone 5 --zone 0 --loop forward --loop-start-seconds 0.2 --crossfade-ms 20
python3 tools/baccan_ctl.py sampler slice 5 --method beats --bpm 90 --beats-per-slice 0.25 --midi --source-bpm 90
python3 tools/baccan_ctl.py sampler record start --source input --input 1
python3 tools/baccan_ctl.py sampler record stop --track 5
python3 tools/baccan_ctl.py audio edit 5 0 reverse --zone
```

## The preset player

The engine takes a `sampler::Program` of plain zones and `sampler::Settings`; it knows nothing about
the project, the host or files. The [preset player](PLAYER.md) (M31) is its second adapter: it builds
programs from pack manifests or SFZ files and exposes macro parameters. Zones may carry an envelope of
their own (with hold), exclusive groups (`group` / `off_by`), round robin by count, random layers and a
velocity sensitivity; the sampler window does not edit these.

## Limits

- Samples are preloaded in memory (no disk streaming).
- No time stretching in the instrument: pitch and speed move together.
- Zones sharing one file share its memory when loaded by the same command or from the same project;
  the same file on two tracks is held twice.
- The standalone CLAP plugins do not include the sampler.
- Drive is not oversampled: hard drive on bright material aliases.
- User presets save the sound settings, not the zones (a pack format is M31).
- Audio clips carry no credits, so bounced or frozen sampler audio does not show them.
- Tempo-synced LFOs, real-time stretching, per-zone envelopes and ping-pong loops are not there yet
  (see M30 in the ROADMAP).
