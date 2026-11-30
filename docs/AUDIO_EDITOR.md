# Audio Editor

A waveform editor for **one audio clip**, in the spirit of FL Studio's Edison. It is an editor window
like the [Pitch Editor](PITCH_EDITOR.md) (a tab over the Timeline, can be floated or detached), not a
mixer plugin. How to use it: [USER_GUIDE.md](USER_GUIDE.md#310-editing-audio-audio-editor).
Decision record: D-024.

## Code map

| What | Where |
|------|-------|
| Operations, region mapping, measurements, waveform overview | `src/core/audio_edit.{hpp,cpp}` |
| Commands (`edit_clip_audio`, `set_clip_window`, `split_clip_at`) | `src/core/command_bus_audio_edit.cpp` |
| Background jobs (edits, loading, measuring), clipboard, *Save as sample* | `src/audio/audio_edit_service.{hpp,cpp}` |
| Looping range preview | `AudioEngine::start_range_audition` (`src/audio/audio_engine.*`) |
| Panel | `src/ui/panels/audio_editor_view.{hpp,cpp}` |
| MCP tools | `src/ai/mcp_audio_edit.{hpp,cpp}`; CLI `tools/baccan_ctl.py audio ...` |
| Tests (`[audio-edit]`) | `tests/core/test_audio_edit.cpp`, `tests/audio/test_audio_edit_service.cpp`, `tests/ai/test_mcp_audio_edit.cpp`, `tests/ui/test_audio_editor_ui.cpp`, one case in `tests/ui/test_timeline_menus_ui.cpp` |

## Positions

Everything is counted in **samples of the clip's audio at its own speed**, from the first sample the
clip plays (0). For a stretched or varispeed clip these are samples of the original recording, not of
the timeline. `core::clip_audio_region` converts through `core::clip_tune_map`, the one mapping that
matches what the engine plays (D-017; `ClipTimeline` for clips that follow the tempo, D-022); timeline
positions follow the tempo map.

A clip longer than its audio plays silence after it: the editor shows the audio only.

## Operations

| Operation (MCP / CLI name) | Applies to | New file | Pitch-edited clips |
|----------------------------|------------|----------|--------------------|
| `trim` | selection (required) | no | edit kept |
| `split` | cursor | no | edit kept |
| `to_new_clip` | selection (required); cuts the clip at its edges | no | edit kept |
| `copy` | selection or clip | no | allowed (copies the original audio) |
| `cut`, `delete` | selection (required, not the whole clip); what follows moves up | yes | refused |
| `paste` | inserts at the cursor or replaces the selection; other sample rates are resampled | yes | refused |
| `reverse` | selection or clip | yes | refused |
| `silence`, `fade_in`, `fade_out`, `gain`, `remove_dc` | selection or clip | yes | edit kept |
| `normalize_peak` | selection or clip; the highest sample reaches `peak_db` | yes | edit kept |
| `normalize_loudness` | selection or clip, at least 400 ms; integrated loudness (BS.1770) reaches `lufs`, with a true-peak ceiling (default -1 dBTP, can be turned off) | yes | edit kept |
| `mono` | the whole clip: mix, left or right | yes (one channel) | edit kept |
| `bake_pitch` (*Print pitch edits*) | renders the pitch edits into the audio and removes them | yes | |
| `save_sample` | writes the selection or clip, as it plays, to the sample folder | in the sample folder | rendered |

Fades are linear. Silence and gain have hard edges at the selection boundaries; use *Snap to zero
crossings* or a fade where that clicks. An edit that would change no sample is refused, so that it
does not leave an empty undo step.

The **clip gain** slider in the editor is the ordinary non-destructive clip gain of the Timeline.

## Non-destructive model

- A file on disk is **never rewritten**. An operation that changes samples writes a new 32-bit float
  WAV (one channel when both channels are the same) named `<name> (edit).wav`, numbered, into the
  project's recordings folder, and points **only the edited clip** at it.
- The new file holds the part the clip plays plus **5 seconds on each side** (`kAudioEditHandleSeconds`),
  so the clip's edges can still be dragged out a little. Pitch-edit notes move with the audio.
- Every change is **one undo step** through the `CommandBus`. Trim, split and *to new clip* only
  change the clip's position, length and offset.
- Saving a `.baccan` project embeds the files that clips use, like any other audio (D-014).

### What happens to shared, stretched and frozen clips

- **Split pieces that share a file:** editing one piece leaves the others untouched. The edited piece
  has its own file, so it no longer merges with its siblings (undo restores that).
- **Stretched and varispeed clips:** you edit the recording at its own speed; the stretch is applied
  again to the new file (computed in the background). The recording is the one the clip keeps in
  memory (its file is read only if it has none).
- **Clips that follow the tempo** (D-022): positions are samples of the take, as for any clip, while
  the clip's offset and length stay beats of the take (`source_tempo`). A new file starts later than
  the old one, so its source tempo is counted anew from its first sample, and tempo changes stay on
  the audio they were on (`core::edited_source_tempo`). Cut, delete and paste change the clip by the
  beats removed or inserted; pasted audio is taken to be at the tempo of the place it goes into.
  A change of *Follow*, *Keep pitch* or the source tempo while an edit is computed drops the edit.
  *Save as sample* writes what the timeline plays, stretched to the project tempo. A clip that does
  not follow but knows its source tempo gets that tempo recounted in the same way.
- **Frozen tracks:** read only. Listening, measuring, copying and *Save as sample* work.
- **Pitch edits:** see the table. Cut, delete, paste and reverse would move the audio under the notes,
  so they are refused until the edits are printed into the audio. The waveform and the numbers show
  the original audio; the preview plays the pitch-edited sound.

## Playback

*Play* (Enter) plays the selection, or from the cursor to the end, with the clip gain, through the
clip's live pitch render if it has one; clip fades and track effects are not applied. It stops the
transport. *Loop* repeats the range sample-accurately in the audio thread (2 ms declick at both ends),
and follows a new selection. Space, closing the editor, starting the transport and any edit stop it.

A stretched clip is previewed with its stretched rendering, as it sounds on the Timeline. A clip that
**follows the tempo and keeps its pitch** is previewed at the take's own speed and pitch (not
stretched); one whose pitch follows the speed is previewed at the average speed, and so the pitch,
that the Timeline gives it.

