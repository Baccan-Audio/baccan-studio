# `.baccan.json` project format

> Finalized in M3 (`src/core/project_io.cpp`). Serialized with [nlohmann/json](https://github.com/nlohmann/json). Normative requirements: [SPEC.md §12](../SPEC.md#12-persistence).

## Principles

- Human-readable and git-friendly (`2`-space indented JSON).
- Mandatory integer `format_version` (currently `1`); the loader validates it.
- Stable integer IDs (`id`, `instance_id`) preserved across save/load round-trips (`SPEC PS-2`).
- External audio referenced by `audio_path` (resolved relative to the project folder when relative, `SPEC PS-3`) and preloaded into RAM (`AudioClipBuffer`) on load (`SPEC CL-2`).
- Built-in device parameters stored as `{ "id": <param_id>, "value": <normalized_0_to_1> }` arrays; external plugin state stored as `state_b64` blobs (`SPEC PS-4`).
- Audio clips (M16, optional): `playback_rate` (source seconds per timeline second) and `preserve_pitch` (time-stretch vs varispeed); `source_offset_beats` is the offset into the source file.
- Audio tracks (M17, optional): `input` = `{first_channel (0-based engine input), stereo, monitor}`; `armed`.
- `markers` (M14, optional): Timeline section markers sorted by `beat`; `color` is `0xRRGGBBAA` as an integer. Files without markers load unchanged.
- UI layout is **not** stored in the project but per user in `~/.config/baccan-studio/` (`SPEC PS-5`).

## Schema (`format_version: 1`)

```json
{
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

A complete working example is committed in [`assets/demo/first_playable_demo.baccan.json`](../assets/demo/first_playable_demo.baccan.json).
