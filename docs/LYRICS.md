# Lyrics and the Teleprompter (0.2)

Baccan keeps the words of a song in the project and shows them while you sing or record, like a
teleprompter. The user side is in the [user guide](USER_GUIDE.md#singing-with-the-lyrics-teleprompter);
this page is for developers and AI clients.

## Model

`ProjectModel::lyrics` is a list of `LyricLineModel` (`line_id`, `start_beat`, `length_beats`,
`text`) sorted by `start_beat`. A line is on screen while the playhead is in
`[start_beat, start_beat + length_beats)`. Lines may leave gaps (instrumental parts); if two overlap,
the one that started later is shown. Positions are beats, so lines follow tempo changes like clips.

It is a built-in feature and not a plugin, like the [Video panel](VIDEO.md): a CLAP plugin cannot see
the Timeline or draw in the host's interface, and the lyrics belong to the song, not to a track.

The pure helpers are in `src/core/lyrics.hpp`:

- `split_lyrics_text` turns pasted text into lines (trimmed, blank lines dropped, CRLF handled).
- `lyric_line_at` / `next_lyric_line` find the line on screen and the next one.
- `retext_lyrics` applies an edited text without moving what stays. Lines with unchanged text are
  matched with a longest common subsequence. Between two such lines, if the number of lines is
  unchanged, each new line takes the timing of the old line in its place; otherwise a line takes the
  timing of the old line it shares the most words with, in order. Lines with no partner are new
  (placed right after the line before them, `line_beats` long) or removed.
- `sanitize_lyrics` sorts and tames values from files and from outside (start ≥ 0, length ≥ 1/16).

## Edits (CommandBus, all undoable)

| Call | What it does |
|------|--------------|
| `set_lyrics_text(text, start_beat, line_beats)` | Paste / edit the whole text (above). Empty text removes every line |
| `add_lyric_line(start, length, text)` | One line; returns its id (0 for empty text) |
| `update_lyric_line(id, start, length, text, coalesce)` | Move / resize / retype (empty text keeps it); drags coalesce into one step |
| `tap_lyric_line(id, beat, end_line_id)` | Tap sync: the line starts at `beat`, and `end_line_id` (the line tapped before) ends there |
| `delete_lyric_line(id)`, `clear_lyrics()` | |

## User interface

- **Teleprompter panel** (`src/ui/panels/lyrics_view.cpp`, id `lyrics`, hidden until opened): *Prompt*
  (current line large, progress bar, previous and next line, count-in of the last four beats before a
  line, text size 18–120 px) and *Edit* (text box, *Place on the Timeline* / *Apply changes*, bars per
  new line, *Remove all*, list of lines). Tap sync works in both: `Enter` tap, `Backspace` end the
  running line, `Esc` stop. These keys act only while the panel has focus.
- **Lyrics lane** (`src/ui/panels/timeline_lyrics.cpp`): a strip under the Timeline's bar numbers,
  shown only when the song has lyrics. Drag (move), edges (start / end), double-click (retype, or add
  on an empty spot), right-click (edit, start or end at the playhead, delete, open the panel).

## File format

`lyrics` in the project JSON, written only when there are lines:
`[{"id": 1, "start_beat": 0.0, "length_beats": 4.0, "text": "..."}]`. Lines without text are
dropped on load, numbers are tamed, missing or repeated ids are renumbered. Older versions ignore
the key (and drop it when they save).

## MCP and CLI

`lyrics_set_text`, `lyrics_line_add`, `lyrics_line_update`, `lyrics_line_delete`, `lyrics_clear`;
the lines are listed under `lyrics` in `baccan://project/summary`. CLI:
`baccan_ctl.py lyrics show | set --file song.txt [--start-beat B] [--line-beats N] | add BEAT TEXT |
move ID BEAT | length ID BEATS | text ID TEXT | rm ID | clear`.

## Not done yet

- Per-word timing (karaoke-style highlighting inside a line).
- Showing the lyrics in exported videos.