## Threads and real-time safety

- Edits (reading the source, processing, writing the file, stretching it) run on one worker thread;
  loading, the waveform overview and measurements on a second one. The main thread applies a finished
  edit in `AudioEditService::poll`, and drops it (deleting the file) if the clip changed meanwhile.
- One edit runs at a time; another request is refused until it is applied.
- MCP requests run on the UI thread and therefore never wait: `audio_clip_edit` returns `running` and
  the client polls `audio_edit_status` (`wait_ms` is capped at 50).
- The audio thread only gained a loop flag and a position report in the sample preview (two atomics,
  no allocation; checked with the allocation counter in `[audio-edit]`).

## Cost on long files (measured)

Ten minutes of 48 kHz stereo (28.8 million samples), release build, offscreen app, while other builds
were running:

| What | Time (background) |
|------|-------------------|
| Measure the whole clip (peak, true peak, RMS, LUFS) | 1.5 to 5 s |
| Normalize loudness | 3 to 4 s |
| Gain, delete, reverse | 0.7 to 1.4 s |
| Split, trim, undo | instant |

The longest time the UI thread was busy was at most 33 ms in five of six runs; one run showed two
stalls of 0.5 and 0.8 s that four repeats did not reproduce. Importing the file (the ordinary
Timeline import, not the editor) blocks for about 0.15 to 0.3 s.

**Memory and disk are the real cost.** Each edit of that clip writes about **230 MB**, and the undo
history keeps every version in memory: the app used **1.28 GB** after four edits. There can be 256
undo steps. Edit files are not deleted when an edit is undone (redo needs them), nor afterwards. For
clips of ordinary length this is a few MB per edit; on very long takes, split off the part to work on
first (*To new clip*): the next edit then writes only that part.

## MCP and CLI

| Tool | CLI | Purpose |
|------|-----|---------|
| (resources) | `audio list` | The audio clips with their track and clip numbers (`T C` below) |
| `audio_clip_info` | `audio info T C [--start N --end N \| --start-s S --end-s S]` | Length, channels, speed, `follow_tempo`, `source_bpm`, frozen, pitch edits, measurements (poll while loading / measuring) |
| `audio_clip_edit` | `audio edit T C OPERATION [...]` (waits) | One operation of the table |
| `audio_edit_status` | `audio status` | The latest edit |
| `audio_editor_open` | `audio open T C [--start-s S --end-s S] [--zoom]` | Show the editor (running app) |

Positions of a clip count from the first sample it plays (`audio_waveform` and `audio_preview` use the
same); those of a sampler zone count the file. `snap_to_zero: true` on `audio_clip_edit` moves the ends
of the selection to zero crossings, listed in `snapped` (command line: `do audio_clip_edit`).

```bash
python3 tools/baccan_ctl.py audio list
python3 tools/baccan_ctl.py audio info 3 1
python3 tools/baccan_ctl.py audio edit 3 1 normalize_loudness --lufs -16
python3 tools/baccan_ctl.py audio edit 3 1 delete --start-s 1.5 --end-s 2.0
python3 tools/baccan_ctl.py audio edit 3 1 split --at-beat 12
```

## Limits and open items

- Tested with synthetic signals and synthetic input; **not yet used with a real mouse or judged by ear**.
- Level operations process only what the clip plays: audio revealed by dragging an edge out is not
  processed.
- Pasting at a lower sample rate uses cubic interpolation without a low-pass filter.
- Followed clips: the preview does not play the stretch to the project tempo; *Reverse* leaves tempo
  changes of the source where they were, not mirrored; *Print pitch edits* on a clip whose pitch
  follows the speed renders them for the speed it has at that moment.
- Only linear fades; no curve editor, noise reduction, time stretching or pitch tools here (see the
  Pitch Editor), no marker or loop points in the audio, one clip at a time.
- After a `.baccan` project is reopened its audio is extracted under adapted names (`voce _edit_ 2.wav`),
  so the next edit is called `voce _edit_ 2 (edit).wav`: cosmetic.
- Memory and disk growth on long files (above): releasing old buffers from the undo history and
  cleaning up unused edit files would be the next step.
