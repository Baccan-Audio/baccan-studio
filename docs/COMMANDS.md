# Baccan Studio — command reference

<!-- Generated from src/core/command_catalog.cpp. Do not edit by hand: change the catalogue and run
     `BACCAN_UPDATE_DOCS=1 ctest -R "command reference"` (docs/HELP_AND_DOCS.md). -->

Every command you can look for in **Help → Search commands** (`Ctrl+Shift+P`), where it lives, its
shortcut and what it does. Shortcuts marked *(in the panel)* work while that panel has the keyboard
focus (click inside it first). The last column names the MCP tool that does the same for an AI
assistant or `tools/baccan_ctl.py`. The [user guide](USER_GUIDE.md) explains each area in depth.

## Contents

- [File](#file)
- [Edit](#edit)
- [View and layout](#view-and-layout)
- [Help](#help)
- [Transport](#transport)
- [Playing notes](#playing-notes)
- [Timeline](#timeline)
- [Piano Roll](#piano-roll)
- [Pitch Editor](#pitch-editor)
- [Audio Editor](#audio-editor)
- [Video](#video)
- [Teleprompter](#teleprompter)
- [Sounds and plugins](#sounds-and-plugins)
- [Mixing](#mixing)
- [AI assistant and activity](#ai-assistant-and-activity)

## File

| Command | Shortcut | Where | What it does | MCP tool |
|---------|----------|-------|--------------|----------|
| [New](USER_GUIDE.md#2-projects-new-open-save-recover) | `Ctrl+N` | File menu | Starts an empty song; asks first if the current one has unsaved changes. | `project_new` |
| [Demo Songs](USER_GUIDE.md#1-first-start) |  | File menu → Demo Songs | Opens the welcome song or another bundled demo. |  |
| [Open...](USER_GUIDE.md#2-projects-new-open-save-recover) | `Ctrl+O` | File menu | Opens a .baccan project from disk. | `project_open` |
| [Open Recent](USER_GUIDE.md#2-projects-new-open-save-recover) |  | File menu → Open Recent | Reopens one of the projects you opened last; Clear Recent empties the list. | `project_open` |
| [Save](USER_GUIDE.md#2-projects-new-open-save-recover) | `Ctrl+S` | File menu | Saves the project, with its samples, into one .baccan file. | `project_save` |
| [Save As...](USER_GUIDE.md#2-projects-new-open-save-recover) | `Ctrl+Shift+S` | File menu | Saves the project under a new name or in a new place. | `project_save` |
| [Import FL Studio Project (.flp)...](USER_GUIDE.md#7-importing-fl-studio-projects) |  | File menu | Brings the patterns, playlist, mixer and samples of an FL Studio project in as a new song. | `project_import_flp` |
| [Export Audio...](USER_GUIDE.md#6-exporting-audio) | `Ctrl+E` | File menu | Renders the song to WAV, FLAC, Ogg, Opus, MP3 or AAC. | `export_mix` |
| [Export Stems...](USER_GUIDE.md#34-loudness-freeze-render-in-place-and-stems) |  | File menu | Renders every track (or group) to its own audio file. | `export_stems` |
| [Export Video...](USER_GUIDE.md#exporting-a-video-with-the-visualizer) |  | File menu | Renders the song as an MP4 video with the Baccan Visualizer's picture (bars, ring, waveform). | `export_video` |
| [Import MIDI File...](USER_GUIDE.md#31-tracks-and-notes) |  | File menu | Adds the tracks and notes of a .mid file to the song. | `midi_import` |
| [Export MIDI File...](USER_GUIDE.md#31-tracks-and-notes) |  | File menu | Writes the song's MIDI clips to a .mid file. | `midi_export` |
| [Quit](USER_GUIDE.md#2-projects-new-open-save-recover) | `Ctrl+Q` | File menu | Closes Baccan Studio; asks first if there are unsaved changes. |  |

## Edit

| Command | Shortcut | Where | What it does | MCP tool |
|---------|----------|-------|--------------|----------|
| [Undo](USER_GUIDE.md#2-projects-new-open-save-recover) | `Ctrl+Z` | Edit menu, or the arrow in the Transport | Takes back the last change to the project. | `command_undo` |
| [Redo](USER_GUIDE.md#2-projects-new-open-save-recover) | `Ctrl+Y` / `Ctrl+Shift+Z` | Edit menu, or the arrow in the Transport | Does again the change you took back. | `command_redo` |
| [Settings...](USER_GUIDE.md#1-first-start) | `Ctrl+,` | Edit menu | Audio backend and buffer, MIDI inputs, plugin folders, MCP, interface scale and sample libraries. | `settings_set` |

## View and layout

| Command | Shortcut | Where | What it does | MCP tool |
|---------|----------|-------|--------------|----------|
| [Reset layout](USER_GUIDE.md#1-first-start) |  | View menu | Puts every panel back in the default arrangement for the window's size. | `layout_reset` |
| [Save current layout as...](USER_GUIDE.md#1-first-start) |  | View menu → Layouts | Keeps the current arrangement of the panels under a name. | `layout_save` |
| [Manage layouts...](USER_GUIDE.md#1-first-start) |  | View menu → Layouts | Loads, renames, updates or deletes the saved layouts. | `layout_list` |
| [VSync](USER_GUIDE.md#1-first-start) |  | View menu | Synchronises drawing with the display (less tearing, a little more latency on screen). | `settings_set` |
| [Put a panel in its own window](USER_GUIDE.md#1-first-start) |  | View menu → a panel → In its own window, or the pop-out button of the panel | Moves a panel into its own window, which you can place on another monitor. |  |

## Help

| Command | Shortcut | Where | What it does | MCP tool |
|---------|----------|-------|--------------|----------|
| [Search commands...](USER_GUIDE.md#finding-a-command-help-and-search) | `Ctrl+Shift+P` | Help menu | Finds any command by name or by what it does: shows its shortcut and where it is, and runs it. | `help_search_commands` |
| [User Guide](USER_GUIDE.md#finding-a-command-help-and-search) | `F1` | Help menu | Opens this guide (in the browser, or on GitHub when it is not installed). |  |
| [Command Reference](USER_GUIDE.md#finding-a-command-help-and-search) |  | Help menu | Opens the list of every command, its shortcut and where it lives. | `help_search_commands` |
| [Keyboard Shortcuts](USER_GUIDE.md#9-keyboard-shortcuts) |  | Help menu | Lists the keyboard shortcuts, by where they work. | `help_search_commands` |
| [About Baccan Studio](USER_GUIDE.md#finding-a-command-help-and-search) |  | Help menu | Version and licence. |  |

## Transport

| Command | Shortcut | Where | What it does | MCP tool |
|---------|----------|-------|--------------|----------|
| [Play / pause](USER_GUIDE.md#1-first-start) | `Space` | Transport: Play button | Starts or pauses playback (also stops a recording). | `transport_set_state` |
| [Stop](USER_GUIDE.md#1-first-start) |  | Transport: Stop button | Stops and goes back to where playback started. | `transport_set_state` |
| [Record](USER_GUIDE.md#5-recording) |  | Transport: Record button | Records audio and MIDI onto the armed tracks. | `transport_record` |
| [Toggle loop](USER_GUIDE.md#31-tracks-and-notes) | `Ctrl+L` | Transport: Loop button | Turns the loop region on or off. | `transport_set_loop` |
| [Metronome](USER_GUIDE.md#5-recording) |  | Transport: Metronome button | Clicks on every beat, accented on the first beat of the bar. |  |
| [Count-in](USER_GUIDE.md#5-recording) |  | Transport: Count-in button | One bar of clicks before recording starts. |  |
| [Punch in/out](USER_GUIDE.md#5-recording) |  | Transport: record options | Records only inside the loop region. |  |
| [Automation recording (Touch / Write)](USER_GUIDE.md#37-automation) |  | Transport: automation button | Records the moves of knobs and faders while the song plays. | `automation_record_mode` |
| [Tempo and metre](USER_GUIDE.md#36-tempo-and-time-signature) |  | Transport: tempo and metre fields | Drag or double-click the BPM to type it; click the metre to change it. | `tempo_set_point` |
| [Panic (all notes off)](USER_GUIDE.md#playing-and-recording-midi) |  | Inspector: Panic button | Releases every held note and stops previews. | `transport_panic` |
| [Add marker](USER_GUIDE.md#31-tracks-and-notes) | `Ctrl+M` | Timeline: right-click the ruler → Add marker here | Adds a marker at the playhead. | `marker_add` |
| [Previous marker](USER_GUIDE.md#31-tracks-and-notes) | `Ctrl+Left` | Timeline ruler | Moves the playhead to the previous marker. |  |
| [Next marker](USER_GUIDE.md#31-tracks-and-notes) | `Ctrl+Right` | Timeline ruler | Moves the playhead to the next marker. |  |

## Playing notes

| Command | Shortcut | Where | What it does | MCP tool |
|---------|----------|-------|--------------|----------|
| [Play notes (lower row)](USER_GUIDE.md#playing-and-recording-midi) |  | Computer keyboard: Z S X D C V G B H N J M | Plays the selected instrument track like a piano, one octave. |  |
| [Play notes (upper row)](USER_GUIDE.md#playing-and-recording-midi) |  | Computer keyboard: Q 2 W 3 E R 5 T 6 Y 7 U I | Plays one octave higher than the lower row. |  |
| [Octave down / up](USER_GUIDE.md#playing-and-recording-midi) | `[` / `]` | Inspector: octave buttons | Moves the computer-keyboard piano an octave down or up (also - and =). |  |

## Timeline

| Command | Shortcut | Where | What it does | MCP tool |
|---------|----------|-------|--------------|----------|
| [Add a track](USER_GUIDE.md#31-tracks-and-notes) |  | Timeline: + button | Adds an Instrument, Audio, Aux return or Group track, or a new Sampler track. | `track_create` |
| [New MIDI clip](USER_GUIDE.md#31-tracks-and-notes) |  | Timeline: double-click an empty place on an instrument track | Creates a MIDI clip and opens it in the Piano Roll. | `clip_create_midi` |
| [Select all clips](USER_GUIDE.md#editing-clips-and-tracks) | `Ctrl+A` *(in the panel)* | Timeline | Selects every clip of the song. |  |
| [Copy clips](USER_GUIDE.md#editing-clips-and-tracks) | `Ctrl+C` *(in the panel)* | Timeline: right-click a clip → Copy | Copies the selected clips. |  |
| [Cut clips](USER_GUIDE.md#editing-clips-and-tracks) | `Ctrl+X` *(in the panel)* | Timeline: right-click a clip → Cut | Copies the selected clips and removes them. |  |
| [Paste clips](USER_GUIDE.md#editing-clips-and-tracks) | `Ctrl+V` *(in the panel)* | Timeline: right-click → Paste at playhead | Pastes the copied clips at the playhead. | `clip_paste` |
| [Duplicate clips](USER_GUIDE.md#editing-clips-and-tracks) | `Ctrl+D` *(in the panel)* | Timeline: right-click a clip → Duplicate | Puts a copy of the selection right after it. | `clip_duplicate` |
| [Split clips at the playhead](USER_GUIDE.md#editing-clips-and-tracks) | `Ctrl+B` *(in the panel)* | Timeline: right-click a clip → Split at playhead / Split here | Cuts the selected clips in two at the playhead. | `clip_split` |
| [Merge clips](USER_GUIDE.md#editing-clips-and-tracks) | `Ctrl+J` *(in the panel)* | Timeline: right-click a clip → Merge selected clips | Joins the selected clips of a track into one. | `clip_merge` |
| [Merge all clips of a track](USER_GUIDE.md#editing-clips-and-tracks) |  | Timeline: right-click a track header → Merge all clips | Joins every clip of the track that can be joined. | `track_merge_clips` |
| [Delete clips](USER_GUIDE.md#editing-clips-and-tracks) | `Delete` / `Backspace` *(in the panel)* | Timeline: select clips | Deletes the selected clips. | `clips_delete` |
| [Clear the selection](USER_GUIDE.md#editing-clips-and-tracks) | `Escape` *(in the panel)* | Timeline | Deselects every clip. |  |
| [Rename a clip](USER_GUIDE.md#editing-clips-and-tracks) |  | Timeline: right-click a clip | Gives the clip a name. | `clip_rename` |
| [Clip gain and fades](USER_GUIDE.md#editing-clips-and-tracks) |  | Timeline: handles at the top corners of an audio clip, or its menu | Sets the clip's gain, fade-in and fade-out. | `clip_set_audio_params` |
| [Convert to mono](USER_GUIDE.md#editing-clips-and-tracks) |  | Timeline: right-click an audio clip → Convert to mono | Writes a mono copy (both channels, left or right) and uses it. | `audio_clip_edit` |
| [Clip tempo (follow project tempo / natural speed)](USER_GUIDE.md#audio-and-the-tempo) |  | Timeline: right-click an audio clip → Tempo | Whether an audio clip follows the song's tempo, keeping or changing its pitch. | `clip_set_tempo` |
| [Edit audio...](USER_GUIDE.md#310-editing-audio-audio-editor) |  | Timeline: right-click an audio clip → Edit audio... | Opens the clip in the Audio Editor. | `audio_editor_open` |
| [Edit pitch...](USER_GUIDE.md#39-editing-pitch-baccan-tune) |  | Timeline: right-click an audio clip → Edit pitch... | Opens the clip in the Pitch Editor (Baccan Tune). | `tune_open_editor` |
| [Send to Sampler](USER_GUIDE.md#311-baccan-sampler) |  | Timeline: right-click an audio clip → Send to Sampler | Loads the clip into Baccan Sampler. | `sampler_send_clip` |
| [Save as sample](USER_GUIDE.md#6-exporting-audio) |  | Timeline: right-click an audio clip → Save as sample | Saves the clip as an audio file in your sample library. | `clip_save_sample` |
| [Freeze / Unfreeze track](USER_GUIDE.md#34-loudness-freeze-render-in-place-and-stems) |  | Timeline: right-click a track header → Freeze track | Renders the track's instrument and effects to audio to save CPU; Unfreeze undoes it. | `track_freeze` |
| [Render in place](USER_GUIDE.md#34-loudness-freeze-render-in-place-and-stems) |  | Timeline: right-click a track header → Render in place | Turns the track (or a new one) into an audio recording of what it plays. | `track_bounce` |
| [Group into new bus](USER_GUIDE.md#33-mixing) |  | Timeline: right-click a track header → Group into new bus | Sends the selected tracks to a new group track. | `track_group` |
| [Move / duplicate / delete a track](USER_GUIDE.md#editing-clips-and-tracks) |  | Timeline: right-click a track header | Move up, Move down, Duplicate track, Delete Track, and its colour. | `track_move` |
| [Track output](USER_GUIDE.md#33-mixing) |  | Timeline: right-click a track header → Output | Chooses where the track's sound goes: the Master or a group. | `track_set_output` |
| [Set the loop region](USER_GUIDE.md#31-tracks-and-notes) |  | Timeline: right-click the ruler or a clip | Loop this bar, the selected clips, a marker to the next, or the whole song. | `transport_set_loop` |
| [Tempo change / time signature](USER_GUIDE.md#36-tempo-and-time-signature) |  | Timeline: right-click the tempo lane → Set tempo here | Adds a tempo change or a time-signature change in the song. | `tempo_set_point` |
| [Automation lane](USER_GUIDE.md#37-automation) |  | Timeline: the lanes under a track | Draws how a parameter changes over time; right-click a lane to delete it. | `automation_set_lane` |
| [Record arm a track](USER_GUIDE.md#5-recording) |  | Timeline: R button of a track header | Chooses which tracks record. | `track_arm` |

## Piano Roll

| Command | Shortcut | Where | What it does | MCP tool |
|---------|----------|-------|--------------|----------|
| [Select all notes](USER_GUIDE.md#31-tracks-and-notes) | `Ctrl+A` *(in the panel)* | Piano Roll | Selects every note of the clip. |  |
| [Copy notes](USER_GUIDE.md#31-tracks-and-notes) | `Ctrl+C` *(in the panel)* | Piano Roll | Copies the selected notes. |  |
| [Cut notes](USER_GUIDE.md#31-tracks-and-notes) | `Ctrl+X` *(in the panel)* | Piano Roll | Copies the selected notes and deletes them. |  |
| [Paste notes](USER_GUIDE.md#31-tracks-and-notes) | `Ctrl+V` *(in the panel)* | Piano Roll | Pastes at the playhead when it is inside the clip. | `midi_add_notes` |
| [Duplicate notes](USER_GUIDE.md#31-tracks-and-notes) | `Ctrl+D` *(in the panel)* | Piano Roll | Puts a copy of the selected notes right after them. |  |
| [Quantize](USER_GUIDE.md#editing-clips-and-tracks) | `Ctrl+U` *(in the panel)* | Piano Roll: Quantize button | Moves the selected notes (or all) to the snap grid; Shift+click moves them half way. | `midi_quantize` |
| [Glide mode](USER_GUIDE.md#editing-clips-and-tracks) | `Ctrl+G` *(in the panel)* | Piano Roll: Glide button | Drag a note's start or end to make its pitch slide. | `midi_set_glide` |
| [Delete notes](USER_GUIDE.md#31-tracks-and-notes) | `Delete` / `Backspace` *(in the panel)* | Piano Roll | Deletes the selected notes. | `midi_delete_notes` |
| [Transpose notes](USER_GUIDE.md#31-tracks-and-notes) | `Up` / `Down (Shift: octave)` *(in the panel)* | Piano Roll | Moves the selected notes a semitone (an octave with Shift). | `midi_update_notes` |
| [Move notes in time](USER_GUIDE.md#31-tracks-and-notes) | `Left` / `Right` *(in the panel)* | Piano Roll | Moves the selected notes one grid step. | `midi_update_notes` |
| [Clear the selection](USER_GUIDE.md#31-tracks-and-notes) | `Escape` *(in the panel)* | Piano Roll | Deselects every note. |  |
| [Play the clip alone (Song / Clip)](USER_GUIDE.md#31-tracks-and-notes) |  | Piano Roll: Song / Clip switch | Repeats only this clip while you edit it. | `transport_set_play_scope` |

## Pitch Editor

| Command | Shortcut | Where | What it does | MCP tool |
|---------|----------|-------|--------------|----------|
| [Pitch tool](USER_GUIDE.md#39-editing-pitch-baccan-tune) | `Ctrl+1` *(in the panel)* | Pitch Editor: tool buttons | Drag notes up and down. | `tune_set_note` |
| [Time tool](USER_GUIDE.md#39-editing-pitch-baccan-tune) | `Ctrl+2` *(in the panel)* | Pitch Editor: tool buttons | Drag notes in time and stretch them. | `tune_set_note` |
| [Split tool](USER_GUIDE.md#39-editing-pitch-baccan-tune) | `Ctrl+3` *(in the panel)* | Pitch Editor: tool buttons | Click a note to split it. | `tune_split_note` |
| [Boundary tool](USER_GUIDE.md#39-editing-pitch-baccan-tune) | `Ctrl+4` *(in the panel)* | Pitch Editor: tool buttons | Drag where a note starts or ends without moving audio. | `tune_set_boundary` |
| [Add note tool](USER_GUIDE.md#39-editing-pitch-baccan-tune) | `Ctrl+5` *(in the panel)* | Pitch Editor: tool buttons | Drag over audio that has no note to add one. | `tune_add_note` |
| [Note detection](USER_GUIDE.md#39-editing-pitch-baccan-tune) |  | Pitch Editor: Detection button | How eagerly notes are found: Strict, Normal or Sensitive, or advanced settings, per clip. | `tune_analyze` |
| [Edit unpitched audio](USER_GUIDE.md#39-editing-pitch-baccan-tune) |  | Pitch Editor: hatched blocks | Move, split or change the level of audio that has no note (spoken words, consonants, breaths). | `tune_edit_unpitched` |
| [Convert to note](USER_GUIDE.md#39-editing-pitch-baccan-tune) |  | Pitch Editor: right-click → Convert to note | Turns the selected unpitched block into a note, when it has a reliable pitch. | `tune_edit_unpitched` |
| [Zoom to fit](USER_GUIDE.md#39-editing-pitch-baccan-tune) | `Ctrl+0` *(in the panel)* | Pitch Editor: right-click | Shows the whole clip. |  |
| [Hear the selection](USER_GUIDE.md#39-editing-pitch-baccan-tune) | `Enter` *(in the panel)* | Pitch Editor: right-click → Hear | Plays the selected notes alone; Shift+Enter plays them in the mix. |  |
| [Select all notes](USER_GUIDE.md#39-editing-pitch-baccan-tune) | `Ctrl+A` *(in the panel)* | Pitch Editor: right-click → Select all | Selects every note of the clip. |  |
| [Correct to scale](USER_GUIDE.md#39-editing-pitch-baccan-tune) | `Ctrl+U` *(in the panel)* | Pitch Editor: right-click → Correct to scale (100 %) | Moves the selected notes onto the scale. | `tune_correct` |
| [Split at playhead](USER_GUIDE.md#39-editing-pitch-baccan-tune) | `Ctrl+B` *(in the panel)* | Pitch Editor: right-click → Split at playhead | Splits the note under the playhead. | `tune_split_note` |
| [Merge selected notes](USER_GUIDE.md#39-editing-pitch-baccan-tune) | `Ctrl+J` *(in the panel)* | Pitch Editor: right-click → Merge selected notes | Joins the selected notes into one. | `tune_merge_notes` |
| [Reset selected notes](USER_GUIDE.md#39-editing-pitch-baccan-tune) | `Delete` / `Backspace` *(in the panel)* | Pitch Editor: right-click → Reset selected notes | Takes the selected notes back to how they were sung. | `tune_reset` |
| [Move notes up / down](USER_GUIDE.md#39-editing-pitch-baccan-tune) | `Up` / `Down (Shift: fine)` *(in the panel)* | Pitch Editor | Transposes the selected notes. | `tune_set_note` |
| [Move notes in time](USER_GUIDE.md#39-editing-pitch-baccan-tune) | `Alt+Left` / `Alt+Right` *(in the panel)* | Pitch Editor | Moves the selected notes by 10 ms. | `tune_set_note` |
| [Select the previous / next note](USER_GUIDE.md#39-editing-pitch-baccan-tune) | `Left` / `Right` *(in the panel)* | Pitch Editor | Walks the selection along the melody. |  |
| [Harmony voices](USER_GUIDE.md#harmony-voices) |  | Pitch Editor: Harmony button | Creates backing voices from the lead, following the key. | `tune_create_harmony` |
| [Send notes to vocoder](USER_GUIDE.md#sending-the-notes-to-a-vocoder) |  | Pitch Editor: Vocoder button | A Baccan Vocoder sings the corrected notes with this voice. | `tune_send_to_vocoder` |

## Audio Editor

| Command | Shortcut | Where | What it does | MCP tool |
|---------|----------|-------|--------------|----------|
| [Play / stop the clip](USER_GUIDE.md#310-editing-audio-audio-editor) | `Enter` *(in the panel)* | Audio Editor | Plays the clip (or the selection) on its own. | `audio_preview` |
| [Loop the preview](USER_GUIDE.md#310-editing-audio-audio-editor) | `Ctrl+L` *(in the panel)* | Audio Editor | Repeats the preview. |  |
| [Select all](USER_GUIDE.md#look-and-select) | `Ctrl+A` *(in the panel)* | Audio Editor: right-click → Select all | Selects the whole clip. |  |
| [Zoom out (whole clip)](USER_GUIDE.md#look-and-select) | `Ctrl+0` *(in the panel)* | Audio Editor: View menu | Shows the whole clip. |  |
| [Zoom to selection](USER_GUIDE.md#look-and-select) | `Ctrl+E` *(in the panel)* | Audio Editor: View menu | Fills the view with the selection. |  |
| [Trim to selection](USER_GUIDE.md#310-editing-audio-audio-editor) | `Ctrl+T` *(in the panel)* | Audio Editor: toolbar | Keeps only the selection. | `audio_clip_edit` |
| [Split](USER_GUIDE.md#310-editing-audio-audio-editor) | `Ctrl+B` *(in the panel)* | Audio Editor: toolbar | Splits the clip at the cursor. | `audio_clip_edit` |
| [Cut / copy / paste audio](USER_GUIDE.md#310-editing-audio-audio-editor) | `Ctrl+X` / `Ctrl+C` / `Ctrl+V` *(in the panel)* | Audio Editor: toolbar | Edits the selection like text. | `audio_clip_edit` |
| [Delete the selection](USER_GUIDE.md#310-editing-audio-audio-editor) | `Delete` / `Backspace` *(in the panel)* | Audio Editor | Removes the selected audio. | `audio_clip_edit` |
| [Level: gain, normalise, fades, reverse](USER_GUIDE.md#310-editing-audio-audio-editor) |  | Audio Editor: Level menu | Changes the level of the selection. | `audio_clip_edit` |
| [Move the cursor](USER_GUIDE.md#look-and-select) | `Left` / `Right` / `Home` / `End (Shift: extend)` *(in the panel)* | Audio Editor | Moves the cursor; with Shift it grows the selection. |  |

## Video

| Command | Shortcut | Where | What it does | MCP tool |
|---------|----------|-------|--------------|----------|
| [Open video...](USER_GUIDE.md#313-scoring-to-picture-video) |  | Video panel: Open video... or the folder button | Plays a video file in sync with the Timeline, to write music against picture. | `video_set` |
| [Video start on the Timeline](USER_GUIDE.md#313-scoring-to-picture-video) |  | Video panel: Timeline start / At playhead | Sets the beat where the video's first frame plays. | `video_set` |
| [Start in file](USER_GUIDE.md#313-scoring-to-picture-video) |  | Video panel: Start in file / Use current frame | Skips the head of the video file. | `video_set` |
| [Video opacity](USER_GUIDE.md#313-scoring-to-picture-video) |  | Video panel: Opacity | Dims the picture (0 hides it). | `video_set` |
| [Import sound from the video](USER_GUIDE.md#313-scoring-to-picture-video) |  | Video panel: Import sound | Puts the video's sound on a new audio track, lined up with the picture. | `video_import_sound` |
| [Remove the video](USER_GUIDE.md#313-scoring-to-picture-video) |  | Video panel: x button in the toolbar | Removes the video from the project. | `video_clear` |

## Teleprompter

| Command | Shortcut | Where | What it does | MCP tool |
|---------|----------|-------|--------------|----------|
| [Paste the song's lyrics](USER_GUIDE.md#singing-with-the-lyrics-teleprompter) |  | Teleprompter panel: Edit → Place on the Timeline | Turns the pasted text into lines on the Timeline, one after the other from the playhead. | `lyrics_set_text` |
| [Edit the lyrics](USER_GUIDE.md#singing-with-the-lyrics-teleprompter) |  | Teleprompter panel: Edit → Apply changes | Fixes words or adds and removes lines; the lines you keep stay where they are. | `lyrics_set_text` |
| [Read the lyrics while singing](USER_GUIDE.md#singing-with-the-lyrics-teleprompter) |  | Teleprompter panel: Prompt | Shows the line being sung in big type, with the next one under it and a count-in before each line. |  |
| [Teleprompter text size](USER_GUIDE.md#singing-with-the-lyrics-teleprompter) |  | Teleprompter panel: zoom buttons, or Ctrl+wheel | Makes the lyrics bigger or smaller. |  |
| [Tap sync](USER_GUIDE.md#singing-with-the-lyrics-teleprompter) | `Enter` / `Backspace` / `Esc` *(in the panel)* | Teleprompter panel: timer button, then Enter as each line begins | Play the song and press Enter as each line begins: the line starts there and the one before ends. Backspace ends a line without starting the next (a break); Esc stops. | `lyrics_line_update` |
| [Move or resize a lyrics line](USER_GUIDE.md#singing-with-the-lyrics-teleprompter) |  | Timeline: Lyrics lane (drag a line or its edges) | Moves a line, or changes where it starts or ends, like a subtitle in a video editor. | `lyrics_line_update` |
| [Add a lyrics line](USER_GUIDE.md#singing-with-the-lyrics-teleprompter) |  | Timeline: double-click the Lyrics lane | Adds one line at that point. | `lyrics_line_add` |
| [Edit, place or delete a lyrics line](USER_GUIDE.md#singing-with-the-lyrics-teleprompter) |  | Timeline: double-click or right-click a line in the Lyrics lane | Retype the line, start or end it at the playhead, or delete it. | `lyrics_line_update` |
| [Remove the lyrics](USER_GUIDE.md#singing-with-the-lyrics-teleprompter) |  | Teleprompter panel: Edit → Remove all | Removes every line from the song. | `lyrics_clear` |

## Sounds and plugins

| Command | Shortcut | Where | What it does | MCP tool |
|---------|----------|-------|--------------|----------|
| [Find a sound, plugin or preset](USER_GUIDE.md#32-sounds-and-presets) |  | Browser: search field and filter chips | Search samples, plugins, presets, your presets and installed instruments. | `preset_library` |
| [Load an instrument](USER_GUIDE.md#32-sounds-and-presets) |  | Inspector: instrument slot, or drag from the Browser | Puts a synth, sampler or plugin on the selected track. | `plugin_load` |
| [Add an effect](USER_GUIDE.md#32-sounds-and-presets) |  | Inspector: effect slots, or drag from the Browser | Adds an effect (EQ, compressor, reverb...) to the selected track. | `plugin_load` |
| [Presets: load, save, A/B, randomise](USER_GUIDE.md#preset-library-and-installed-instruments) |  | Inspector or plugin window: preset bar and More menu | Browse factory presets, save your own, compare A/B and randomise. | `plugin_load_preset` |
| [Scan for plugins](USER_GUIDE.md#4-plugins-clap-vst3-windows-plugins) |  | Edit → Settings → Plugins → Rescan | Looks for new CLAP and VST3 plugins. | `plugin_scan` |
| [Windows plugins](USER_GUIDE.md#windows-plugins-refx-nexus-kontakt-) |  | Edit → Settings → Plugins → Windows plugins | Adds Windows VST3 plugins through yabridge. |  |
| [Drum pads: load your samples](USER_GUIDE.md#drum-pads-your-own-samples) |  | Inspector of a drum track: right-click a pad | Puts your own sample on a drum pad. | `drums_set_pad_sample` |
| [Baccan Sampler](USER_GUIDE.md#311-baccan-sampler) |  | Timeline: + → New sampler track | Slices, maps and plays samples. | `sampler_load` |
| [Baciccia (instrument player)](USER_GUIDE.md#312-baciccia-the-instrument-player) |  | Inspector: instrument slot → Baciccia | Plays sample libraries (SFZ) and sound packs. | `player_load` |
| [MIDI learn](USER_GUIDE.md#38-midi-controllers-and-midi-learn) |  | Right-click a knob or fader → MIDI learn | Links a control to a knob of your MIDI controller. | `midi_learn_start` |
| [Reset / type a value](USER_GUIDE.md#editing-clips-and-tracks) |  | Right-click a knob, fader or field | Reset to default, or type a value such as 1.2k or -6 dB. | `plugin_set_param` |

## Mixing

| Command | Shortcut | Where | What it does | MCP tool |
|---------|----------|-------|--------------|----------|
| [Mixer](USER_GUIDE.md#33-mixing) |  | Mixer panel | Volume, pan, mute, solo, sends and meters of every track. | `mixer_set_strip` |
| [Sends](USER_GUIDE.md#33-mixing) |  | Mixer: send knobs of a strip | Sends part of a track to an Aux return (reverb, delay). | `send_set_routing` |
| [Sidechain](USER_GUIDE.md#33-mixing) |  | Inspector: an effect's sidechain input | Lets an effect (a compressor) listen to another track. | `plugin_set_sidechain` |
| [Loudness meter](USER_GUIDE.md#34-loudness-freeze-render-in-place-and-stems) |  | Loudness panel | Integrated, short-term and momentary loudness (LUFS) and true peak. | `loudness_reset` |
| [Analyzers: Spectrum, Scope, Vectorscope, Meter](USER_GUIDE.md#35-analyzers-spectrum-scope-vectorscope-and-meter) |  | Inspector: add as an effect | Shows the sound of a track or the master. | `analyzer_read` |
| [Baccan Visualizer](USER_GUIDE.md#exporting-a-video-with-the-visualizer) |  | Inspector: add as an effect | The classic music visualizer (bars, mirror, radial ring, waveform) with a live preview; File > Export Video renders it to an MP4. | `plugin_load` |

## AI assistant and activity

| Command | Shortcut | Where | What it does | MCP tool |
|---------|----------|-------|--------------|----------|
| [Control Baccan with an AI assistant](USER_GUIDE.md#8-controlling-baccan-with-an-ai-assistant-mcp-and-the-cli) |  | Edit → Settings → MCP | Lets an AI assistant or tools/baccan_ctl.py do everything you can. |  |
| [Background work](USER_GUIDE.md#what-baccan-is-doing-the-activity-indicator) |  | Menu bar: activity indicator | Shows (and cancels) what Baccan is doing in the background. | `activity_cancel` |
