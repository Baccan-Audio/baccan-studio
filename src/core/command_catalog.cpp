// The built-in command catalogue (command_catalog.hpp). One entry per action a person may look for.
//
// Adding a user action? Add its entry here in the same change: the menus, the global shortcuts, the
// Help search, the `help_search_commands` MCP tool and docs/COMMANDS.md all read it. The tests check
// that ids and global shortcuts are unique, that every guide anchor exists in docs/USER_GUIDE.md,
// that every MCP tool named here exists, and that docs/COMMANDS.md is current
// (docs/HELP_AND_DOCS.md).
#include "core/command_catalog.hpp"

namespace baccan::core {

namespace {

constexpr ShortcutScope kNone = ShortcutScope::None;
constexpr ShortcutScope kGlobal = ShortcutScope::Global;
constexpr ShortcutScope kPanel = ShortcutScope::Panel;

// Guide anchors (docs/USER_GUIDE.md headings).
constexpr const char* kGuideStart = "1-first-start";
constexpr const char* kGuideProjects = "2-projects-new-open-save-recover";
constexpr const char* kGuideActivity = "what-baccan-is-doing-the-activity-indicator";
constexpr const char* kGuideTracks = "31-tracks-and-notes";
constexpr const char* kGuideSounds = "32-sounds-and-presets";
constexpr const char* kGuideMixing = "33-mixing";
constexpr const char* kGuideFreeze = "34-loudness-freeze-render-in-place-and-stems";
constexpr const char* kGuideAnalyzers = "35-analyzers-spectrum-scope-vectorscope-and-meter";
constexpr const char* kGuideTempo = "36-tempo-and-time-signature";
constexpr const char* kGuideAutomation = "37-automation";
constexpr const char* kGuideMidiLearn = "38-midi-controllers-and-midi-learn";
constexpr const char* kGuideTune = "39-editing-pitch-baccan-tune";
constexpr const char* kGuideAudioEditor = "310-editing-audio-audio-editor";
constexpr const char* kGuideSampler = "311-baccan-sampler";
constexpr const char* kGuidePlayer = "312-baciccia-the-instrument-player";
constexpr const char* kGuideVideo = "313-scoring-to-picture-video";
constexpr const char* kGuideLyrics = "singing-with-the-lyrics-teleprompter";
constexpr const char* kGuideClips = "editing-clips-and-tracks";
constexpr const char* kGuidePlayMidi = "playing-and-recording-midi";
constexpr const char* kGuidePlugins = "4-plugins-clap-vst3-windows-plugins";
constexpr const char* kGuidePresets = "preset-library-and-installed-instruments";
constexpr const char* kGuideRecording = "5-recording";
constexpr const char* kGuideExport = "6-exporting-audio";
constexpr const char* kGuideVideoExport = "exporting-a-video-with-the-visualizer";
constexpr const char* kGuideFlp = "7-importing-fl-studio-projects";
constexpr const char* kGuideMcp = "8-controlling-baccan-with-an-ai-assistant-mcp-and-the-cli";
constexpr const char* kGuideShortcuts = "9-keyboard-shortcuts";
constexpr const char* kGuideHelp = "finding-a-command-help-and-search";

struct Builder {
    std::vector<CommandInfo> list;
    std::string category;

