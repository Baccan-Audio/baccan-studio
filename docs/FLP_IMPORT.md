# FL Studio project import (`.flp`)

Baccan Studio can import FL Studio projects (tested on FL 12.3 → 26.1). The import is a
**conversion**, not an emulation: FL plugins do not run on Linux, so every channel is mapped to
the closest first-party Baccan instrument and the report lists everything that was approximated
or skipped.

## Entry points

| Where | How |
|-------|-----|
| UI | **File → Import FL Studio Project (.flp)…** — opens a report window; *Add sample folder & re-import* remembers extra sample folders (`settings.json` → `flp_sample_dirs`) |
| CLI | `baccan-studio --import-flp=song.flp [--flp-samples=DIR ...] [--save-project=song.baccan.json] [--export-wav=song.wav]` |
| MCP | tool `project_import_flp` `{path, sample_dirs[]}` → counts, mappings, missing samples, warnings, `report` |
| baccan_ctl | `python3 tools/baccan_ctl.py import-flp song.flp --samples DIR` |

The import replaces the current project in **one CommandBus step** (Ctrl+Z restores the previous
project). The startup `--import-flp` option resets the model instead (no history yet).

## What is converted

| FL Studio | Baccan |
|-----------|--------|
| Tempo, time signature, title | Transport BPM / time signature, project title |
| Channel (generator plugin) | Instrument track with `baccan.synth` preset chosen by keywords in the channel/plugin/mixer-insert name (bass → *Reese Sub Bass*, brass/horn → *80s Synth Brass*, spiccato/pluck → *Pluck Arp*, strings → *PWM Hollow Strings*, keys/bell → *Crystal Bell Keys*, pad/choir → *Warm Analog Pad*, lead/synth → *Wide SuperSaw Lead*, 8bit/chip → square-wave patch) |
| FPC / drum plugins | `baccan.drums` (GM note layout kept) |
| Sampler channel, WAV found, ≤ 3 distinct keys | Audio track, one clip per note (the real sample) |
| Sampler channel otherwise | `baccan.drums` on the GM pad matching the name (kick 36, snare 38, clap 39, hat 42/46, crash 49, ride 51, tom 45) or a synth |
| Pattern placed in the playlist | One MIDI clip per channel per playlist item (respects item start offset / length) |
| Audio clip channel in the playlist | Audio clip; start offset (ms) → `source_offset_beats` |
| Channel volume / pan + mixer insert fader / pan | Strip gain (dB, 40·log10 approximation) and pan |
| Mixer insert effects | Up to 4 inserts: reverb → `baccan.reverb`, delay → `baccan.delay`, chorus/flanger/phaser → `baccan.chorus`, EQ → `baccan.eq3`, compressor/limiter/maximus → `baccan.compressor`; master insert → master inserts |
| Channel colour | Track colour |
| Playlist time markers | Timeline markers (time-signature and action markers are reported, not imported) |

If the playlist is empty, patterns are placed one after another.

## Not converted (reported)

- Automation clips, layer channels, MIDI Out / Fruity Dance.
- Muted playlist items, channels not used in the playlist.
- Effects without a Baccan equivalent (vocoders, Auto-Tune, Edison, …).
- Non-WAV samples (MP3/OGG/FLAC); audio is not time-stretched to the project tempo and Sampler
  notes are not pitch-shifted.
- Plugin presets/state: sounds are approximations.

## Samples

FLP files store Windows paths such as `%FLStudioData%\Patches\Packs\Drums\Kicks\FPC 1 Kick.wav`.
Samples are matched **by file name** (case-insensitive) in the folder of the `.flp` (recursively)
and then in every configured sample folder. Copy FL's `Data/Patches` folder or your sample
libraries somewhere reachable and add it as a sample folder.

## File format notes (for maintainers)

Implementation: `src/core/flp_reader.{hpp,cpp}` (parser) and `src/core/flp_import.{hpp,cpp}`
(conversion). Tests: `tests/core/test_flp_import.cpp` (synthetic FLPs; set `BACCAN_FLP_CORPUS` to
a folder of real `.flp` files to also parse a corpus).

- Header `FLhd` (u32 6, i16 format, u16 channels, u16 PPQ), then `FLdt` with TLV events. Ids
  0–63 carry 1 byte, 64–127 2 bytes, 128–191 4 bytes, 192–255 a varint length + data.
  **FL 26 quirk:** id 172 carries 3 bytes.
- Text is UTF-16LE from FL 11 on; the version (199) is ASCII.
- Key ids: 156 tempo×1000, 17/18 time signature, 64 new channel, 65 new pattern, 21 channel type
  (0 sampler, 2 generator, 3 layer, 4 audio clip, 5 automation), 22 (≤ FL 24, i8) / 104 (FL 25+,
  u16) mixer insert, 128 colour (BGR), 201 plugin internal name, 203 display name, 196 sample
  path, 219 levels (pan, volume), 224 notes (24 bytes each), 193 pattern name, 233 playlist,
  236 insert flags (start of mixer), 98 slot index (closes a slot's plugin events), 147 insert
  output (closes an insert), 204 insert name, 225 mixer params (12-byte records, id 0xC0 volume,
  0xC1 pan, insert = bits 6–12 of the channel word relative to the smallest one), 148 time-marker
  position (bits 24–27 = kind: 0 marker, 8 time signature, others action markers) + 205 its name.
- Playlist item size: 32 bytes (≤ FL 20), 60 (FL 21–24), 80 (FL 25), 88 (FL 26); detected from
  the `20480` pattern-base marker. Track = 499 − index (198 − index on FL 12). Pattern start
  offsets are int32 ticks, audio offsets float32 milliseconds.
