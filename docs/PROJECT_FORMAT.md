# `.baccan` project format

> Finalized in M3 (`src/core/project_io.cpp`). Serialized with [nlohmann/json](https://github.com/nlohmann/json). Normative requirements: [SPEC.md §12](../SPEC.md#12-persistence).

## File identity

- Extension **`.baccan`** (MIME `application/x-baccan-project`). Since M21 (D-014) a `.baccan` file is
  a **self-contained container**: a ZIP archive holding `project.json` plus the audio of every clip,
  so a project is one file that can be moved, backed up and opened on another machine. (`.bsp` was
  rejected as an extension: it is used by Quake / Half-Life / Source maps.)
- The variant is detected from the first bytes when opening: `PK\x03\x04` is a container, `{` is
  JSON text. Text projects (the short-lived text `.baccan` of M20 and the legacy `*.baccan.json`)
  therefore keep opening. Saving always writes the container for `.baccan`; *Save* on a legacy
  project opens *Save As…* with the new name and leaves the old file untouched.
- Every `project.json` carries `"format": "baccan-project"` next to the mandatory
  `format_version`. A JSON file with another `format` value is rejected ("Not a Baccan project file").

## Container layout

```text
song.baccan                  (ZIP, zip64-capable, readable with unzip / Python zipfile)
├── project.json             the JSON described below, deflate-compressed
└── audio/
    ├── 001-take-1.wav       original bytes of every audio source, stored uncompressed
    ├── 002-loop.mp3
    └── 003-clip.wav         clips that only exist in RAM are stored as 32-bit float WAV
```

- In the container, a clip's `audio_path` is the entry name (`audio/001-take-1.wav`). Sources used by
  several clips are stored once. Original bytes are kept (an MP3 stays an MP3), so nothing is
  re-encoded; files are copied in a streaming fashion, so projects of any size can be saved.
- Opening extracts the audio into a content-addressed cache (`~/.cache/baccan-studio/assets/`,
  override with `$BACCAN_CACHE_DIR`) and the clips point at the extracted files; the cache is
  garbage-collected (30 days unused). Nothing is ever written next to the project.
- Recordings of a container project are written to a per-project working directory in the cache
  (`<cache>/work/<id>/Recordings`) and embedded when the project is saved, so takes are not stored
  twice next to the project file.
- Autosave stays cheap: it writes the *text* form (no audio copied) that keeps pointing at the cache
  and working files.
- To inspect a project without Baccan: `unzip -p song.baccan project.json | less`.
- Not embeddable: sample libraries owned by third-party plugins (Kontakt, …) live outside the project.

## Principles

- `project.json` is human-readable (`2`-space indented JSON, keys sorted) and the container is a standard ZIP.
- Mandatory integer `format_version` (currently `1`); the loader validates it.
- Stable integer IDs (`id`, `instance_id`) preserved across save/load round-trips (`SPEC PS-2`).
- Audio referenced by `audio_path`: an embedded entry name in a container, otherwise a path (relative to the project folder or absolute, `SPEC PS-3`); preloaded into RAM (`AudioClipBuffer`) on load (`SPEC CL-2`).
- Built-in device parameters stored as `{ "id": <param_id>, "value": <normalized_0_to_1> }` arrays; external plugin state stored as `state_b64` blobs (`SPEC PS-4`).
- Audio clips (M16, optional): `playback_rate` (source seconds per timeline second) and `preserve_pitch` (time-stretch vs varispeed); `source_offset_beats` is the offset into the source file.
- Audio clips (M22, optional): `gain_db` (-60..+24), `fade_in_beats`, `fade_out_beats` (linear, timeline beats); absent = 0.
- Audio tracks (M17, optional): `input` = `{first_channel (0-based engine input), stereo, monitor}`; `armed`.
- `markers` (M14, optional): Timeline section markers sorted by `beat`; `color` is `0xRRGGBBAA` as an integer. Files without markers load unchanged.
- UI layout is **not** stored in the project but per user in `~/.config/baccan-studio/` (`SPEC PS-5`).

## Schema (`format_version: 1`)

```json
{
  "format": "baccan-project",
  "format_version": 1,
  "title": "Baccan First Playable Demo",
  "app": { "name": "Baccan Studio", "version": "0.1.0-alpha" },
  "transport": {
    "bpm": 120.0,
    "time_signature": [4, 4],
    "loop": { "enabled": true, "start_beat": 0.0, "end_beat": 16.0 }
  },
  "markers": [
    { "id": 1, "beat": 0.0, "name": "Intro", "color": 3768594687 },
    { "id": 2, "beat": 32.0, "name": "Chorus", "color": 3762965247 }
  ],
  "tracks": [
    {
      "id": 1,
      "kind": "instrument",
      "name": "Lead Synth",
      "color": "#E0A030",
      "strip": { "gain_db": -1.5, "pan": -0.1, "mute": false, "solo": false },
      "instrument": {
        "instance_id": 1,
        "plugin_id": "builtin.basic_synth",
        "params": [ { "id": 0, "value": 0.34 }, { "id": 3, "value": 0.74 } ]
      },
      "inserts": [],
      "sends": [
        { "aux_track_id": 3, "enabled": true, "gain_db": -5.0, "pre_fader": false }
      ],
      "clips": [
        {
          "id": 1,
          "type": "midi",
          "name": "Baccan Lead Motif",
          "start_beat": 0.0,
          "length_beats": 16.0,
          "notes": [
            { "id": 1, "pitch": 69, "velocity": 105, "start_beat": 0.0, "length_beats": 0.75 }
          ]
        }
      ]
    }
  ],
  "aux_tracks": [
    {
      "id": 3,
      "kind": "aux",
      "name": "Aux Reverb",
      "color": "#408CE6",
      "strip": { "gain_db": -2.0, "pan": 0.0, "mute": false, "solo": false },
      "inserts": [
        {
          "slot_index": 0,
          "instance_id": 3,
          "plugin_id": "builtin.reverb",
          "params": [ { "id": 0, "value": 0.78 }, { "id": 3, "value": 1.0 } ]
        }
      ]
    }
  ],
  "master": {
    "strip": { "gain_db": 0.0, "pan": 0.0, "mute": false, "solo": false },
    "inserts": []
  }
}
```

A complete working example is committed in [`assets/demo/first_playable_demo.baccan`](../assets/demo/first_playable_demo.baccan).