    void add(const char* id, const char* title, const char* where, const char* shortcut, ShortcutScope scope,
             const char* panel, const char* description, const char* keywords, const char* guide,
             const char* mcp_tool) {
        CommandInfo c;
        c.id = id;
        c.title = title;
        c.category = category;
        c.where = where;
        c.shortcut = shortcut;
        c.scope = scope;
        c.panel = panel;
        c.description = description;
        c.keywords = keywords;
        c.guide = guide;
        c.mcp_tool = mcp_tool;
        list.push_back(std::move(c));
    }
};

std::vector<CommandInfo> make_catalog() {
    Builder b;

    b.category = "File";
    b.add("file.new", "New", "File menu", "Ctrl+N", kGlobal, "",
          "Starts an empty song; asks first if the current one has unsaved changes.",
          "new project empty song start blank", kGuideProjects, "project_new");
    b.add("file.demo_songs", "Demo Songs", "File menu → Demo Songs", "", kNone, "",
          "Opens the welcome song or another bundled demo.", "demo example welcome scrapyard orbit tutorial",
          kGuideStart, "");
    b.add("file.open", "Open...", "File menu", "Ctrl+O", kGlobal, "", "Opens a .baccan project from disk.",
          "open load project file", kGuideProjects, "project_open");
    b.add("file.open_recent", "Open Recent", "File menu → Open Recent", "", kNone, "",
          "Reopens one of the projects you opened last; Clear Recent empties the list.",
          "recent history last projects", kGuideProjects, "project_open");
    b.add("file.save", "Save", "File menu", "Ctrl+S", kGlobal, "",
          "Saves the project, with its samples, into one .baccan file.", "save store write disk", kGuideProjects,
          "project_save");
    b.add("file.save_as", "Save As...", "File menu", "Ctrl+Shift+S", kGlobal, "",
          "Saves the project under a new name or in a new place.", "save copy rename", kGuideProjects,
          "project_save");
    b.add("file.import_flp", "Import FL Studio Project (.flp)...", "File menu", "", kNone, "",
          "Brings the patterns, playlist, mixer and samples of an FL Studio project in as a new song.",
          "fl studio flp import convert fruity", kGuideFlp, "project_import_flp");
    b.add("file.export_audio", "Export Audio...", "File menu", "Ctrl+E", kGlobal, "",
          "Renders the song to WAV, FLAC, Ogg, Opus, MP3 or AAC.",
          "export render bounce mixdown wav mp3 flac ogg opus aac", kGuideExport, "export_mix");
    b.add("file.export_stems", "Export Stems...", "File menu", "", kNone, "",
          "Renders every track (or group) to its own audio file.", "stems tracks separate export multitrack",
          kGuideFreeze, "export_stems");
    b.add("file.export_video", "Export Video...", "File menu", "", kNone, "",
          "Renders the song as an MP4 video with the Baccan Visualizer's picture (bars, ring, waveform).",
          "video mp4 visualizer youtube render music video spectrum animation", kGuideVideoExport, "export_video");
    b.add("file.import_midi", "Import MIDI File...", "File menu", "", kNone, "",
          "Adds the tracks and notes of a .mid file to the song.", "midi import mid smf", kGuideTracks,
          "midi_import");
    b.add("file.export_midi", "Export MIDI File...", "File menu", "", kNone, "",
          "Writes the song's MIDI clips to a .mid file.", "midi export mid smf", kGuideTracks, "midi_export");
    b.add("file.quit", "Quit", "File menu", "Ctrl+Q", kGlobal, "",
          "Closes Baccan Studio; asks first if there are unsaved changes.", "exit close quit", kGuideProjects, "");

    b.category = "Edit";
    b.add("edit.undo", "Undo", "Edit menu, or the arrow in the Transport", "Ctrl+Z", kGlobal, "",
          "Takes back the last change to the project.", "undo back revert", kGuideProjects, "command_undo");
    b.add("edit.redo", "Redo", "Edit menu, or the arrow in the Transport", "Ctrl+Y / Ctrl+Shift+Z", kGlobal, "",
          "Does again the change you took back.", "redo again", kGuideProjects, "command_redo");
    b.add("edit.settings", "Settings...", "Edit menu", "Ctrl+,", kGlobal, "",
          "Audio backend and buffer, MIDI inputs, plugin folders, MCP, interface scale and sample libraries.",
          "settings preferences options audio device buffer latency midi plugins interface theme scale",
          kGuideStart, "settings_set");

    b.category = "View and layout";
    b.add("view.reset_layout", "Reset layout", "View menu", "", kNone, "",
          "Puts every panel back in the default arrangement for the window's size.",
          "reset layout default panels arrangement restore", kGuideStart, "layout_reset");
    b.add("view.save_layout", "Save current layout as...", "View menu → Layouts", "", kNone, "",
          "Keeps the current arrangement of the panels under a name.", "layout save workspace arrangement",
          kGuideStart, "layout_save");
    b.add("view.manage_layouts", "Manage layouts...", "View menu → Layouts", "", kNone, "",
          "Loads, renames, updates or deletes the saved layouts.", "layout manage rename delete workspace",
          kGuideStart, "layout_list");
    b.add("view.vsync", "VSync", "View menu", "", kNone, "",
          "Synchronises drawing with the display (less tearing, a little more latency on screen).",
          "vsync tearing refresh frame rate", kGuideStart, "settings_set");
    b.add("view.detach_panel", "Put a panel in its own window", "View menu → a panel → In its own window, or the pop-out button of the panel",
          "", kNone, "", "Moves a panel into its own window, which you can place on another monitor.",
          "detach float undock window monitor pop out", kGuideStart, "");

    b.category = "Help";
    b.add("help.search", "Search commands...", "Help menu", "Ctrl+Shift+P", kGlobal, "",
          "Finds any command by name or by what it does: shows its shortcut and where it is, and runs it.",
          "search find command palette help where shortcut", kGuideHelp, "help_search_commands");
    b.add("help.user_guide", "User Guide", "Help menu", "F1", kGlobal, "",
          "Opens this guide (in the browser, or on GitHub when it is not installed).",
          "manual documentation guide help docs", kGuideHelp, "");
    b.add("help.command_reference", "Command Reference", "Help menu", "", kNone, "",
          "Opens the list of every command, its shortcut and where it lives.",
          "commands list reference all shortcuts", kGuideHelp, "help_search_commands");
    b.add("help.shortcuts", "Keyboard Shortcuts", "Help menu", "", kNone, "",
          "Lists the keyboard shortcuts, by where they work.", "keys keyboard hotkeys shortcuts", kGuideShortcuts,
          "help_search_commands");
    b.add("help.about", "About Baccan Studio", "Help menu", "", kNone, "", "Version and licence.",
          "about version licence license", kGuideHelp, "");

    b.category = "Transport";
    b.add("transport.play", "Play / pause", "Transport: Play button", "Space", kNone, "",
          "Starts or pauses playback (also stops a recording).", "play pause start listen", kGuideStart,
          "transport_set_state");
    b.add("transport.stop", "Stop", "Transport: Stop button", "", kNone, "",
          "Stops and goes back to where playback started.", "stop return", kGuideStart, "transport_set_state");
    b.add("transport.record", "Record", "Transport: Record button", "", kNone, "",
          "Records audio and MIDI onto the armed tracks.", "record capture arm take", kGuideRecording,
          "transport_record");
    b.add("transport.loop", "Toggle loop", "Transport: Loop button", "Ctrl+L", kGlobal, "",
          "Turns the loop region on or off.", "loop cycle repeat region", kGuideTracks, "transport_set_loop");
    b.add("transport.metronome", "Metronome", "Transport: Metronome button", "", kNone, "transport",
          "Clicks on every beat, accented on the first beat of the bar.", "metronome click tempo beat",
          kGuideRecording, "");
    b.add("transport.count_in", "Count-in", "Transport: Count-in button", "", kNone, "transport",
          "One bar of clicks before recording starts.", "count in pre roll preroll", kGuideRecording, "");
    b.add("transport.punch", "Punch in/out", "Transport: record options", "", kNone, "transport",
          "Records only inside the loop region.", "punch in out loop record", kGuideRecording, "");
    b.add("transport.automation_mode", "Automation recording (Touch / Write)", "Transport: automation button", "",
          kNone, "transport", "Records the moves of knobs and faders while the song plays.",
          "automation record touch write latch", kGuideAutomation, "automation_record_mode");
    b.add("transport.tempo", "Tempo and metre", "Transport: tempo and metre fields", "", kNone, "transport",
          "Drag or double-click the BPM to type it; click the metre to change it.",
          "tempo bpm speed metre meter time signature", kGuideTempo, "tempo_set_point");
    b.add("transport.panic", "Panic (all notes off)", "Inspector: Panic button", "", kNone, "device",
          "Releases every held note and stops previews.", "panic stuck notes all notes off silence",
          kGuidePlayMidi, "transport_panic");
    b.add("transport.add_marker", "Add marker", "Timeline: right-click the ruler → Add marker here",
          "Ctrl+M", kGlobal, "", "Adds a marker at the playhead.", "marker cue section label", kGuideTracks,
          "marker_add");
    b.add("transport.previous_marker", "Previous marker", "Timeline ruler", "Ctrl+Left", kGlobal, "",
          "Moves the playhead to the previous marker.", "marker jump back previous", kGuideTracks, "");
    b.add("transport.next_marker", "Next marker", "Timeline ruler", "Ctrl+Right", kGlobal, "",
          "Moves the playhead to the next marker.", "marker jump forward next", kGuideTracks, "");

    b.category = "Playing notes";
    b.add("keys.play_lower", "Play notes (lower row)", "Computer keyboard: Z S X D C V G B H N J M", "", kNone, "",
          "Plays the selected instrument track like a piano, one octave.", "computer keyboard piano notes play",
          kGuidePlayMidi, "");
    b.add("keys.play_upper", "Play notes (upper row)", "Computer keyboard: Q 2 W 3 E R 5 T 6 Y 7 U I", "", kNone, "",
          "Plays one octave higher than the lower row.", "computer keyboard piano notes play", kGuidePlayMidi, "");
    b.add("keys.octave", "Octave down / up", "Inspector: octave buttons", "[ / ]", kNone, "",
          "Moves the computer-keyboard piano an octave down or up (also - and =).", "octave transpose keyboard",
          kGuidePlayMidi, "");

    b.category = "Timeline";
    b.add("timeline.add_track", "Add a track", "Timeline: + button", "", kNone, "timeline",
          "Adds an Instrument, Audio, Aux return or Group track, or a new Sampler track.",
          "new track add instrument audio aux group bus channel", kGuideTracks, "track_create");
    b.add("timeline.new_midi_clip", "New MIDI clip", "Timeline: double-click an empty place on an instrument track",
          "", kNone, "timeline", "Creates a MIDI clip and opens it in the Piano Roll.",
          "clip pattern create midi notes", kGuideTracks, "clip_create_midi");
    b.add("timeline.select_all", "Select all clips", "Timeline", "Ctrl+A", kPanel, "timeline",
          "Selects every clip of the song.", "select all clips", kGuideClips, "");
    b.add("timeline.copy", "Copy clips", "Timeline: right-click a clip → Copy", "Ctrl+C", kPanel, "timeline",
          "Copies the selected clips.", "copy clips", kGuideClips, "");
    b.add("timeline.cut", "Cut clips", "Timeline: right-click a clip → Cut", "Ctrl+X", kPanel, "timeline",
          "Copies the selected clips and removes them.", "cut clips", kGuideClips, "");
    b.add("timeline.paste", "Paste clips", "Timeline: right-click → Paste at playhead", "Ctrl+V", kPanel,
          "timeline", "Pastes the copied clips at the playhead.", "paste clips", kGuideClips, "clip_paste");
    b.add("timeline.duplicate", "Duplicate clips", "Timeline: right-click a clip → Duplicate", "Ctrl+D", kPanel,
          "timeline", "Puts a copy of the selection right after it.", "duplicate copy repeat clips", kGuideClips,
          "clip_duplicate");
    b.add("timeline.split", "Split clips at the playhead", "Timeline: right-click a clip → Split at playhead / Split here",
          "Ctrl+B", kPanel, "timeline", "Cuts the selected clips in two at the playhead.",
          "split cut divide razor scissors", kGuideClips, "clip_split");
    b.add("timeline.merge", "Merge clips", "Timeline: right-click a clip → Merge selected clips", "Ctrl+J", kPanel,
          "timeline", "Joins the selected clips of a track into one.", "merge join glue consolidate", kGuideClips,
          "clip_merge");
    b.add("timeline.merge_all", "Merge all clips of a track", "Timeline: right-click a track header → Merge all clips",
          "", kNone, "timeline", "Joins every clip of the track that can be joined.", "merge join glue track",
          kGuideClips, "track_merge_clips");
    b.add("timeline.delete", "Delete clips", "Timeline: select clips", "Delete / Backspace", kPanel, "timeline",
          "Deletes the selected clips.", "delete remove clips erase", kGuideClips, "clips_delete");
    b.add("timeline.deselect", "Clear the selection", "Timeline", "Escape", kPanel, "timeline",
          "Deselects every clip.", "deselect none selection", kGuideClips, "");
    b.add("timeline.rename_clip", "Rename a clip", "Timeline: right-click a clip", "", kNone, "timeline",
          "Gives the clip a name.", "rename clip name label", kGuideClips, "clip_rename");
    b.add("timeline.clip_gain_fades", "Clip gain and fades", "Timeline: handles at the top corners of an audio clip, or its menu",
          "", kNone, "timeline", "Sets the clip's gain, fade-in and fade-out.", "gain fade in out volume clip",
          kGuideClips, "clip_set_audio_params");
    b.add("timeline.convert_mono", "Convert to mono", "Timeline: right-click an audio clip → Convert to mono", "",
          kNone, "timeline", "Writes a mono copy (both channels, left or right) and uses it.",
          "mono stereo channels left right", kGuideClips, "audio_clip_edit");
    b.add("timeline.clip_tempo", "Clip tempo (follow project tempo / natural speed)", "Timeline: right-click an audio clip → Tempo",
          "", kNone, "timeline", "Whether an audio clip follows the song's tempo, keeping or changing its pitch.",
          "warp stretch tempo follow speed pitch", "audio-and-the-tempo", "clip_set_tempo");
    b.add("timeline.edit_audio", "Edit audio...", "Timeline: right-click an audio clip → Edit audio...", "", kNone,
          "timeline", "Opens the clip in the Audio Editor.", "audio editor waveform edit", kGuideAudioEditor,
          "audio_editor_open");
    b.add("timeline.edit_pitch", "Edit pitch...", "Timeline: right-click an audio clip → Edit pitch...", "", kNone,
          "timeline", "Opens the clip in the Pitch Editor (Baccan Tune).",
          "tune pitch correction autotune vocal melodyne", kGuideTune, "tune_open_editor");
    b.add("timeline.send_to_sampler", "Send to Sampler", "Timeline: right-click an audio clip → Send to Sampler", "",
          kNone, "timeline", "Loads the clip into Baccan Sampler.", "sampler slice chop sample", kGuideSampler,
          "sampler_send_clip");
    b.add("timeline.save_as_sample", "Save as sample", "Timeline: right-click an audio clip → Save as sample", "",
          kNone, "timeline", "Saves the clip as an audio file in your sample library.",
          "sample library save audio file", kGuideExport, "clip_save_sample");
    b.add("timeline.freeze", "Freeze / Unfreeze track", "Timeline: right-click a track header → Freeze track", "",
          kNone, "timeline", "Renders the track's instrument and effects to audio to save CPU; Unfreeze undoes it.",
          "freeze unfreeze cpu render", kGuideFreeze, "track_freeze");
    b.add("timeline.render_in_place", "Render in place", "Timeline: right-click a track header → Render in place", "",
          kNone, "timeline", "Turns the track (or a new one) into an audio recording of what it plays.",
          "render bounce in place audio print", kGuideFreeze, "track_bounce");
    b.add("timeline.group", "Group into new bus", "Timeline: right-click a track header → Group into new bus", "",
          kNone, "timeline", "Sends the selected tracks to a new group track.", "group bus submix folder",
          kGuideMixing, "track_group");
    b.add("timeline.track_order", "Move / duplicate / delete a track", "Timeline: right-click a track header", "",
          kNone, "timeline", "Move up, Move down, Duplicate track, Delete Track, and its colour.",
          "track move order duplicate delete colour color", kGuideClips, "track_move");
    b.add("timeline.track_output", "Track output", "Timeline: right-click a track header → Output", "", kNone,
          "timeline", "Chooses where the track's sound goes: the Master or a group.", "output route routing bus",
          kGuideMixing, "track_set_output");
    b.add("timeline.loop_region", "Set the loop region", "Timeline: right-click the ruler or a clip", "", kNone,
          "timeline", "Loop this bar, the selected clips, a marker to the next, or the whole song.",
          "loop region range cycle", kGuideTracks, "transport_set_loop");
    b.add("timeline.tempo_change", "Tempo change / time signature", "Timeline: right-click the tempo lane → Set tempo here",
          "", kNone, "timeline", "Adds a tempo change or a time-signature change in the song.",
          "tempo change bpm time signature metre", kGuideTempo, "tempo_set_point");
    b.add("timeline.automation_lane", "Automation lane", "Timeline: the lanes under a track", "", kNone, "timeline",
          "Draws how a parameter changes over time; right-click a lane to delete it.",
          "automation envelope lane curve", kGuideAutomation, "automation_set_lane");
    b.add("timeline.arm", "Record arm a track", "Timeline: R button of a track header", "", kNone, "timeline",
          "Chooses which tracks record.", "arm record enable", kGuideRecording, "track_arm");

    b.category = "Piano Roll";
    b.add("piano.select_all", "Select all notes", "Piano Roll", "Ctrl+A", kPanel, "piano_roll",
          "Selects every note of the clip.", "select all notes", kGuideTracks, "");
    b.add("piano.copy", "Copy notes", "Piano Roll", "Ctrl+C", kPanel, "piano_roll", "Copies the selected notes.",
          "copy notes", kGuideTracks, "");
    b.add("piano.cut", "Cut notes", "Piano Roll", "Ctrl+X", kPanel, "piano_roll",
          "Copies the selected notes and deletes them.", "cut notes", kGuideTracks, "");
    b.add("piano.paste", "Paste notes", "Piano Roll", "Ctrl+V", kPanel, "piano_roll",
          "Pastes at the playhead when it is inside the clip.", "paste notes", kGuideTracks, "midi_add_notes");
    b.add("piano.duplicate", "Duplicate notes", "Piano Roll", "Ctrl+D", kPanel, "piano_roll",
          "Puts a copy of the selected notes right after them.", "duplicate repeat notes", kGuideTracks, "");
    b.add("piano.quantize", "Quantize", "Piano Roll: Quantize button", "Ctrl+U", kPanel, "piano_roll",
          "Moves the selected notes (or all) to the snap grid; Shift+click moves them half way.",
          "quantize grid timing snap", kGuideClips, "midi_quantize");
    b.add("piano.glide", "Glide mode", "Piano Roll: Glide button", "Ctrl+G", kPanel, "piano_roll",
          "Drag a note's start or end to make its pitch slide.", "glide slide portamento bend legato", kGuideClips,
          "midi_set_glide");
    b.add("piano.delete", "Delete notes", "Piano Roll", "Delete / Backspace", kPanel, "piano_roll",
          "Deletes the selected notes.", "delete remove notes", kGuideTracks, "midi_delete_notes");
    b.add("piano.transpose", "Transpose notes", "Piano Roll", "Up / Down (Shift: octave)", kPanel, "piano_roll",
          "Moves the selected notes a semitone (an octave with Shift).", "transpose pitch up down octave",
          kGuideTracks, "midi_update_notes");
    b.add("piano.nudge", "Move notes in time", "Piano Roll", "Left / Right", kPanel, "piano_roll",
          "Moves the selected notes one grid step.", "nudge move time earlier later", kGuideTracks,
          "midi_update_notes");
    b.add("piano.deselect", "Clear the selection", "Piano Roll", "Escape", kPanel, "piano_roll",
          "Deselects every note.", "deselect none", kGuideTracks, "");
    b.add("piano.play_scope", "Play the clip alone (Song / Clip)", "Piano Roll: Song / Clip switch", "", kNone,
          "piano_roll", "Repeats only this clip while you edit it.", "solo clip loop scope", kGuideTracks,
          "transport_set_play_scope");

    b.category = "Pitch Editor";
    b.add("tune.tool_pitch", "Pitch tool", "Pitch Editor: tool buttons", "Ctrl+1", kPanel, "pitch_editor",
          "Drag notes up and down.", "tool pitch move", kGuideTune, "tune_set_note");
    b.add("tune.tool_time", "Time tool", "Pitch Editor: tool buttons", "Ctrl+2", kPanel, "pitch_editor",
          "Drag notes in time and stretch them.", "tool time stretch", kGuideTune, "tune_set_note");
    b.add("tune.tool_split", "Split tool", "Pitch Editor: tool buttons", "Ctrl+3", kPanel, "pitch_editor",
          "Click a note to split it.", "tool split cut", kGuideTune, "tune_split_note");
    b.add("tune.tool_boundary", "Boundary tool", "Pitch Editor: tool buttons", "Ctrl+4", kPanel, "pitch_editor",
          "Drag where a note starts or ends without moving audio.", "tool boundary edge onset consonant note start end",
          kGuideTune, "tune_set_boundary");
    b.add("tune.tool_add", "Add note tool", "Pitch Editor: tool buttons", "Ctrl+5", kPanel, "pitch_editor",
          "Drag over audio that has no note to add one.", "tool add note new draw missing syllable", kGuideTune,
          "tune_add_note");
    b.add("tune.detection", "Note detection", "Pitch Editor: Detection button", "", kNone, "pitch_editor",
          "How eagerly notes are found: Strict, Normal or Sensitive, or advanced settings, per clip.",
          "sensitivity detection analyse missing notes short syllables strict sensitive", kGuideTune, "tune_analyze");
    b.add("tune.unpitched", "Edit unpitched audio", "Pitch Editor: hatched blocks", "", kNone, "pitch_editor",
          "Move, split or change the level of audio that has no note (spoken words, consonants, breaths).",
          "unpitched no pitch spoken word consonant breath block move", kGuideTune, "tune_edit_unpitched");
    b.add("tune.convert", "Convert to note", "Pitch Editor: right-click → Convert to note", "", kNone,
          "pitch_editor", "Turns the selected unpitched block into a note, when it has a reliable pitch.",
          "convert unpitched note pitch", kGuideTune, "tune_edit_unpitched");
    b.add("tune.zoom_fit", "Zoom to fit", "Pitch Editor: right-click", "Ctrl+0", kPanel, "pitch_editor",
          "Shows the whole clip.", "zoom fit view all", kGuideTune, "");
    b.add("tune.hear", "Hear the selection", "Pitch Editor: right-click → Hear", "Enter", kPanel, "pitch_editor",
          "Plays the selected notes alone; Shift+Enter plays them in the mix.", "listen hear preview audition",
          kGuideTune, "");
    b.add("tune.select_all", "Select all notes", "Pitch Editor: right-click → Select all", "Ctrl+A", kPanel,
          "pitch_editor", "Selects every note of the clip.", "select all", kGuideTune, "");
    b.add("tune.correct", "Correct to scale", "Pitch Editor: right-click → Correct to scale (100 %)", "Ctrl+U",
          kPanel, "pitch_editor", "Moves the selected notes onto the scale.",
          "autotune correct scale tune snap key", kGuideTune, "tune_correct");
    b.add("tune.split", "Split at playhead", "Pitch Editor: right-click → Split at playhead", "Ctrl+B", kPanel,
          "pitch_editor", "Splits the note under the playhead.", "split cut", kGuideTune, "tune_split_note");
    b.add("tune.merge", "Merge selected notes", "Pitch Editor: right-click → Merge selected notes", "Ctrl+J",
          kPanel, "pitch_editor", "Joins the selected notes into one.", "merge join", kGuideTune,
          "tune_merge_notes");
    b.add("tune.reset", "Reset selected notes", "Pitch Editor: right-click → Reset selected notes",
          "Delete / Backspace", kPanel, "pitch_editor", "Takes the selected notes back to how they were sung.",
          "reset original undo", kGuideTune, "tune_reset");
    b.add("tune.transpose", "Move notes up / down", "Pitch Editor", "Up / Down (Shift: fine)", kPanel,
          "pitch_editor", "Transposes the selected notes.", "transpose pitch semitone", kGuideTune, "tune_set_note");
    b.add("tune.nudge", "Move notes in time", "Pitch Editor", "Alt+Left / Alt+Right", kPanel, "pitch_editor",
          "Moves the selected notes by 10 ms.", "nudge timing", kGuideTune, "tune_set_note");
    b.add("tune.select_neighbour", "Select the previous / next note", "Pitch Editor", "Left / Right", kPanel,
          "pitch_editor", "Walks the selection along the melody.", "next previous select", kGuideTune, "");
    b.add("tune.harmony", "Harmony voices", "Pitch Editor: Harmony button", "", kNone, "pitch_editor",
          "Creates backing voices from the lead, following the key.", "harmony backing voices choir thirds",
          "harmony-voices", "tune_create_harmony");
    b.add("tune.vocoder", "Send notes to vocoder", "Pitch Editor: Vocoder button", "", kNone, "pitch_editor",
          "A Baccan Vocoder sings the corrected notes with this voice.",
          "vocoder robot voice talkbox synth carrier notes midi", "sending-the-notes-to-a-vocoder", "tune_send_to_vocoder");

    b.category = "Audio Editor";
    b.add("audio.play", "Play / stop the clip", "Audio Editor", "Enter", kPanel, "audio_editor",
          "Plays the clip (or the selection) on its own.", "play preview listen", kGuideAudioEditor,
          "audio_preview");
    b.add("audio.loop", "Loop the preview", "Audio Editor", "Ctrl+L", kPanel, "audio_editor",
          "Repeats the preview.", "loop repeat", kGuideAudioEditor, "");
    b.add("audio.select_all", "Select all", "Audio Editor: right-click → Select all", "Ctrl+A", kPanel,
          "audio_editor", "Selects the whole clip.", "select all", "look-and-select", "");
    b.add("audio.zoom_out", "Zoom out (whole clip)", "Audio Editor: View menu", "Ctrl+0", kPanel, "audio_editor",
          "Shows the whole clip.", "zoom fit", "look-and-select", "");
    b.add("audio.zoom_selection", "Zoom to selection", "Audio Editor: View menu", "Ctrl+E", kPanel, "audio_editor",
          "Fills the view with the selection.", "zoom selection", "look-and-select", "");
    b.add("audio.trim", "Trim to selection", "Audio Editor: toolbar", "Ctrl+T", kPanel, "audio_editor",
          "Keeps only the selection.", "trim crop keep", kGuideAudioEditor, "audio_clip_edit");
    b.add("audio.split", "Split", "Audio Editor: toolbar", "Ctrl+B", kPanel, "audio_editor",
          "Splits the clip at the cursor.", "split cut", kGuideAudioEditor, "audio_clip_edit");
    b.add("audio.cut_copy_paste", "Cut / copy / paste audio", "Audio Editor: toolbar", "Ctrl+X / Ctrl+C / Ctrl+V",
          kPanel, "audio_editor", "Edits the selection like text.", "cut copy paste", kGuideAudioEditor,
          "audio_clip_edit");
    b.add("audio.delete", "Delete the selection", "Audio Editor", "Delete / Backspace", kPanel, "audio_editor",
          "Removes the selected audio.", "delete remove silence", kGuideAudioEditor, "audio_clip_edit");
    b.add("audio.level", "Level: gain, normalise, fades, reverse", "Audio Editor: Level menu", "", kNone,
          "audio_editor", "Changes the level of the selection.", "gain normalize normalise fade reverse invert",
          kGuideAudioEditor, "audio_clip_edit");
    b.add("audio.move_cursor", "Move the cursor", "Audio Editor", "Left / Right / Home / End (Shift: extend)",
          kPanel, "audio_editor", "Moves the cursor; with Shift it grows the selection.",
          "cursor move select", "look-and-select", "");

    b.category = "Video";
    b.add("video.open", "Open video...", "Video panel: Open video... or the folder button", "", kNone, "video",
          "Plays a video file in sync with the Timeline, to write music against picture.",
          "video film movie picture scoring mp4 mov sync", kGuideVideo, "video_set");
    b.add("video.start", "Video start on the Timeline", "Video panel: Timeline start / At playhead", "", kNone,
          "video", "Sets the beat where the video's first frame plays.", "video start align sync offset",
          kGuideVideo, "video_set");
    b.add("video.offset", "Start in file", "Video panel: Start in file / Use current frame", "", kNone, "video",
          "Skips the head of the video file.", "video trim offset head frame", kGuideVideo, "video_set");
    b.add("video.opacity", "Video opacity", "Video panel: Opacity", "", kNone, "video",
          "Dims the picture (0 hides it).", "video dim opacity fade", kGuideVideo, "video_set");
    b.add("video.import_sound", "Import sound from the video", "Video panel: Import sound", "", kNone, "video",
          "Puts the video's sound on a new audio track, lined up with the picture.",
          "video audio sound import track dialogue", kGuideVideo, "video_import_sound");
    b.add("video.remove", "Remove the video", "Video panel: x button in the toolbar", "", kNone, "video",
          "Removes the video from the project.", "video remove delete clear", kGuideVideo, "video_clear");

    b.category = "Teleprompter";
    b.add("lyrics.paste", "Paste the song's lyrics", "Teleprompter panel: Edit → Place on the Timeline", "", kNone,
          "lyrics", "Turns the pasted text into lines on the Timeline, one after the other from the playhead.",
          "lyrics text words song paste teleprompter karaoke subtitles singing", kGuideLyrics, "lyrics_set_text");
    b.add("lyrics.edit_text", "Edit the lyrics", "Teleprompter panel: Edit → Apply changes", "", kNone, "lyrics",
          "Fixes words or adds and removes lines; the lines you keep stay where they are.",
          "lyrics text edit typo words change", kGuideLyrics, "lyrics_set_text");
    b.add("lyrics.prompt", "Read the lyrics while singing", "Teleprompter panel: Prompt", "", kNone, "lyrics",
          "Shows the line being sung in big type, with the next one under it and a count-in before each line.",
          "teleprompter prompt read lyrics singing recording vocals big text karaoke", kGuideLyrics, "");
    b.add("lyrics.text_size", "Teleprompter text size", "Teleprompter panel: zoom buttons, or Ctrl+wheel", "", kNone,
          "lyrics", "Makes the lyrics bigger or smaller.", "teleprompter font size zoom bigger smaller",
          kGuideLyrics, "");
    b.add("lyrics.tap_sync", "Tap sync", "Teleprompter panel: timer button, then Enter as each line begins",
          "Enter / Backspace / Esc", kPanel, "lyrics",
          "Play the song and press Enter as each line begins: the line starts there and the one before ends. "
          "Backspace ends a line without starting the next (a break); Esc stops.",
          "lyrics sync tap timing align place lines rhythm", kGuideLyrics, "lyrics_line_update");
    b.add("lyrics.move_line", "Move or resize a lyrics line", "Timeline: Lyrics lane (drag a line or its edges)", "",
          kNone, "timeline", "Moves a line, or changes where it starts or ends, like a subtitle in a video editor.",
          "lyrics line move drag resize start end subtitle", kGuideLyrics, "lyrics_line_update");
    b.add("lyrics.add_line", "Add a lyrics line", "Timeline: double-click the Lyrics lane", "", kNone, "timeline",
          "Adds one line at that point.", "lyrics line add new insert", kGuideLyrics, "lyrics_line_add");
    b.add("lyrics.line_menu", "Edit, place or delete a lyrics line",
          "Timeline: double-click or right-click a line in the Lyrics lane", "", kNone, "timeline",
          "Retype the line, start or end it at the playhead, or delete it.",
          "lyrics line edit rename delete remove playhead", kGuideLyrics, "lyrics_line_update");
    b.add("lyrics.remove_all", "Remove the lyrics", "Teleprompter panel: Edit → Remove all", "", kNone, "lyrics",
          "Removes every line from the song.", "lyrics remove delete clear", kGuideLyrics, "lyrics_clear");

    b.category = "Sounds and plugins";
    b.add("sounds.browser_search", "Find a sound, plugin or preset", "Browser: search field and filter chips", "",
          kNone, "browser", "Search samples, plugins, presets, your presets and installed instruments.",
          "browser search find sample preset instrument library", kGuideSounds, "preset_library");
    b.add("sounds.load_instrument", "Load an instrument", "Inspector: instrument slot, or drag from the Browser",
          "", kNone, "device", "Puts a synth, sampler or plugin on the selected track.",
          "instrument synth load plugin sound", kGuideSounds, "plugin_load");
    b.add("sounds.add_effect", "Add an effect", "Inspector: effect slots, or drag from the Browser", "", kNone,
          "device", "Adds an effect (EQ, compressor, reverb...) to the selected track.",
          "effect fx insert eq compressor reverb delay chorus", kGuideSounds, "plugin_load");
    b.add("sounds.presets", "Presets: load, save, A/B, randomise", "Inspector or plugin window: preset bar and More menu",
          "", kNone, "device", "Browse factory presets, save your own, compare A/B and randomise.",
          "preset save load compare randomize random a/b favourite", kGuidePresets, "plugin_load_preset");
    b.add("sounds.plugin_scan", "Scan for plugins", "Edit → Settings → Plugins → Rescan", "", kNone, "",
          "Looks for new CLAP and VST3 plugins.", "scan rescan plugins vst clap", kGuidePlugins, "plugin_scan");
    b.add("sounds.windows_plugins", "Windows plugins", "Edit → Settings → Plugins → Windows plugins", "", kNone, "",
          "Adds Windows VST3 plugins through yabridge.", "windows yabridge wine nexus kontakt",
          "windows-plugins-refx-nexus-kontakt-", "");
    b.add("sounds.drum_pads", "Drum pads: load your samples", "Inspector of a drum track: right-click a pad", "",
          kNone, "device", "Puts your own sample on a drum pad.", "drum pad kit sample", "drum-pads-your-own-samples",
          "drums_set_pad_sample");
    b.add("sounds.sampler", "Baccan Sampler", "Timeline: + → New sampler track", "", kNone, "sampler",
          "Slices, maps and plays samples.", "sampler slice chop zones keys", kGuideSampler, "sampler_load");
    b.add("sounds.player", "Baciccia (instrument player)", "Inspector: instrument slot → Baciccia", "", kNone,
          "player", "Plays sample libraries (SFZ) and sound packs.", "sfz player library pack", kGuidePlayer,
          "player_load");
    b.add("sounds.midi_learn", "MIDI learn", "Right-click a knob or fader → MIDI learn", "", kNone, "",
          "Links a control to a knob of your MIDI controller.", "midi learn controller cc map", kGuideMidiLearn,
          "midi_learn_start");
    b.add("sounds.type_value", "Reset / type a value", "Right-click a knob, fader or field", "", kNone, "",
          "Reset to default, or type a value such as 1.2k or -6 dB.", "reset default type value knob", kGuideClips,
          "plugin_set_param");

    b.category = "Mixing";
    b.add("mix.mixer", "Mixer", "Mixer panel", "", kNone, "mixer",
          "Volume, pan, mute, solo, sends and meters of every track.", "mixer fader volume pan mute solo",
          kGuideMixing, "mixer_set_strip");
    b.add("mix.sends", "Sends", "Mixer: send knobs of a strip", "", kNone, "mixer",
          "Sends part of a track to an Aux return (reverb, delay).", "send aux return bus reverb",
          kGuideMixing, "send_set_routing");
    b.add("mix.sidechain", "Sidechain", "Inspector: an effect's sidechain input", "", kNone, "device",
          "Lets an effect (a compressor) listen to another track.", "sidechain duck pump compressor",
          kGuideMixing, "plugin_set_sidechain");
    b.add("mix.loudness", "Loudness meter", "Loudness panel", "", kNone, "loudness",
          "Integrated, short-term and momentary loudness (LUFS) and true peak.", "lufs loudness meter peak",
          kGuideFreeze, "loudness_reset");
    b.add("mix.analyzers", "Analyzers: Spectrum, Scope, Vectorscope, Meter", "Inspector: add as an effect", "",
          kNone, "device", "Shows the sound of a track or the master.", "spectrum analyzer scope oscilloscope vectorscope",
          kGuideAnalyzers, "analyzer_read");
    b.add("mix.visualizer", "Baccan Visualizer", "Inspector: add as an effect", "", kNone, "device",
          "The classic music visualizer (bars, mirror, radial ring, waveform) with a live preview; File > "
          "Export Video renders it to an MP4.",
          "visualizer music video bars spectrum ring waveform youtube", kGuideVideoExport, "plugin_load");

    b.category = "AI assistant and activity";
    b.add("ai.mcp", "Control Baccan with an AI assistant", "Edit → Settings → MCP", "", kNone, "",
          "Lets an AI assistant or tools/baccan_ctl.py do everything you can.", "ai mcp assistant claude cli automation",
          kGuideMcp, "");
    b.add("ai.activity", "Background work", "Menu bar: activity indicator", "", kNone, "",
          "Shows (and cancels) what Baccan is doing in the background.", "activity progress jobs cancel busy",
          kGuideActivity, "activity_cancel");

    return std::move(b.list);
}

} // namespace

const std::vector<CommandInfo>& builtin_commands() {
    static const std::vector<CommandInfo> kCatalog = make_catalog();
    return kCatalog;
}

} // namespace baccan::core
