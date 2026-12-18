// What every tool argument means, for the tools whose own schema does not say it: a model composes
// from these descriptions alone, without the source.

#include "ai/mcp_schema.hpp"

#include <algorithm>
#include <array>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace baccan::ai {
namespace {

using nlohmann::json;

/// By argument name, or "tool.argument" where a tool means something of its own.
const std::map<std::string_view, const char*>& descriptions() {
    static const std::map<std::string_view, const char*> map{
        {"action", "What to do"},
        {"transport_record.action", "start or stop recording on the armed tracks"},
        {"all", "true: every one of them"},
        {"amount", "0..1: how far notes are pulled to the scale"},
        {"apply_eq", "Also adjust Baccan Equalizer shelves where a track has one (default true)"},
        {"armed", "true to arm the track for recording"},
        {"at_beat", "Position on the timeline in beats (quarter notes from 0)"},
        {"at_s", "Position in seconds of the clip's audio"},
        {"audio_path", "An audio file (WAV, FLAC, MP3, Ogg...); relative paths resolve in the application's folder"},
        {"audio_paths", "Audio files"},
        {"author", "Who made the sound (kept with the sample)"},
        {"auto_trim", "Cut the silence at both ends of the sample"},
        {"aux_track_id", "The aux track that receives the send"},
        {"beat", "Position on the timeline in beats"},
        {"beats_per_slice", "Length of each slice in beats of the audio (method beats), e.g. 0.25"},
        {"bend_end", "Glide at the note's end, semitones from its pitch"},
        {"bend_start", "Glide at the note's start, semitones from its pitch"},
        {"bins", "How many equal parts to report"},
        {"bpm", "Tempo in beats per minute (20..999)"},
        {"sampler_slice.bpm", "Tempo of the audio being sliced"},
        {"category", "Only this category (player_library lists them)"},
        {"cc", "MIDI controller number 0..127"},
        {"ceiling_db", "True-peak limit in dBTP for loudness normalizing (default -1; null: none)"},
        {"channel", "MIDI channel 0..15"},
        {"audio_clip_edit.channel", "For mono: which signal to keep"},
        {"choke_group", "Zones sharing a number cut each other off (0: none)"},
        {"clip_id", "A clip of that track (baccan://tracks/{id} lists them)"},
        {"clip_ids", "Clips of that track"},
        {"clips", "Clips as {track_id, clip_id}"},
        {"color", "Colour as the number 0xRRGGBBAA"},
        {"correction", "0..1: pull of this note to the scale"},
        {"count", "How many equal slices"},
        {"count_in", "Count a bar before recording"},
        {"credit_all_zones_of_file", "Apply the credit to every zone using the same file"},
        {"crossfade_ms", "Loop crossfade in milliseconds"},
        {"cut_self", "Each slice cuts the one still sounding"},
        {"delta_beats", "Beats to move by (negative: earlier)"},
        {"demo", "Id of a demo song; omit for a blank project"},
        {"denominator", "Time signature denominator: 1, 2, 4, 8, 16 or 32"},
        {"detect_root", "Detect the root note from the audio"},
        {"directory", "Folder to write into (created if needed)"},
        {"discard_changes", "true: lose the open project's unsaved changes"},
        {"drift", "0..1: how much slow pitch drift is removed"},
        {"enabled", "On or off"},
        {"end", "End in samples of the file (the first sample not included)"},
        {"end_beat", "End on the timeline, in beats"},
        {"end_s", "End in seconds of the clip's audio"},
        {"end_seconds", "End in seconds"},
        {"fade", "Short fades at both ends of the sample"},
        {"fade_in_beats", "Fade-in length in beats"},
        {"fade_out_beats", "Fade-out length in beats"},
        {"first_input", "First hardware input, 1..8"},
        {"folder", "Look in this folder instead of the sound folders"},
        {"follow_chords", "Fit harmony notes to the project's chords (default true)"},
        {"follow_tempo", "The clip follows the project tempo"},
        {"force", "Analyse again even if there is a result"},
        {"formant_cents", "Formant shift in cents"},
        {"format", "File format"},
        {"export_stems.format", "wav16, wav24, float32, flac, ogg, opus, mp3 or aac"},
        {"frame", "Position in samples of the file"},
        {"from_beat", "Beat of the existing tempo point"},
        {"gain_db", "Gain in dB"},
        {"grid_beats", "Grid in beats, e.g. 0.25 for sixteenths"},
        {"group", "Route the new voices into a group track"},
        {"hard", "Hard tune: the pitch jumps exactly onto the note"},
        {"include_aux", "Also write aux return stems"},
        {"include_groups", "Also write group stems"},
        {"include_master", "Also write the Master mix"},
        {"input", "Hardware input, counted from 0"},
        {"instance_id", "A plugin instance (project summary and baccan://tracks/{id} give it)"},
        {"instrument_id", "Instrument inside a sound pack"},
        {"job", "Job number a previous call returned"},
        {"kbps", "Bit rate of lossy formats"},
        {"export_video.audio_kbps", "Bit rate of the AAC sound, 64..512 (default 192)"},
        {"export_video.width", "Picture width in pixels, even, 160..3840 (default 1920)"},
        {"export_video.height", "Picture height in pixels, even, 90..2160 (default 1080)"},
        {"export_video.fps", "Frames per second, 10..60 (default 30)"},
        {"export_video.instance_id", "The Baccan Visualizer whose look to use (default: the first one, Master first)"},
        {"export_video.path", "The .mp4 file to write (absolute)"},
        {"key", "Key note, C..B (e.g. D, F#, Bb)"},
        {"key_track", "false: every key plays the sample at its own pitch"},
        {"key_track_id", "Source track that keys the effect (0: none)"},
        {"kind", "Which kind"},
        {"track_create.kind", "instrument, audio, aux or group"},
        {"midi_set_controller.kind", "cc, pitch_bend or channel_pressure"},
        {"lane_id", "An automation lane of the track (baccan://tracks/{id} lists them)"},
        {"length_beats", "Length in beats"},
        {"licence", "Licence of the sound, e.g. CC0-1.0"},
        {"limit", "Most results to return"},
        {"loop", "off, forward or until_release"},
        {"loop_end", "Loop end in samples of the file"},
        {"loop_end_seconds", "Loop end in seconds"},
        {"loop_start", "Loop start in samples of the file"},
        {"loop_start_seconds", "Loop start in seconds"},
        {"lufs", "Target integrated loudness in LUFS"},
        {"mapping_id", "A MIDI mapping (baccan://midi/mappings)"},
        {"marker_id", "A timeline marker"},
        {"method", "transients, beats or equal"},
        {"metronome", "The click, on or off"},
        {"mode", "off, write or touch"},
        {"mute_voice", "Mute the voice track, so only the vocoder is heard (default true)"},
        {"monitor", "Hear the input while armed"},
        {"move_beats", "Beats to move the notes by"},
        {"move_s", "Seconds to move the note by"},
        {"mute", "Mute the strip"},
        {"muted", "true to switch the clips off, false to switch them on"},
        {"name", "Name"},
        {"new_start_beat", "New start of the clip's left edge, in beats"},
        {"normalize", "Normalize the sample to -1 dBFS"},
        {"note", "MIDI note 0..127 (60 = C4)"},
        {"note_id", "A note (its id)"},
        {"point_id", "A point of the curve (baccan://tracks/{id})"},
        {"midi_edit_controller_point.beat", "Beats from the clip's start"},
        {"midi_edit_controller_point.value", "0..1 (pitch bend 0.5 = centre)"},
        {"snap_to_zero", "Move the given positions to the nearest zero crossing, as the editor's snap does"},
        {"note_ids", "Notes by id (omit: all of them, where the tool allows it)"},
        {"notes", "Notes"},
        {"number", "Controller number 0..127 (for cc)"},
        {"numerator", "Time signature numerator, 1..32"},
        {"octave", "Octaves to move the notes, -2..2"},
        {"offset", "Results to skip"},
        {"clip_duplicate.offset_beats", "Beats between the originals and the copies (0: right after them)"},
        {"offset_beats", "Offset in beats"},
        {"offset_cents", "Fine pitch offset in cents"},
        {"on", "true: note on, false: note off"},
        {"one_shot", "Play to the end whatever the key does"},
        {"open", "false closes the window"},
        {"operation", "The edit to make"},
        {"output_dir", "Folder for the new files"},
        {"output_track_id", "0 for the Master, else a group track"},
        {"pan", "-1 (left) .. 1 (right)"},
        {"param_id", "Parameter number (the parameters resource lists them)"},
        {"param_name", "Parameter name or slug"},
        {"patch", "Settings to change, as a JSON merge patch"},
        {"path", "A file path"},
        {"settings_set.path", "Setting to change, dotted: audio.buffer_size"},
        {"peak_db", "Target peak in dBFS"},
        {"pitch", "MIDI note number or name"},
        {"pitch_cents", "Random pitch variation in cents"},
        {"playing", "Start or stop playback"},
        {"plugin_id", "A plugin of baccan://plugins/catalog; empty string empties the slot"},
        {"points", "Points as {beat, value}"},
        {"position_beats", "Move the playhead here"},
        {"pre_fader", "The send taps the signal before the fader"},
        {"preserve_pitch", "Keep the pitch when the speed changes"},
        {"preset", "Name of a ready-made setting"},
        {"preset_index", "Factory preset number"},
        {"preset_name", "Preset name (user or factory)"},
        {"query", "Words to look for"},
        {"ramp", "true: the tempo glides to the next point"},
        {"range", "project or loop"},
        {"remove_dc", "Remove a constant offset"},
        {"replace_tempo", "Take the tempo and signatures of the MIDI file"},
        {"reset", "Back to the detected pitch and timing"},
        {"reverse", "Play backwards"},
        {"rr_group", "Round-robin group: zones in it take turns (0: none)"},
        {"sample_dirs", "Folders to search for the samples"},
        {"sample_rate", "Sample rate in Hz"},
        {"scale", "Scale, e.g. major, minor, chromatic (tune_get_notes shows the current one)"},
        {"scale_steps", "Move by this many notes of the scale"},
        {"seed", "Same seed, same random variation"},
        {"send_index", "Which send of the track, from 0"},
        {"sensitivity", "0..1: more finds more transients"},
        {"slot_index", "Effect slot 0..3 (-1: the instrument)"},
        {"slot_role", "instrument or insert_fx"},
        {"solo", "Solo the strip"},
        {"source", "Where it comes from"},
        {"sampler_record.source", "input or master"},
        {"drums_update_pad.source", "Where the sound comes from (kept with the sample)"},
        {"source_bpm", "Tempo the audio was made at"},
        {"source_offset_beats", "Beats of the file skipped at the clip's start"},
        {"source_track_id", "The track the signal comes from"},
        {"spread", "Spread the key ranges between the roots (default true)"},
        {"start", "Start in samples of the file"},
        {"start_beat", "Start on the timeline, in beats"},
        {"midi_add_notes.start_beat", "Start in beats from the clip's start"},
        {"start_s", "Start in seconds of the clip's audio"},
        {"start_seconds", "Start in seconds"},
        {"stereo", "Take two inputs as a stereo pair"},
        {"strength", "0..1: how far notes move to the grid"},
        {"style", "as_sung, gentle, tight, robot, monotone, deeper or brighter"},
        {"tail_beats", "Beats rendered after the last clip for tails"},
        {"target", "gain_db, pan, send_gain or device_param"},
        {"target_lufs", "Loudness to balance towards (default -14)"},
        {"target_track_id", "The track that receives the result"},
        {"timing_ms", "Random timing variation in milliseconds"},
        {"title", "Project title"},
        {"to_beat", "New beat of the tempo point"},
        {"to_index", "New place in the track list, from 0"},
        {"track_id", "A track (project summary lists them; 0 is the Master where a tool accepts it)"},
        {"track_ids", "Tracks"},
        {"transpose", "Semitones"},
        {"transpose_semitones", "Semitones"},
        {"trim_silence", "Cut silence at both ends"},
        {"tune_cents", "Fine tuning in cents"},
        {"tune_analyze.sensitivity", "Note detection: strict, normal (the default) or sensitive"},
        {"tune_analyze.discard_lost", "Apply new detection settings even if edited notes with no match are lost"},
        {"tune_add_note.pitch", "Pitch as heard, MIDI number or name (default: the detected pitch)"},
        {"tune_set_boundary.edge", "start or end of the note"},
        {"tune_set_boundary.at_s", "New position of the edge, in seconds of the clip's audio"},
        {"tune_edit_unpitched.block_id", "A stored unpitched block (tune_unpitched lists them)"},
        {"tune_edit_unpitched.at_s", "A time inside the block, in seconds of the clip's audio"},
        {"tune_edit_unpitched.convert", "true: turn the block into a note"},
        {"tune_edit_unpitched.split_at_s", "Split the block here, in seconds of the clip's audio"},
        {"tune_edit_unpitched.move_s", "Seconds to move the block by"},
        {"tune_edit_unpitched.pitch", "With convert: pitch as heard, MIDI number or name"},
        {"value", "The new value"},
        {"midi_inject_cc.value", "Controller value 0..127"},
        {"velocity", "1..127"},
        {"velocity_delta", "Add to every velocity"},
        {"velocity_high", "Highest velocity of the zone, 1..127"},
        {"velocity_low", "Lowest velocity of the zone, 1..127"},
        {"vibrato", "0..2: how much of the sung vibrato is kept"},
        {"view", "What to show"},
        {"voices", "Harmony voices"},
        {"wait_ms", "Wait this long for a background job before replying"},
        {"write_midi", "Also write a MIDI clip that plays the slices in order"},
        {"zero_crossing_near", "Report the zero crossing closest to this sample"},
        {"audio_waveform.start", "First position to show (a clip: from the first sample it plays; a zone: of its file)"},
        {"audio_waveform.end", "Position after the last one to show"},
        {"zone_id", "A sampler zone (baccan://sampler/zones)"},
        {"audio_preview.stop", "true: stop what is playing"},
        {"audio_preview.path", "An audio file to play"},
        {"audio_preview.start", "First sample of the clip to play"},
        {"audio_preview.end", "Sample after the last one to play"},
        {"autosave_recover.pid", "Which autosave: its process id (baccan://autosaves)"},
        {"autosave_discard.pid", "Which autosave: its process id (baccan://autosaves)"},
        {"extension_action_run.id", "An action of baccan://extensions"},
        {"zoom_to_selection", "Zoom the editor to the selection"},
    };
    return map;
}

/// Fixed choices of "tool.argument" that the tool's own schema does not list.
const std::map<std::string_view, std::vector<const char*>>& choices() {
    static const std::map<std::string_view, std::vector<const char*>> map{
        {"audio_clip_edit.operation",
         {"trim", "split", "to_new_clip", "copy", "cut", "delete", "paste", "silence", "fade_in", "fade_out", "gain",
          "normalize_peak", "normalize_loudness", "remove_dc", "reverse", "mono", "bake_pitch", "save_sample"}},
        {"audio_clip_edit.channel", {"mix", "left", "right"}},
        {"track_create.kind", {"instrument", "audio", "aux", "group"}},
        {"transport_record.action", {"start", "stop"}},
        {"midi_set_controller.kind", {"cc", "pitch_bend", "channel_pressure"}},
        {"sampler_slice.method", {"transients", "beats", "equal"}},
        {"sampler_set_zone.loop", {"off", "forward", "until_release"}},
        {"automation_record_mode.mode", {"off", "write", "touch"}},
        {"automation_set_lane.target", {"gain_db", "pan", "send_gain", "device_param"}},
        {"midi_learn_set.target", {"gain_db", "pan", "send_gain", "device_param"}},
        {"midi_learn_start.target", {"gain_db", "pan", "send_gain", "device_param"}},
        {"plugin_load.slot_role", {"instrument", "insert_fx"}},
        {"tune_analyze.sensitivity", {"strict", "normal", "sensitive"}},
        {"tune_set_boundary.edge", {"start", "end"}},
    };
    return map;
}

void describe(json& property, const std::string& tool, const std::string& argument) {
    if (!property.is_object()) {
        property = json::object();
    }
    const std::string own = tool + "." + argument;
    if (const auto it = choices().find(own); it != choices().end() && !property.contains("enum")) {
        property["enum"] = it->second;
    }
    if (!property.value("description", std::string{}).empty()) {
        return;
    }
    auto it = descriptions().find(own);
    if (it == descriptions().end()) {
        it = descriptions().find(argument);
    }
    if (it != descriptions().end()) {
        property["description"] = it->second;
    }
}

/// The kinds of the arguments that take more than one.
void give_type(json& property, const std::string& argument) {
    if (property.contains("type")) {
        return;
    }
    if (argument == "pad" || argument == "base_key" || argument.starts_with("key_") || argument == "root_key") {
        property["type"] = json::array({"integer", "string"}); // a number or a name
    } else if (argument == "params") {
        property["type"] = json::array({"object", "array"});
    } else if (argument == "value") { // a setting of any kind
        property["type"] = json::array({"string", "number", "boolean", "array", "object", "null"});
    }
}

} // namespace

void complete_tool_schemas(json& tools) {
    for (json& tool : tools) {
        json& properties = tool["inputSchema"]["properties"];
        if (!properties.is_object()) { // a strict client wants an object even without arguments
            properties = json::object();
        }
        const std::string name = tool.value("name", std::string{});
        for (auto& [argument, property] : properties.items()) {
            describe(property, name, argument);
            give_type(property, argument);
        }
    }
}

} // namespace baccan::ai
