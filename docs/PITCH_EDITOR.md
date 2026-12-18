# Baccan Tune — pitch and time editor (design)

> **Status:** design for a milestone-sized feature (ROADMAP M26). **Stages 1 to 5 are implemented:**
> [analysis](#stage-1-the-analysis-library), the [editor](#stage-2-the-editor-and-the-edit-model),
> the [renderer with live preview](#stage-3-the-renderer-and-the-live-preview),
> [clip integration](#stage-4-clip-integration) (the edits are heard on the timeline, in the editor
> and in every export) and the [harmony tools](#stage-5-harmony-tools). Stage 6 (polyphonic) is not
> started. Everything is measured on **synthetic** voices; nobody has judged it by ear on a real
> recording yet.
> **Decided (2026-11-24):** option A, a clip editor, with timeline playback, live preview and harmony
> tools.

## Goal

Edit the pitch and timing of recorded audio note by note, in the spirit of Celemony Melodyne and
Steinberg Newtone: the audio is analysed into notes, each note is drawn as a "blob" on a piano grid,
and dragging a blob re-pitches or re-times the audio underneath. The interface should be as
beautiful as it is fast to use.

First target: **monophonic material** (voice, bass, lead instruments). Polyphonic detection (chords,
guitar, piano) is a separate, research-grade stage.

## What the user can do

| Tool | Behaviour |
|------|-----------|
| **Pitch** | Drag a note up or down; snap to semitones, to the song's scale or free (Alt). |
| **Pitch correction** | *Correct pitch* macro: centre drift, pull towards the nearest scale note with *amount* and *speed*. |
| **Timing** | Drag a note's start / end; stretch the neighbours; quantize note starts to the grid. |
| **Vibrato / drift** | Sliders per note (or selection): reduce or exaggerate vibrato depth, remove slow pitch drift. |
| **Formant** | Shift formants independently of pitch (keeps a voice natural when re-pitched by more than ~3 semitones). |
| **Split / merge / gain** | Cut a blob in two, join two blobs, per-note level. |
| **Harmony** | Make extra voices (third, fifth, octave ...) from the melody, each on its own new track. |

Everything is undoable and available from the MCP / CLI like any other edit (AGENTS invariants 3 and 7).

## Interface sketch

- A dark piano-roll grid (the app's palette: ink background, amber blobs, sea-blue for selected
  material), key labels on the left with the scale highlighted.
- Each note is a rounded blob with the **waveform drawn inside** and a thin **pitch curve** on top;
  corrected notes show a ghost of the original pitch.
- Minimap and zoom on both axes, playback cursor following the transport, scrub with the mouse.
- Toolbar: tool selector, scale / key, correction amount and speed, snap, solo of the edited clip.

## Architecture

```text
audio clip ──► analysis (offline, background thread)
                 pYIN pitch track ─► note segmentation ─► vibrato / drift estimation
                                          │
                  user edits (PitchEdit data in the clip) ◄── CommandBus (undoable)
                                          │
                  renderer (offline, background): phase-vocoder / PSOLA ─► processed buffer
                                          │
                  engine plays the processed buffer (same path as a frozen track)
```

- **Non-destructive.** The clip keeps its source buffer and a list of `PitchNote`s (detected pitch in
  cents, target pitch, start / end, vibrato scale, formant shift, gain). The processed buffer is a
  cache that can be rebuilt; the project stores the edits, not the rendered audio.
- **Analysis and rendering are never on the audio thread.** The engine only reads a finished,
  immutable buffer (the same immutable-plan rule as the rest of the engine).
- **Pitch detection:** pYIN (probabilistic YIN) with an HMM to pick the voiced track, then note
  segmentation on the smoothed pitch and energy. Accuracy target: within 10 cents on clean
  monophonic material.
- **Pitch shifting / time stretching:** **TD-PSOLA** on voiced audio (formants kept by construction,
  formant shift by resampling the grains), overlap-add on unvoiced audio. The phase vocoder first
  planned here was [left out](#why-this-method) for monophonic material.
- **Polyphonic (stage 6):** multi-pitch estimation (NMF or a neural model) and per-note separation.
  This is a research stage with no guaranteed quality bar.

## Stages

1. **Analysis library** (pure C++, no UI; **done**, see [Stage 1](#stage-1-the-analysis-library)):
   pYIN, note segmentation, vibrato / drift; synthetic test signals with known pitch (glides, vibrato,
   noise) and a cents-error report. It lives in `src/tune/` for now and is written so it can move to its
   own `baccan-tune` repository.
2. **Editor window** with blobs, waveform, tools and undoable edits (drawn with the host's ImGui, see
   D-018), playing the *unprocessed* audio with a note-accurate pitch curve overlay.
3. **Renderer** (**done**, see [Stage 3](#stage-3-the-renderer-and-the-live-preview)): pitch shift,
   time stretch and formant control; tests on measured pitch ratio, duration, formants, transients and
   seams. The artefact review **by ear is still open**.
4. **Clip integration** (**done**, see [Stage 4](#stage-4-clip-integration)): playback from the
   timeline, cache handling, export / freeze / bounce / stems, MCP and CLI, user guide.
5. **Harmony tools** (**done**, see [Stage 5](#stage-5-harmony-tools); added by the maintainer).
6. **Polyphonic** analysis, only if the earlier stages are solid.

## Where it lives: a clip editor (decided)

The maintainer chose **option A**: *Edit pitch…* on an audio clip opens the editor, and the edits
belong to the clip (non-destructive, saved in the project). The alternative, an insert device that
captures the track while you play (how Melodyne works as a plugin without ARA), was rejected: it
needs a capture pass and the song position inside the device, and it is what makes similar tools
unreliable when synchronised with a host.

## Requirements added by the maintainer

1. **Anchored to the timeline.** The edited clip plays from the timeline in real time, in sync with
   the other tracks, so it can be judged in the mix; the editor can also play it on its own. No
   separate "transfer" step and no drifting: the clip keeps its position, and the renderer produces
   audio of exactly the same length and alignment (time edits move the notes inside the clip, not
   the clip's start).
2. **Live preview.** While you drag a note, the timeline plays the preview: the affected region is
   re-rendered quickly in the background (a short window around the edit) and swapped in
   atomically, so playback never waits, stutters or glitches; a full, high-quality render follows
   when you stop editing. This is a hard requirement, since the same idea is known to jam in other
   tools.
3. **Harmony tools.** Build harmonies from the clip's notes in a click: choose intervals (third,
   fifth, octave, or "in key" diatonic steps) or a chord shape, with per-voice gain, pan, small
   random timing / pitch drift for a natural choir and optional formant shift. A **Create harmony
   track** button writes the result to **new audio tracks on the timeline** (one per voice, or a
   mixed stack), each an ordinary pitch-edited copy of the clip that can be edited further.
   Tools such as Newton do not offer this.

## Stages (updated)

1. Analysis library (done).
2. Editor window and undoable note edits, with the unprocessed audio first (**done**).
3. Renderer (pitch shift, time stretch, formants) with the chunked live-preview path (requirement 2,
   **done**).
4. Clip integration: *Edit pitch…*, playback from the timeline (requirement 1), cache, freeze / bounce
   (**done**).
5. Harmony tools and *Create harmony track* (requirement 3, **done**).
6. Polyphonic analysis (research).

An ARA-style integration is out of scope (it needs host / plugin support for sharing the audio).

## Stage 2: the editor and the edit model

*Edit pitch...* in the context menu of an audio clip (or MCP `tune_open_editor`) opens the **Pitch
Editor** panel: a tab next to the Timeline that can be detached or floated. How to use it:
[user guide](USER_GUIDE.md#39-editing-pitch-baccan-tune).

| Part | Where |
|------|-------|
| Edit model and pure math (no UI, no engine) | `src/tune/edit.{hpp,cpp}` (`baccan_tune`) |
| Clip <-> source time, project JSON | `src/core/pitch_edit.{hpp,cpp}` |
| Undoable commands | `src/core/command_bus_tune.cpp` (clip merge: `command_bus_edit.cpp`) |
| Background analysis and caches | `src/audio/tune_service.{hpp,cpp}` |
| Editor panel | `src/ui/panels/pitch_editor_view.{hpp,cpp}` |
| MCP tools and resource | `src/ai/mcp_tune.{hpp,cpp}`; CLI `tools/baccan_ctl.py tune ...` |

### The edit model

An audio clip carries an optional `tune::PitchEdit` (`ClipModel::pitch_edit`, an immutable
`shared_ptr`): a scale, the length of the source and a list of notes. Each note keeps what the analysis
found (`source_start_s`, `source_end_s`, `detected_midi`, vibrato, drift, level, confidence) and what
the user changed:

| Field | Meaning | Neutral |
|-------|---------|---------|
| `start_s`, `end_s` | where the note plays in the edited audio | the source times |
| `offset_cents` | shift of the note's centre (±4800) | 0 |
| `correction` | 0..1 pull of the shifted centre towards the nearest scale note | 0 |
| `drift_scale` | slow pitch drift inside the note, 0..2 | 1 |
| `vibrato_scale` | vibrato (and jitter) depth, 0..2 | 1 |
| `formant_cents` | formant shift (±2400) | 0 |
| `gain_db` | note level, −60 (mute) .. +24 | 0 |

- **All times are seconds of the source recording.** Moving, trimming, splitting or duplicating a clip,
  or changing the tempo, never touches them. `core::ClipTuneMap` is the one conversion between the
  timeline and the source (it follows `clip_read_params`, so it matches the engine for trimmed,
  time-stretched and varispeed clips; a keep-pitch stretched clip is analysed on its stretched buffer
  and the times are scaled back by the rate).
- **Nothing is stored until the first change.** An unedited clip has no notes in the project: the editor
  and the MCP tools take them from the analysis cache (same ids every time, the analysis is
  deterministic). The first change stores the whole note list in the same undo step, so opening an
  editor never marks the project as modified. The project file gets a `pitch_edit` object on the clip
  only then (defaults are not written; older projects load and re-save unchanged).
- Output intervals of the notes are ordered and never overlap; dragging the edge two notes share moves
  both. `offset_cents` is relative to the detected pitch, so splitting a note (each half gets its own
  detected pitch) or transposing does not change the sound of anything else.
- Clip **split** and **duplicate** share the same object (each half shows the notes of the part it
  plays; trimming back brings edits back). **Merge** of seamless audio clips composes the edits: each
  part keeps its own notes, a note that differs on the two sides stays cut at the join, and an
  untouched split merges back to exactly the original.
- Frozen tracks refuse pitch edits like every other clip edit.

### Analysis in the app

`audio::TuneService` runs one analysis at a time on a low-priority worker thread, with progress and
cancel; nothing on the UI or audio thread waits for it. Results stay in memory per clip buffer and are
written to `<cache>/tune/<hash>.btune` (hash of the samples and settings, removed after 30 unused days
like other cache entries), so reopening a clip, also after a restart, needs no analysis. The pitch
curve is never stored in the project. Notes already stored in a project are drawn at once while the
curve is still loading.

### MCP and CLI

| Tool | CLI `tune ...` | What it does |
|------|----------------|--------------|
| `tune_analyze` | `analyze T C [--wait] [--force]` | starts the analysis, returns at once |
| `tune_get_notes`, `baccan://tune/{track}/{clip}` | `notes T C [--all]` | analysis state, scale, notes (never starts work) |
| `tune_set_note` | `set T C ID... --pitch A4 ...` | pitch, offset, steps, correction, drift, vibrato, formant, level, timing, reset |
| `tune_split_note` | `split T C ID --at S \| --beat B` | split a note |
| `tune_merge_notes` | `merge T C ID ID` | merge neighbouring notes |
| `tune_correct` | `correct T C --amount 1 --key A --scale natural_minor` (or `--style robot`) | correct pitch or apply a style, choose the scale |
| `tune_reset` | `reset T C [ID...]` | restore notes, or remove every edit |
| `tune_cancel` | `cancel T C` | cancel the analysis |
| `tune_open_editor` | `open T C [ID...]` | show the editor with notes selected |
| `tune_suggest_harmony` | `harmony-suggest T C` | key, chords and voice presets for [harmony voices](#stage-5-harmony-tools) |
| `tune_create_harmony` | `harmony T C --preset P \| --voice I[:DB[:PAN[:F]]] ... [--wait]` | create the harmony tracks |
| `tune_send_to_vocoder` | `vocoder T C [--octave N] [--keep-voice]` | the corrected notes to a [Baccan Vocoder](#sending-notes-to-a-vocoder) |

Every change is one `CommandBus` step. `T C` are the track and clip ids.

### Shared with the renderer and the harmony tools

- `tune::edit_frames(contour, edit, transpose)`: per source frame the output time, detected pitch,
  **pitch shift in semitones**, formant shift, gain and note id. `transpose` is
  `ClipTuneMap::transpose_semitones` (varispeed), so scale correction applies to what is heard. The
  editor draws its edited curve from the same function.
- `tune::time_map(edit)` / `source_to_output` / `output_to_source`: the piecewise-linear time warp from
  (0, 0) to (duration, duration), so the rendered audio has the same length and alignment.
- `tune::dirty_range(before, after, transpose)`: the output span an edit changes (the live preview
  starts there).
- `PitchEdit::is_identity()`: no processing needed. The immutable object pointer changes on every edit,
  so it keys the render cache.
- For stage 5 (harmony): a voice is a copy of the clip whose notes get `offset_cents` from
  `Scale::step()` (diatonic) or a fixed interval, plus formant, gain and small timing offsets.

### Verification and limits

- Tests: `ctest -L tune` (edit model, commands, project file, clip operations, time map, service
  progress / cancel / cache, MCP) and `ctest -L ui` (the editor driven headless with synthetic mouse and
  keyboard input).
- Only **synthetic** recordings have been tried (tones and a generated sung-like melody with vibrato,
  glides and breaths). Real voices have not, so segmentation quality in the editor is unknown there, and
  a real singer has not used the tools yet.
- No tool yet to add a note by hand or to move the boundary between two notes without moving audio.
  The editor does not choose its own key / scale automatically (the harmony voices get a suggestion).
- The solo preview's playhead is timed by the wall clock (the audition engine reports no position).

## Stage 3: the renderer and the live preview

| Part | Where |
|------|-------|
| Renderer (pure C++20, offline, deterministic) | `src/tune/render.{hpp,cpp}` |
| What the audio thread reads | `src/audio/tune_slot.hpp` |
| Live worker, offline renders | `src/audio/tune_render.{hpp,cpp}` |
| Measurements | `tests/tune/render_metrics.hpp`, `tools/tune_render_report.cpp` |

### Why this method

The target is one melody at a time (voice, bass, lead), and the live preview must never wait.

- **Voiced audio: TD-PSOLA.** The pitch marks (one per period) come from the pitch contour, refined by
  waveform similarity, and are computed once per recording. Each grain is two periods of the source
  with a window; placing grains closer or further apart changes the pitch, repeating or skipping them
  changes the time. The grain keeps its shape, so **the formants stay where they were** without any
  spectral envelope estimation; a formant shift resamples the grain (band-limited). Grain level is
  scaled by `sqrt(formant ratio / pitch ratio)` so loudness holds.
- **Unvoiced audio** (consonants, breaths) only moves in time: fixed 12 ms grains, each taken where
  it best continues the one before (similarity search), with the speed locked to 1 for ±15 ms around
  an onset so clicks and plosives are not smeared or doubled.
- **Silence** where notes are pulled apart; the neighbours fade into it over 8 ms. A **level-only**
  edit multiplies the original samples by a gain curve (5 ms ramps), no resynthesis.
- **No phase vocoder.** For monophonic material it would smear transients and add phasiness, cost more,
  and carry phase state from block to block, which breaks the property below. It remains the natural
  method for polyphonic material (stage 6). No third-party code or new dependency was added.

Transitions: the shift ramps in over about 40 ms **inside the edited note** next to an untouched one,
two edited notes glide into each other, and before a seam in voiced audio the last periods are nudged
(at most about 4 % each) so the processed audio runs in phase with the original it hands back to.

### Segments: what is processed, what is copied

A `RenderPlan` lists the **processed segments** of an edit (notes that changed, moved material, gaps),
each with a signature. Everything outside them **is** the source: not re-synthesised, bit identical,
untouched notes included. An unedited clip has no segment at all. Any range of a segment renders to
the same samples as the whole of it, so the live preview, the finished render and an export are the
same audio (one quality: there is no lower-quality preview mode). The processed signal crossfades with
the source over 8 ms inside the segment's ends. The output has the source's length and alignment.

For a **time-stretched** (keep-pitch) clip the stretched buffer is processed: it is what was analysed,
it is what plays, and the clip's read position stays the same; the price is that its audio is
processed twice. For a **varispeed** clip the buffer is the source and the scale correction takes the
transposition into account.

A clip that **follows the project tempo** (D-022) is analysed and processed on its source, whatever
the tempo, and the time stretch comes after: a tempo change repeats neither analysis nor pitch render.
While such a clip plays at another tempo, a note edit is heard once the whole clip has been stretched
again, *Solo* plays the stretched audio, and the editor draws a clip that crosses a tempo change at its
average speed.

### The live preview

- Each edited clip plays through a **slot**: an immutable *version* (the processed pieces over the
  clip's own buffer) that the worker publishes with one atomic exchange. The audio thread takes the
  newest version at the start of a block, **crossfades 12 ms** from the old one (a newer one waits for
  the crossfade to end) and hands the old one to the graveyard. No lock, no allocation, no reference
  counting and nothing to wait for on the audio thread; a full graveyard only delays the next swap.
- One **worker** thread. It re-renders only the segments whose signature changed. When more than 1.5 s
  of audio changed, it first publishes a **preview window** (1 s, starting 150 ms before the playhead
  if the playhead is in the changed span, else before the change) and then renders everything; a long
  render is abandoned at the next 8192-frame chunk when a newer change arrives (finished pieces are
  kept). Short renders and previews are always finished, so a continuous drag keeps updating.
- A split, duplicate, undone delete or unfreeze **takes over** a finished render of the same audio and
  edit (recently removed clips are remembered), without passing through the unedited sound.
- **Pitch drags use the normal engine resync.** Skipping it for pitch-only changes was considered and
  measured first: `sync_from_project` takes 2 µs on the demo songs and 1.45 ms (median; 2.3 ms worst
  of 300) on a project with 37 tracks, 515 clips and 65 000 notes, on the UI thread, with a plan swap
  the engine already does without glitches. A second code path that must recognise "only the pitch
  changed" is not worth that.

### Measured quality

Synthetic source-filter voices (formants 700 / 1220 / 2600 Hz) with a known pitch; pitch measured with
the tracker of stage 1, formants with an LPC estimator and compared with an ideal voice synthesised at
the target pitch. `baccan_tune_render_report` prints these; the tests assert them with margins.

| What | Measured | Asserted |
|------|----------|----------|
| Pitch error, steady voice, 110 / 220 / 330 Hz, nine shifts from −12 to +12 st | at most 0.10 cents | mean < 0.5, max < 2 |
| Pitch error with vibrato (±35 c) after shifting | mean 5.1–8.5 c; the unprocessed voice already reads 5.3–7.9 c (tracker floor) | floor + 1.5 c |
| Vibrato scale 0 / 2 on a ±35 c vibrato | deviation 22 c → 1.9 c / 44 c | < 4 c at 0 |
| Level after shifting −12 … +7 st | within 1.2 dB at 110 and 220 Hz; −1.8 dB at 330 Hz, +7 st | < 1.6 dB (110, 220 Hz) |
| Level at +12 st | −1.1 (110 Hz), −4.9 (220 Hz), +1.8 dB (330 Hz): the formants are sampled by far fewer harmonics | not asserted |
| Formants after pitch shifting, 110 Hz | 0–8.4 % from the ideal voice over all nine shifts; plain resampling up to 57 % | < 9 % at −7, +3, +7 |
| Formants after pitch shifting, 220 Hz | 0–10.7 %; plain resampling up to 53 % | not asserted |
| Formants after pitch shifting, 330 Hz | 0–7.7 % except −3 st (20 %) and +3 st (35 %, where plain resampling reads 34 % too): the LPC estimator cannot be trusted with harmonics this far apart, so these are **not verified** either way | not asserted |
| Formant shift +300 / +500 c | 1.8 % from the ideal shifted voice | < 12 % of nominal, pitch < 1 c |
| Formant shift −300 / −500 c | 4.6 % / 14 % | not asserted (less accurate) |
| Moved note (−0.25, +0.25, +0.5 s): onset | within 1.5 ms | < 4 ms |
| 3 ms click in a gap stretched up to 2× or squeezed to half | width 2.67 ms before and after, energy ±0.00 dB | width + 0.4 ms, ±0.5 dB |
| Note stretched by 0.3 s | pitch 0.02 c, level 0.00 dB | < 0.5 c, < 0.5 dB |
| Seams (legato notes, ±2 … ±5 st, formant, timing) | no energy above 9 kHz beyond the source's | HF peak, curvature < 1.8× source, level > 0.45× |
| Level dip where an edited note begins (legato, +3 st, 12 ms windows) | −2.3 dB at its start, none at its end | covered by the line above; **listen for it** |
| Hand-over to the next note in a held tone (−4 … +5 st) | correlation with the original before the seam > 0.95 | > 0.95 |
| Notes pulled apart | exact digital silence between them | exact |
| Untouched material, identity edit | bit identical | bit identical |
| Chunks of 1, 97, 1024, 4096 frames; re-plan; fresh analysis | bit identical | bit identical |

### Speed and latency

Release build on the development machine, one render thread.

| What | Measured |
|------|----------|
| Render speed (every note shifted) | about 620–660× real time |
| Planning a 3-minute clip, every note edited | 221 ms the first time (finds the pitch marks), then 6.5 ms |
| Dragging one note of a 3-minute clip | plan ≤ 1 ms, render ≤ 1.2 ms per step |
| 60 s clip, one note changed: edit → new audio published | 3.6 ms (preview = finished) |
| 60 s clip, all 120 notes changed: preview / finished | 75 ms / 158 ms |
| One note held for 60 s (worst case for a drag): preview / finished | 3.8 ms / 101 ms |
| From publication to the speakers | up to one block, then a 12 ms crossfade |
| Engine paced in real time, a note dragged at 60 changes a second for 16 s (one capture, not a test) | 960 versions published, no allocation on the audio thread, sharpest sample-to-sample bend 0.0071 (0.0072 without dragging) |

### Limits

- **Synthetic material only.** Breath, jitter, creaky or breathy voice, consonant clusters, room sound
  and real instruments have not been tried; the analysis decides what counts as voiced, and its
  mistakes become rendering mistakes.
- PSOLA gets audibly artificial on large shifts (beyond about ±7 semitones), and unvoiced audio
  stretched far beyond 2× can sound grainy. Formant shifts downwards are less accurate than upwards.
- Monophonic only: chords or two voices come out wrong where they are processed.
- Mono analysis: both channels get the same grains.
- The waveforms on the timeline and under the editor's grid still show the **original** audio.
- Renders of removed clips (at most 12, and about ten minutes of audio) are kept for undo and
  unfreeze, with their audio, until the program closes or newer ones push them out.

## Stage 4: clip integration

- **Timeline playback.** The edited clip plays from the timeline in sync with everything else, through
  its slot; trim, clip gain and fades apply on top as before. **Split, trim, merge and duplicate** keep
  working (they share or compose the edit; the audio stays aligned).
- **Offline paths** render the edit synchronously before they play (export, loop export, stems, freeze,
  bounce, *Save as sample*; also `ai_audio_to_midi` and `ai_separate_stems`), with the same renderer,
  so what is exported is what is heard. `core::render_clip_sample` refuses a clip whose edit has not
  been rendered, so no path can save the old audio by mistake.
- **Editor.** *Play* and *Solo* play the edits (Solo reads the clip's live render, so changes made
  while it runs are heard). The header shows **Rendering** or **Preparing** with a percentage when the
  render takes more than 150 ms, and **Edits not rendered** with the reason if it fails; the timeline
  clip shows *rendering NN %* too.
- **Cache.** Rendered audio is kept in memory only, never in the project: the project stores the edit,
  and renders are rebuilt after loading (analysis from the disk cache, or computed again). **Until the
  first render is ready the clip plays its own audio** (a few milliseconds after loading with a cached
  analysis, a few seconds for minutes of audio without one). The same holds right after changing a
  clip's playback rate. Offline renders analyse on the spot if they must (the window waits).
- **MCP / CLI:** `tune_get_notes` and the resource report `render` (`not_edited`, `analysing`,
  `rendering`, `ready`, `failed`, `progress`, `up_to_date`); `baccan_ctl.py tune wait T C` waits
  until playback has the edit.
- Tests (`ctest -R` names in `tests/audio/test_tune_render.cpp`): playback equals the offline engine and
  the exported file; undo restores the original bit for bit; freeze, bounce, stems and *Save as
  sample* contain the edit; split / merge / trim / take-over; save and load; stretched and varispeed
  clips; Solo; swaps without allocation on the audio thread; a drag during playback with no click;
  cancellation; the preview window; latency.

## Stage 5: harmony tools

*Harmony...* in the Pitch Editor (or MCP `tune_create_harmony`) makes extra voices from the clip's
melody. How to use it: [user guide](USER_GUIDE.md#harmony-voices).

| Part | Where |
|------|-------|
| Intervals, chord fitting, voice edits (pure, no UI / engine / model) | `src/tune/harmony.{hpp,cpp}` |
| Key and chord conversion (D-021) | `core::tune_scale_of`, `core::chord_pitch_mask` in `src/core/pitch_edit.*` |
| The command that adds the tracks | `CommandBus::create_harmony_tracks` |
| Suggestion, presets, creation, render progress | `src/ai/tune_harmony.{hpp,cpp}` (shared by UI and MCP) |
| Window | `src/ui/panels/pitch_editor_harmony.{hpp,cpp}` |
| MCP tools / CLI | `src/ai/mcp_tune.cpp`; `baccan_ctl.py tune harmony-suggest`, `tune harmony` |

### What a voice is

A new **audio track** right after the source, holding a **copy of the clip**: the same audio buffer
(no new file, no new analysis, stored once in the `.baccan`), position, trim, speed, clip gain and
fades, with a `PitchEdit` of its own. Rendering, live preview, export, freeze and further editing in
the Pitch Editor therefore work as for any edited clip.

- The edit starts from the melody **as edited**: corrections, timing, vibrato, drift, formant, level
  and muted notes carry over.
- The track's fader is the source fader plus the voice's level (clamped to −60 … +6 dB), its pan is
  the voice's, and it gets the source's output and sends. **Inserts and automation are not copied.**
- With *Group the voices on one fader* a new Group track (feeding the source's output) receives them:
  this is the "mixed stack"; voices are never mixed down into one clip.
- All voices are **one undo step**. The source clip is not changed, so a frozen source works too.
- A voice is a snapshot: later edits of the melody do not change it.

### Intervals and key

| Kind | Where a note lands |
|------|--------------------|
| Steps of the key (second … seventh, ninth …, up or down) | Exactly on a note of the key: that many scale steps from the key's note nearest to the sung pitch. A sung note outside the key counts as its neighbour in the key (the lower one on a tie) |
| Unison, octave, two octaves | The sung pitch moved by whole octaves, so the singer's tuning is kept |
| Fixed semitones (−24 … +24) | The sung pitch moved by that many semitones |

Steps of the key need a seven-note scale (major, the minors, the modes). The key is **suggested and
always editable**; the candidates are offered in this order:

1. the **project's analysed key** (`core::analyze_harmony` on the MIDI clips, drum and muted tracks
   left out; with a key change, the key of the section the clip starts in);
2. the scale chosen for the clip in the editor, if it has seven notes;
3. the key analysed from the melody's own notes (at least six notes and four pitch classes).

With none of them no key is invented: the window waits for a choice and MCP answers `no_key`
(voices that only move in parallel need no key).

### Following the chords

Chords come from the project's MIDI under the clip; chords that are only implied by a melody or less
than 40 % sure are ignored. One rule, applied to voices that move by steps of the key: when the chord
covers at least half a note, the **sung note belongs to the chord** and the voice's note does not, the
voice moves to the nearest chord note at most **two semitones** away that stays at least a minor third
from the melody on the same side and is not taken by another voice. So over A minor a "third above" a
sung E becomes A (a fourth). Passing notes keep their parallel harmony. Switch it off with *Follow the
chords* (`follow_chords: false`, `--no-chords`).

### Natural variation

Per voice, from a seed (the same seed gives the same voices): each note edge moves by up to *Timing*
milliseconds (default 12; at most a fifth of the note, touching notes stay touching, notes never
cross), each note is detuned by up to *Tuning* cents (default 8), and the voice's formant shift is
added.

| Preset (`preset`) | Voices (level relative to the source, pan) |
|-------------------|--------------------------------------------|
| `third_above` (default) | third up (−6 dB, R 25 %) |
| `third_below` | third down (−6 dB, L 25 %) |
| `third_and_fifth` | third up (−6 dB, L), fifth up (−8 dB, R) |
| `wide` | third up (−7 dB, R), fifth down (−7 dB, L) |
| `choir` | third up, fifth up, octave down, with formant shifts |
| `octaves` | octave down (−8 dB), octave up (−12 dB) |
| `doubles` | two unisons panned left and right, formant ±80 cents |

Custom voices: up to 8, each with an interval, level, pan and formant.

### Rendering and progress

The voices are ordinary edited clips, so the one render thread works through them **one after the
other**; until a voice is ready it **plays the melody unchanged** (a louder unison for that time; on a
long clip a preview around the playhead comes first for each). The window shows *N of M voices ready*
with a progress bar, the editor header *Rendering harmony*, the timeline clips their own percentage;
`tune harmony --wait` returns when all are ready. Export, stems and freeze render synchronously and
always contain the harmony.

### Verification and limits

- Tests (`ctest -R harmony`, tags `[harmony]`): thirds from every degree of C major, octaves, fixed
  intervals, notes outside the key, varispeed, the chord rule, bounded and repeatable variation; one
  undo step for all voices and the unchanged source; key suggestion order; the rendered audio of three
  voices measured with the stage 1 tracker (within 8 cents of the planned notes, on a synthetic
  voice); the live renderer reaching *ready*; save and load with the audio stored once; MCP; the window
  driven headless.
- **Not judged by ear**, synthetic voices only; the window has not been used with a real mouse.
- **Breaths, consonants and notes the analysis did not find** (under 60 ms, very weak) play the
  original pitch in every voice, so they stack up and sound in unison.
- All voices share the singer's vibrato, in phase apart from the timing variation: they can sound like
  one processed voice rather than several singers. Octaves and large intervals sound synthetic (see
  the renderer's limits); a little formant shift helps.
- Chords are read from MIDI only (not from audio), per bar or half bar.

## Sending notes to a vocoder

0.2. *Vocoder...* in the editor (MCP `tune_send_to_vocoder`, CLI `tune vocoder T C`) hands the
corrected melody to a **Baccan Vocoder** (`baccan.vocoder`, baccan-fx), so the clip can be heard as a
vocoder part without playing it on a keyboard. Code: `src/ai/tune_vocoder.*` (shared by the window
and MCP) and `CommandBus::vocoder_notes_track`.

- **Notes.** Each note of the edit that the clip plays becomes a MIDI note: the pitch heard
  (`target_midi` plus the varispeed transposition, plus the chosen octave) rounded to the nearest
  semitone, from the note's start to its end on the Timeline (beats through the clip's time map, so
  tempo-following clips work), velocity from the note's level (64..127). Muted notes and notes outside
  the clip's window are left out; a note is trimmed to end before the next note of the same pitch.
- **Track.** An Instrument track with no instrument, named "*voice* (vocoder)", right after the voice
  track, with the vocoder in insert slot 1 keyed (sidechain) from the voice track and a MIDI clip
  "*clip* (notes)" covering the audio clip. The engine passes a track's notes to an effect whose
  `accepts_notes()` is true, so the vocoder's synth plays the clip. *Mute this voice* mutes the voice
  track: a muted track's pre-fader signal still feeds its sidechain keys.
- **Again.** Sending from the same clip again looks for an Instrument track with a vocoder keyed from
  the voice and a MIDI clip of that name, and replaces the clip's notes (and position) instead of
  adding a track. One undo step either way.
- **What it does not do.** The link is a snapshot: edits made afterwards reach the vocoder when the
  notes are sent again. Pitch inside a note (vibrato, drift, glides) is not sent: the vocoder holds the
  note, the classic hard-tuned vocoder sound. The voice the vocoder hears is the track's sound, so it
  is the pitch-corrected voice once rendered (for the vocoder only its spectrum matters).

## Hard tune, styles and the drag preview

Correction pulls a note's **centre** to the scale and keeps the sung movement around it, so even at 100 %
with the default drift and vibrato a voice stays natural. For the robotic effect a note has a **hard**
flag (`EditNote::hard`, saved as `"hard": true`):

- drift and vibrato count as zero, and the contour's period-to-period movement is removed;
- the pitch shift of every voiced frame of the note, and of the onset, tail and slide frames bridged to
  it, is `target - source`, so the output sits on the target;
- no smoothing between neighbouring notes and no ramp next to untouched audio: the pitch jumps.

Voiced audio further than the bridging reach from any note stays as sung. Styles
(`tune::apply_style`: *As sung*, *Gentle*, *Tight*, *Robot*, *Robot, one pitch*, *Deeper*, *Brighter*)
only set note values, so each can be adjusted afterwards.

Measured on a synthetic voice sung 25–35 cents off with 150 ms slides, vibrato and drift: frames within
15 cents of a note were 25 % as sung, 51 % with *Tight* and 99 % with *Robot*; on the held parts of the
notes the mean error was under 2 cents (`tests/tune/test_render.cpp`, `[style]`). How the effect sounds
on real voices has not been judged here.

The **preview** (setting `pitch_preview`: `voice`, `tone`, `off`) plays the grabbed note on a click and
at each new pitch of a drag, at most about ten times a second. *Voice* auditions the note through the
live render (the new pitch follows as soon as it is rendered) and stays silent while the transport runs.

## Note detection settings and audio without a note

Short, quiet or half-spoken syllables used to vanish: no note, so nothing to select or move. This
section says where they were lost and what the editor does about it now.

### Where syllables were lost

`tools/tune_detection_report.cpp` (`ninja -C build/release baccan_tune_detection_report`) builds a
phrase in a low male range (`tests/tune/phrase_gen.hpp`: syllables of 50-120 ms, quiet ones at -18 and
-30 dB, a breathy one at 0 dB SNR, a half-spoken one falling 400 cents, an "s" before a vowel, one at
82 Hz, a breath) and reports per syllable whether the tracker or the segmenter dropped it. With the
defaults:

| Syllable | Lost by | Why |
|---|---|---|
| 50 ms | segmenter, `min_note_seconds` 0.06 | only 3 voiced frames |
| 70-120 ms, quiet -18 / -30 dB, 82 Hz | (found) | |
| breathy, 0 dB SNR | tracker, `unvoiced_bias` | voiced probability about 0.25: the HMM stays unvoiced |
| half-spoken, falling | tracker, `unvoiced_bias` | as above |
| "s" + vowel | (found, late) | the note starts 73 ms after the audible onset: `edge_extend_seconds` 0.04 |
| breath | (no note: right) | |

`unvoiced_bias` hardly matters above 0.05: staying voiced already costs about log(1/8) per frame in the
HMM, so the bias only tips frames with a voiced probability near 0.2-0.3 once it is below about 0.05.
`switch_probability` 0.05, `min_level_db` -75 and other pYIN threshold priors changed nothing on the
phrase. The disk cache key also missed several settings (`switch_probability`, `bin_cents`, the
threshold priors, the glide and edge settings...): every setting is in it now (`kCacheVersion` 2).

On a real vocal (the "Voce pulita" take of a cover, 189 s, 48 kHz; read only, not listened to) no
voiced run lost its note to the length limit: what was missing was audio the tracker never called
voiced. Normal: 231 notes, 37.7 s audible without a note; Sensitive: 308 notes, 7.1 s left as
unpitched blocks; Strict: 210 notes. A second take: 235 / 58.1 s and 330 / 26.1 s.

### Detection settings per clip

`tune::DetectionSettings` (`src/tune/detection.*`) holds the seven values the user can change:

| Setting | Normal | Strict | Sensitive | Range |
|---|---|---|---|---|
| `min_note_seconds` | 0.06 | 0.10 | 0.03 | 0.02-0.5 |
| `unvoiced_bias` | 1 | 2 | 0.01 | 0.005-4 |
| `min_level_db` | -60 | -50 | -70 | -90..-20 |
| `split_cents` / `merge_cents` | 70 / 45 | 70 / 45 | 70 / 45 | 20-300 / 10-290, merge < split |
| `edge_extend_seconds` / `edge_level_db` | 0.04 / 14 | 0.03 / 14 | 0.10 / 24 | 0-0.2 / 3-40 |

Normal is exactly the analysis Baccan Tune always ran (a test compares the notes). The settings live in
`PitchEdit::detection`; the file has a `"detection"` object (the preset name and all seven values, so a
later change of a preset never changes a saved project) only when they are not Normal, so old projects
are byte for byte the same and open as Normal. `TuneService` keys its memory and disk cache on the
buffer, the time scale and a hash of the settings; the seed it returns carries them.

In the editor, **Detection: Normal** (top bar) opens Sensitivity (Strict / Normal / Sensitive) and
Advanced (each value with a tooltip, *Analyse with these settings*, *Reset*). The clip is analysed in
the background with a progress bar and *Cancel*; when it is ready the new notes replace the old ones in
one undo step (`CommandBus::set_pitch_detection`). Edits are carried over by `tune::rebase_edit`: an
edited note keeps its edits when exactly one new note covers most of it and it covers most of that
note (slivers under 20 % are not rivals); an edited unpitched block stays where the new notes leave
it free, or passes its move and level to the note that took it over. If anything would be lost the
editor asks first (*Apply and lose them* / *Keep the current notes*) and lists what; MCP refuses
with `edits_lost` and `lost_note_ids` unless `discard_lost` is given.

### Unpitched blocks

Audible audio that no note covers is found by `find_unpitched_regions` (level gate: the higher of
`min_level_db` and the 95th percentile level minus 45 dB; gaps up to 40 ms bridged, at least 30 ms,
snapped to the neighbouring notes' edges, never over a note). The editor draws these as dashed,
hatched blocks on the melody's line, labelled *no pitch*. They are not part of the edit, so an
untouched project renders exactly as before.

The first touch (a click, a drag or the Split tool) stores the block as an `EditNote` with
`unpitched = true`, in the same undo step as the drag that follows. A stored block moves in time,
splits and has a level, like a note, but it is never re-pitched: offset, correction, drift, vibrato,
formant and hard stay neutral (`sanitize`), scale correction, styles, pitch drags, harmony voices and
the vocoder skip it, and merging it with a note is refused. A stored block that was not changed renders
bit-identical. *Convert to note* (right-click or Inspector) makes it a note when its audio has a
reliable pitch (`reliable_pitch`: at least 3 voiced frames that are a fifth of the frames, or agree
within a semitone), and says why not otherwise.

### Add note and note boundaries

- **Add** tool (`Ctrl+5`, `tune::add_note`): drag over audio; the note gets the pitch where the drag
  started (the detected pitch over MCP when none is given), cut to the gap between the pitched notes
  around it; unpitched blocks under it give way. Without a reliable pitch it becomes an unpitched
  block and the editor says so.
- **Boundary** tool (`Ctrl+4`, `tune::set_note_boundary`): drag a note's start or end without moving
  audio. The note keeps its own source-to-output map, so it takes in (or gives back) the audio next to
  it, e.g. the consonant before a syllable; a note sharing that edge gives the same audio up; an
  unpitched block in the way is shortened. The detected pitch is measured again; an edited note keeps
  the pitch it was moved to. Dragging an edge with the Pitch or Time tool still stretches the audio.

### MCP and CLI

`tune_analyze` takes `sensitivity` (`strict` / `normal` / `sensitive`) and `detection` (any of the seven
values): the first call starts the analysis, a call once it is ready applies it. `tune_get_notes` lists
`detection` and `unpitched`; `tune_unpitched` lists the blocks (`block_id` 0 = found, not stored);
`tune_edit_unpitched` moves (`move_s`), sets the level, splits or converts one (by `block_id` or
`at_s`); `tune_add_note`, `tune_set_boundary`. CLI: `tune analyze --sensitivity sensitive --wait`,
`--detection unvoiced_bias=0.02`, `--discard-lost`; `tune unpitched`, `tune edit-unpitched --at 12.4
--move -0.03`, `tune add-note --span 3.1 3.3 --pitch A3`, `tune boundary T C NOTE start --at 8.13`.

### Verification and limits

Tests: `tests/tune/test_detection.cpp` (presets, every audible syllable of the phrase reachable as a
note or block with Normal and Sensitive, breaths and silence not notes, Sensitive finds the 50 ms
syllable and starts the "s" syllable at its consonant, store / move / never re-pitch, bit-identical
render, add note, convert, boundaries, rebase), `tests/core/test_pitch_edit.cpp` (undo steps, save /
load, old files, split / merge clips), `tests/audio/test_tune_service.cpp` (one cache entry per
setting), `tests/ai/test_mcp_tune.cpp`, `tests/ui/test_pitch_editor_ui.cpp` (find a word with no note,
drag it earlier: one undo step, the clip not split) and the CLI in `tools/test_mcp_song.py`.

Not judged by ear: whether the extra notes Sensitive finds on real singing are the right notes, and how
moved consonants and blocks sound. A block right against a note cannot move towards it until that
note's boundary is moved first.

## Stage 1: the analysis library

`src/tune/` builds the static library `baccan_tune` (namespace `baccan::tune`). It is plain C++20: no
SDL, ImGui, JACK, `baccan_core` or `baccan_audio` dependency, so it can move to its own repository
without changes. It is **offline** code (it allocates; never call it from the audio thread) and
**deterministic** (same input and settings, same result, single-threaded).

```cpp
#include "tune/analysis.hpp"

baccan::tune::AnalysisSettings settings;            // defaults are tuned for voice / bass / leads
std::atomic<bool> cancel{false};
baccan::tune::AnalysisHooks hooks;
hooks.cancel = &cancel;                              // set from the UI thread to abort
hooks.on_progress = [](float p) { /* 0..1, from the analysing thread */ };

baccan::tune::AnalysisResult r =
    baccan::tune::analyze(mono, frames, sample_rate, settings, hooks);
// r.frames: one PitchFrame per hop (hz, midi, voiced, voiced_prob, rms_db, top-5 candidates)
// r.notes:  Note { start_s, end_s, pitch_midi, deviation_cents, drift_cents, vibrato_*, is_glide, ... }
```

`analyze_stereo()` and `analyze_interleaved()` downmix ((L + R) / 2, or the mean of any channel count)
and call `analyze()`. When the cancel flag fires, `AnalysisResult::cancelled` is true and `frames` /
`notes` are empty.

| Header | Contents |
|--------|----------|
| `tune/analysis.hpp` | `analyze`, `analyze_stereo`, `analyze_interleaved`, `downmix_to_mono`, `AnalysisSettings`, `AnalysisResult` |
| `tune/pitch_tracker.hpp` | `PitchTracker` (pYIN + Viterbi), `PitchTrackerSettings` |
| `tune/note_segmenter.hpp` | `NoteSegmenter`, `NoteSegmenterSettings` |
| `tune/types.hpp` | `PitchFrame`, `PitchCandidate`, `Note`, `AnalysisHooks` |

### Pitch tracking (`PitchTracker`)

Probabilistic YIN (Mauch and Dixon, 2014):

1. The signal is low-passed and decimated to about 22 kHz (44.1 / 48 kHz by 2, 96 kHz by 4; zero-phase,
   so times stay aligned).
2. Every hop (5 ms), the YIN difference function is computed over one period of the lowest pitch
   (20 ms at 50 Hz, so each frame looks at about 40 ms of signal) through an FFT cross-correlation, then
   normalised (cumulative mean). Its dips are the pitch candidates; the lag is refined by a parabola.
3. 100 YIN thresholds, weighted by a Beta(2, 18) prior (mean 0.1), vote for the first dip below them.
   The result per frame is a list of candidates with probabilities and a *voiced probability* (their sum).
4. A Viterbi search over pitch bins (10 cents apart, 50 Hz–1.6 kHz) plus one unvoiced state picks the
   best path: a triangular transition keeps the pitch continuous (up to 14 000 cents / s, an octave in
   about 85 ms), switching between voiced and unvoiced costs 1 % per frame. Frames below −60 dBFS are
   forced unvoiced.
5. The reported pitch of a voiced frame is the candidate nearest to the chosen bin (so the accuracy is
   not limited by the bin spacing).

| Setting (`PitchTrackerSettings`) | Default | Meaning |
|---------|---------|---------|
| `min_hz`, `max_hz` | 50, 1600 | Search range |
| `hop_seconds` | 0.005 | Frame spacing (rounded to whole samples) |
| `bin_cents` | 10 | HMM pitch resolution |
| `reference_hz` | 440 | A4 for the MIDI numbers |
| `min_level_db` | −60 | Quieter frames (10 ms RMS) are unvoiced |
| `max_glide_cents_per_second` | 14000 | Fastest movement the HMM follows |
| `switch_probability` | 0.01 | Voiced ↔ unvoiced switch per frame |
| `unvoiced_bias` | 1 | > 1: fewer false notes; < 1: more sensitive |
| `threshold_prior_a`, `_b` | 2, 18 | pYIN threshold prior |
| `max_analysis_rate_hz` | 22050 | Rate the search runs at |

### Note segmentation (`NoteSegmenter`)

1. Voiced frames form runs; unvoiced gaps up to 40 ms are bridged when the pitch continues (within
   100 cents).
2. Per run, the pitch contour is median-filtered (5 frames) and averaged over 150 ms, which removes
   vibrato, then cut into constant-level pieces by an optimal piecewise-constant partition (penalised
   least squares). The penalty is chosen so a step of `split_cents` between two notes of at least
   `min_note_seconds` splits; longer notes split at smaller steps.
3. A level dip of at least 9 dB between two peaks inside a run (re-articulating the same pitch) forces a
   boundary.
4. Steep pieces (more than 300 cents / s) are slides: a slide of at least 150 ms and 100 cents becomes one
   note with `is_glide = true`; shorter ones are shared between the neighbouring notes (a portamento does
   not create a third note).
5. Neighbours less than `merge_cents` (45) apart are merged (the hysteresis against `split_cents` = 70).
6. Each note gets: median pitch (`pitch_midi`, a float where 100 cents = 1.0), `deviation_cents`
   (standard deviation around the median), `drift_cents` (net linear trend), vibrato rate and depth
   (found by a Schmitt trigger on the detrended contour; rate 3–10 Hz, at least two regular periods,
   depth ≥ 12 cents), level, confidence, and the frame range. Its start and end grow up to 40 ms into the
   quieter frames next to it (the tracker's window lags the real onset by 10–25 ms).

| Setting (`NoteSegmenterSettings`) | Default |
|---------|---------|
| `min_note_seconds` | 0.06 |
| `max_gap_seconds` | 0.04 |
| `split_cents` / `merge_cents` | 70 / 45 |
| `smooth_seconds` | 0.15 |
| `glide_cents_per_second` / `min_glide_seconds` | 300 / 0.15 |
| `energy_split_db` | 9 |
| `edge_extend_seconds` / `edge_level_db` | 0.04 / 14 |

### Measured accuracy

All numbers are from synthetic signals with an exactly known pitch (tests in `tests/tune/`, label
`tune`; the table below is printed by `baccan_tune_report`, see below). Errors are in cents against the
true pitch, for frames away from the edges.

| Signal (1 s unless noted) | Error against the truth | Voiced frames |
|---------------------------|-------------------------|---------------|
| Pure sines, 55 Hz–1568 Hz, 44.1 / 48 / 96 kHz | max 0.35 cents (rms 0.31 at worst, 1568 Hz) | 100 % |
| Harmonic tones (6 partials), 82–988 Hz, 3 rates | max 0.06 cents up to 440 Hz, 1.5 cents at 988 Hz | 100 % |
| Strong 2nd harmonic (2× and 4× the fundamental), 110–523 Hz | max 0.11 cents, no octave error | 100 % |
| Slide of 400 cents in 1 s | rms 2.8 cents, max 3.6 | 100 % |
| Slide of 1200 cents in 1 s | rms 8.9 cents, max 11 (the analysis window lags a moving pitch) | 100 % |
| Slide of 1200 cents in 0.25 s (4800 cents / s) | rms 26 cents, max 44 | 100 % |
| Vibrato 5.5 Hz ± 50 cents, 110–880 Hz | frame error rms 7–11 cents, max 17; mean bias under 1 cent | 100 % |
| Vibrato note, measured | rate 5.50–5.51 Hz, depth 48.3–48.7 cents (3 % low), median 1–2 cents from the centre | |
| Four notes with silence between, 3 rates | pitch within 0.05 cents, start and end within 7 ms | |
| 20 dB signal-to-noise tone, 220 Hz | max error under 5 cents | over 95 % |
| White noise, digital silence, a tone at −80 dBFS | no pitch, no notes | under 5 % |
| Tones from 16 kHz to 192 kHz sample rate | max error under 3 cents | over 98 % |
| A 3-minute clip with 327 random notes (48 kHz) | all 327 notes found with the right pitch (within 5 cents), 1.3 s on one core (about 140× real time) | |

The tests assert tighter limits than the task needs (1 cent on sines, 3 cents on harmonic tones, 15 cents
on a glide, 25 cents peak on vibrato frames).

### Reproducing the numbers

```bash
cmake --build build/release -j6 --target baccan_tune_tests baccan_tune_report
build/release/tests/baccan_tune_tests          # or: ctest --test-dir build/release -L tune
build/release/tests/baccan_tune_report         # the cents-error table
```

The tests never play audio.

### Known limits

- **Monophonic only.** Chords, two voices or a strongly reverberant tail give wrong or no pitches
  (stage 6).
- **Synthetic signals only.** Everything above was measured on generated tones. Recorded voices with
  breath, jitter, formants and room sound have not been tried, so the defaults (level floor, thresholds,
  smoothing) are not tuned on real material yet. A missing fundamental or a very weak first partial can
  still give octave errors on real instruments.
- **Time resolution of the pitch frames is about 40 ms** (the analysis window), so a fast slide lags
  (44 cents at 4800 cents / s) and vibrato depth is read about 3 % low. The onset / release of a note is
  recovered from the level, which is only as good as the level is clean.
- **Short notes.** Notes under 60 ms are dropped, and because the contour is averaged over 150 ms to hide
  vibrato, a very fast run of notes (under about 100 ms each) can merge. Vibrato wider than about ±70
  cents or slower than 3 Hz may split a note.
- **Slow drift.** A tone that moves more than about 45 cents between its parts is cut into several notes
  (hysteresis); a steady slide of 100 cents or more over 150 ms or more is one glide note.
- **Range.** 50 Hz to 1.6 kHz; sample rates below 1 kHz are rejected.
- **Memory.** The Viterbi search keeps about 600 bytes per frame (about 7 MB per minute of audio at the
  5 ms hop), plus the frames themselves (about 60 bytes each).
- **Used by** the app through `audio::TuneService` (stage 2); the library itself still has no
  dependency on it.
