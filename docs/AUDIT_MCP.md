# MCP and command line coverage audit

The question (AGENTS.md invariant 8): can an AI client do through the MCP server, and through
`tools/baccan_ctl.py`, **whatever a person can do in the application**, and is it told the truth
about what happened? Audited on 30 November 2026 by a separate agent, in two rounds, against a
silent offscreen instance, `--mcp-stdio` and `--headless` sessions. The sampler, the preset player,
the drum machine, the Audio Editor, Baccan Tune and every first-party plugin were included.
Third-party plugin windows were left out on purpose.

Repeat this audit from time to time, above all after a change that adds a user action.

## Round 1

The server covered most editing, with gaps and silent behaviour.

| Kind | Found | Now |
|------|-------|-----|
| Missing actions | Editing the notes of a clip, moving and resizing clips, opening and starting projects, mix export, offline measurements, waveforms, switch choices, undo history, several editor actions | Added |
| Refusals without a reason | About 28 tools | Every refusal has an `error`; a test calls every tool with nonsense |
| Silent behaviour | Unknown arguments and settings answered `ok`, unknown names in a batch were skipped, clamped values not reported | Refused, or listed in `clamped` |
| Command line | Many tools had no way in; without an application it silently worked on a throw-away session | `tools`, `do`, `call`, `read`, `resources`, `batch`; it stops unless `--headless` |

## Round 2

Against the fixed build. All findings and what became of them:

| # | Finding | Now |
|---|---------|-----|
| 1 | `audio_waveform` counted a trimmed clip from the file's first sample, the Audio Editor from the first one played | One origin for clips (zones count the file) |
| 2 | CLI `audio edit` crashed after applying a whole-clip edit | Fixed, covered by the song test |
| 3 | `value_text` ignored units ("-6 dB" set a frequency to its minimum) and clamped silently | A foreign unit is refused, a clamp is listed |
| 4 | `midi_update_notes` dropped a change given beside `notes` | The combination is refused |
| 5 | Setters answering `ok` without doing it (`midi_quantize`, `clip_set_muted`, `sampler_move_slice`, `marker_update`) | Refused with the reason, clamps listed |
| 5 | `track_arm` on an instrument track "records nothing" | **Not a defect:** an armed instrument track records the notes played |
| 6 | `clip_duplicate` / `clip_paste` reported clips on a frozen track that were never made; device automation was accepted there | Fixed in the `CommandBus`; the automation is refused |
| 7 | `settings_set` accepted wrong types and wrapped negative numbers | Types checked; limited values listed in `clamped`; unknown choices refused |
| 8 | `clips_delete` offered arguments it rejected | It takes `track_id` + `clip_id` too |
| 9 | One undo step could reach across a save | Saving ends the step |
| 10 | Four refusals with a vague reason | Each names the cause |
| 11 | CLI `set-param` / `set-batch` took numbers only; `sampler add` exited 0 with a file unread | Text values; exit 1, `unread_files` in the reply |
| 12 | `player_cancel` reported as an error; no project file or unsaved flag; any export sample rate; no note names in `midi_add_notes`; untyped arguments | Fixed |

Actions that still had no tool in round 2:

| Action | Tool |
|--------|------|
| Extensions menu | `extension_action_run`, `baccan://extensions` (refused over HTTP) |
| Crash recovery | `autosave_recover`, `autosave_discard`, `baccan://autosaves` |
| Scan for plugins | `plugin_scan` (needs the window) |
| Panic | `transport_panic` |
| Preview a file or a clip (browser, pitch editor "Hear") | `audio_preview` |
| Live Meter readings | `analyzer_read` |
| Snap to zero crossings | `snap_to_zero` on `sampler_set_zone` and `audio_clip_edit` |
| One controller point | `midi_edit_controller_point` |
| Named layouts (View → Layouts, 2026-12-02) | `layout_list`, `layout_save`, `layout_load`, `layout_rename`, `layout_delete`, `layout_reset`, `baccan://layouts`; the window: `baccan://window` (read only) |

## How it is held

- `tests/ai/test_mcp_audit.cpp`: refusals with reasons, schemas, and one case for each finding.
- `tools/test_mcp_song.py` (ctest `mcp_song`): a song from nothing with the 14 first-party plugins,
  then the command line alone.

## Limits that remain

- **Pictures:** the traces of Scope, Spectrum and Vectorscope have no tool. `audio_analyze` gives
  the spectrum, levels and stereo correlation offline.
- **Hearing:** a client cannot listen. `audio_preview` and `transport_audition` play for the person.
- `audio_analyze`, `export_mix` and `export_stems` answer when the render is done (about 6 s for a
  65 s song). With third-party plugins in the project the render holds the interface thread
  ([ACTIVITY.md](ACTIVITY.md)).
- `plugin_scan` and extension actions need the application window; so do saving, loading and
  resetting a layout (a headless session lists, renames and deletes layout files).
- The main window's size is read (`baccan://window`), not set: resizing it is the window manager's
  job, and `settings_set` refuses `window`.
- Third-party plugin editors are opened (`plugin_open_editor`) but not driven; their parameters are. Loading a
  file inside such a plugin needs a person once; the instrument catalogue then captures it (D-028).
- `resources/list` also lists addresses with an id; tools declare no `outputSchema` or annotations.
- The new tools of round 2 were checked by tests and a silent instance, not by a third audit, and
  nothing here was judged by ear.
