#include "ai/mcp_refusals.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string_view>

namespace baccan::ai {
namespace {

using nlohmann::json;

constexpr std::size_t kListed = 24; ///< how many existing things a message names

std::string number_text(double value) {
    char buf[32]{};
    std::snprintf(buf, sizeof buf, "%g", value);
    return buf;
}

std::optional<std::uint32_t> id_of(const json& object, const char* key) {
    const auto it = object.find(key);
    if (it == object.end() || !it->is_number_integer() || it->get<std::int64_t>() < 0 ||
        it->get<std::int64_t>() > std::int64_t{0xFFFFFFFF}) {
        return std::nullopt;
    }
    return static_cast<std::uint32_t>(it->get<std::int64_t>());
}

const char* kind_text(core::TrackCategory kind) {
    switch (kind) {
    case core::TrackCategory::Instrument: return "instrument";
    case core::TrackCategory::Audio: return "audio";
    case core::TrackCategory::Aux: return "aux";
    case core::TrackCategory::Group: return "group";
    }
    return "track";
}

std::string tracks_text(const core::ProjectModel& project) {
    std::string out;
    std::size_t n = 0;
    for (const core::TrackModel& t : project.tracks) {
        if (n++ >= kListed) {
            out += ", ...";
            break;
        }
        out += (out.empty() ? "" : ", ") + std::to_string(t.track_id) + " \"" + t.name + "\" (" + kind_text(t.kind) +
               ")";
    }
    return out.empty() ? std::string("the project has no tracks") : out;
}

std::string clips_text(const core::TrackModel& track) {
    std::string out;
    std::size_t n = 0;
    for (const core::ClipModel& c : track.clips) {
        if (n++ >= kListed) {
            out += ", ...";
            break;
        }
        out += (out.empty() ? "" : ", ") + std::to_string(c.clip_id) + " \"" + c.name + "\" (" +
               (c.kind == core::ClipKind::Midi ? "midi" : "audio") + ", beats " + number_text(c.start_beat) + " to " +
               number_text(c.start_beat + c.length_beats) + ")";
    }
    return out.empty() ? std::string("it has no clips") : "its clips: " + out;
}

std::string missing_clip(const core::ProjectModel& project, std::uint32_t track_id, std::uint32_t clip_id) {
    const core::TrackModel* t = project.find_track(track_id);
    if (t == nullptr) {
        return "there is no track " + std::to_string(track_id) + ". Tracks: " + tracks_text(project);
    }
    return "track " + std::to_string(track_id) + " has no clip " + std::to_string(clip_id) + "; " + clips_text(*t);
}

/// Tools that may name track 0, the Master.
bool takes_master(std::string_view tool) {
    return tool.starts_with("plugin_") || tool.starts_with("mixer_") || tool.starts_with("automation_") ||
           tool.starts_with("midi_learn") || tool == "track_set_output";
}

/// Tools a frozen track refuses.
bool edits_content(std::string_view tool) {
    return tool.starts_with("clip_") || tool.starts_with("clips_") ||
           (tool.starts_with("midi_") && !tool.starts_with("midi_learn")) || tool.starts_with("plugin_load") ||
           tool.starts_with("plugin_set") || tool.starts_with("audio_") || tool.starts_with("sampler_") ||
           tool.starts_with("drums_") || tool.starts_with("player_") || tool.starts_with("tune_");
}

/// What a tool needs, said when nothing more precise was found.
const char* needs(std::string_view tool) {
    struct Entry {
        std::string_view tool;
        const char* text;
    };
    static constexpr Entry kNeeds[] = {
        {"track_bounce", "only a source track with clips (and, with clip_ids, those clips) can be rendered"},
        {"track_duplicate", "only instrument and audio tracks can be duplicated"},
        {"track_group", "only source and group tracks can be put into a group; give at least one"},
        {"track_set_output", "the output must be the Master (0) or a group track that does not make a loop; aux "
                             "tracks always go to the Master"},
        {"track_rename", "give a name that is not empty and differs from the current one"},
        {"mixer_set_strip", "give track_id (0 = Master) and at least one of gain_db, pan, mute, solo that changes"},
        {"send_set_routing", "the source must be a source or group track, the destination an aux track, with no loop"},
        {"plugin_set_sidechain", "the key must be a source track other than the effect's own, the slot must hold an "
                                 "effect with a key input, and the routing must not make a loop"},
        {"clip_delete", "the clip must exist on an unfrozen track"},
        {"clip_rename", "give a clip that exists and a new name"},
        {"clip_merge", "merging needs two or more clips of one track: MIDI clips, or audio clips that continue each "
                       "other seamlessly, and all playing or all muted"},
        {"clip_duplicate", "give clips that exist, and an offset that keeps them on the timeline"},
        {"clip_paste", "give clips that exist; MIDI clips go to instrument tracks, audio clips to audio tracks"},
        {"clip_set_audio_params", "gain and fades apply to audio clips, with fades no longer than the clip"},
        {"clip_create_audio", "audio clips go on audio tracks that are not frozen"},
        {"signature_set", "the numerator must be 1..32, the denominator 1, 2, 4, 8, 16 or 32, at a bar line"},
        {"signature_delete", "there is no time signature change at that beat"},
        {"tempo_set_point", "give a beat of 0 or more and a tempo of 20..999 BPM"},
        {"tempo_delete_point", "there is no tempo point at that beat"},
        {"marker_delete", "there is no such marker (project summary lists them)"},
        {"marker_add", "give a beat of 0 or more"},
        {"midi_quantize", "give a MIDI clip and a grid_beats above 0"},
        {"midi_set_glide", "give a MIDI clip and note_ids that are in it, with bend_start / bend_end in semitones"},
        {"midi_set_controller", "give a MIDI clip on an unfrozen track"},
        {"automation_clear_lane", "that track has no such automation lane (baccan://tracks/{id} lists them)"},
        {"ai_audio_to_midi", "the source must be an audio clip with audible pitched material, the target an "
                             "instrument track"},
        {"midi_export", "the file must end in .mid or .midi and its folder must exist and be writable"},
        {"export_stems", "the folder cannot be created or written, or the format is not available"},
        {"plugin_save_preset", "the slot must hold a plugin and the name must not be empty"},
        {"plugin_delete_preset", "there is no user preset of that name (factory presets cannot be deleted)"},
        {"track_arm", "only audio and instrument tracks can be armed"},
        {"command_undo", "there is nothing to undo"},
        {"command_redo", "there is nothing to redo"},
    };
    for (const Entry& e : kNeeds) {
        if (e.tool == tool) {
            return e.text;
        }
    }
    return "the application refused these values; check the ids against baccan://project/summary and the ranges in "
           "the tool's description";
}

} // namespace

bool already_as_asked(const std::string& tool, const json& args, const core::CommandBus& bus) {
    if (!args.is_object()) {
        return false;
    }
    const core::ProjectModel& project = bus.model();
    const auto number = [&args](const char* key, double fallback) {
        const auto it = args.find(key);
        return it != args.end() && it->is_number() ? it->get<double>() : fallback;
    };
    const auto text = [&args](const char* key) -> std::optional<std::string> {
        const auto it = args.find(key);
        return it != args.end() && it->is_string() ? std::optional(it->get<std::string>()) : std::nullopt;
    };
    const auto track_id = id_of(args, "track_id");
    const core::TrackModel* track = track_id.has_value() ? project.find_track(*track_id) : nullptr;
    const auto clip_id = id_of(args, "clip_id");
    const core::ClipModel* clip = track != nullptr && clip_id ? project.find_clip(*track_id, *clip_id) : nullptr;
    const double beat = number("beat", 0.0);
    if (tool == "signature_set") {
        const int num = static_cast<int>(number("numerator", 4));
        const int den = static_cast<int>(number("denominator", 4));
        if (beat < 1e-6) {
            return project.transport.time_sig_num == num && project.transport.time_sig_den == den;
        }
        return std::ranges::any_of(project.transport.signature_points, [&](const core::SignaturePoint& p) {
            return std::fabs(p.beat - beat) < 1e-6 && p.num == num && p.den == den;
        });
    }
    if (tool == "tempo_set_point") {
        const double bpm = number("bpm", 0.0);
        if (beat < 1e-6) {
            return std::fabs(project.transport.bpm - bpm) < 1e-9 && !args.contains("ramp");
        }
        const auto ramp = args.find("ramp");
        return std::ranges::any_of(project.transport.tempo_points, [&](const core::TempoPoint& p) {
            return std::fabs(p.beat - beat) < 1e-6 && std::fabs(p.bpm - bpm) < 1e-9 &&
                   p.ramp == (ramp != args.end() && ramp->is_boolean() && ramp->get<bool>());
        });
    }
    if (tool == "marker_update") {
        const auto id = id_of(args, "marker_id");
        const core::MarkerModel* marker = id ? project.find_marker(*id) : nullptr;
        if (marker == nullptr || (!args.contains("beat") && !args.contains("name") && !args.contains("color"))) {
            return false;
        }
        return std::fabs(number("beat", marker->beat) - marker->beat) < 1e-9 &&
               text("name").value_or(marker->name) == marker->name &&
               number("color", marker->color_rgba) == static_cast<double>(marker->color_rgba);
    }
    if (tool == "track_rename") {
        return track != nullptr && text("name") == std::optional(track->name);
    }
    if (tool == "clip_rename") {
        return clip != nullptr && text("name") == std::optional(clip->name);
    }
    if (tool == "track_set_output") {
        const auto output = id_of(args, "output_track_id");
        return track != nullptr && output && track->output_track_id == *output;
    }
    if (tool == "clip_trim_start") {
        return clip != nullptr && !track->frozen && std::fabs(number("new_start_beat", -1.0) - clip->start_beat) < 1e-9;
    }
    if (tool == "midi_set_controller") {
        const auto points = args.find("points");
        return clip != nullptr && !track->frozen && clip->kind == core::ClipKind::Midi && points != args.end() &&
               points->is_array() && points->empty() && clip->controllers.empty();
    }
    return false;
}

std::string explain_refusal(const std::string& tool, const json& args, const core::CommandBus& bus) {
    const core::ProjectModel& project = bus.model();
    if (tool == "command_undo" || tool == "command_redo") {
        return needs(tool);
    }
    const json empty = json::object();
    const json& a = args.is_object() ? args : empty;

    for (const char* key : {"track_id", "source_track_id", "aux_track_id", "target_track_id", "sidechain_track_id",
                            "output_track_id"}) {
        const auto id = id_of(a, key);
        if (!id.has_value() || (*id == 0U && takes_master(tool))) {
            continue;
        }
        if (project.find_track(*id) == nullptr) {
            return "there is no track " + std::to_string(*id) + " (" + key + "). Tracks: " + tracks_text(project);
        }
    }
    const auto track_id = id_of(a, "track_id");
    const core::TrackModel* track = track_id.has_value() ? project.find_track(*track_id) : nullptr;

    if (tool == "midi_learn_remove") {
        std::string listed;
        for (const core::MidiMappingModel& m : project.midi_mappings) {
            listed += (listed.empty() ? "" : ", ") + std::to_string(m.mapping_id) + " (CC " +
                      std::to_string(static_cast<int>(m.cc)) + ")";
        }
        if (listed.empty()) {
            return "the project has no MIDI mappings to remove";
        }
        return "there is no such MIDI mapping. Mappings: " + listed;
    }
    if (tool == "tempo_move_point") {
        std::string listed;
        for (const core::TempoPoint& p : project.transport.tempo_points) {
            listed += (listed.empty() ? "" : ", ") + number_text(p.beat);
        }
        const auto from = a.find("from_beat");
        const bool there = from != a.end() && from->is_number() &&
                           std::ranges::any_of(project.transport.tempo_points, [&](const core::TempoPoint& p) {
                               return std::fabs(p.beat - from->get<double>()) < 1e-6;
                           });
        if (!there) {
            return "there is no tempo point at from_beat" +
                   (listed.empty() ? std::string(": the project has none (tempo_set_point adds one)")
                                   : ". Points are at beats " + listed);
        }
        return "to_beat must be above 0 and free of another tempo point, and something must change. Points are at "
               "beats " + listed;
    }

    if (tool == "track_freeze" && track != nullptr) {
        return track->frozen            ? std::string("the track is already frozen")
               : !track->is_source()    ? std::string("only instrument and audio tracks can be frozen")
               : track->clips.empty()   ? std::string("the track has no clips to render")
                                        : std::string("the track could not be rendered");
    }
    if (tool == "track_unfreeze" && track != nullptr) {
        return "the track is not frozen";
    }
    if (track != nullptr && track->frozen && edits_content(tool)) {
        return "track " + std::to_string(track->track_id) + " is frozen: unfreeze it first (track_unfreeze)";
    }
    if (track != nullptr) {
        if (const auto clip = id_of(a, "clip_id"); clip && project.find_clip(track->track_id, *clip) == nullptr) {
            return missing_clip(project, track->track_id, *clip);
        }
        if (const auto ids = a.find("clip_ids"); ids != a.end() && ids->is_array()) {
            for (const json& id : *ids) {
                if (id.is_number_unsigned() &&
                    project.find_clip(track->track_id, id.get<std::uint32_t>()) == nullptr) {
                    return missing_clip(project, track->track_id, id.get<std::uint32_t>());
                }
            }
        }
    }
    if (const auto clips = a.find("clips"); clips != a.end() && clips->is_array()) {
        for (const json& ref : *clips) {
            if (!ref.is_object()) {
                return "clips is a list of {track_id, clip_id}";
            }
            const auto t = id_of(ref, "track_id");
            const auto c = id_of(ref, "clip_id");
            if (!t || !c) {
                return "clips is a list of {track_id, clip_id}";
            }
            if (project.find_clip(*t, *c) == nullptr) {
                return missing_clip(project, *t, *c);
            }
            if (project.find_track(*t)->frozen && edits_content(tool)) {
                return "track " + std::to_string(*t) + " is frozen: unfreeze it first (track_unfreeze)";
            }
        }
    }
    if (const auto marker = id_of(a, "marker_id"); marker && project.find_marker(*marker) == nullptr) {
        std::string listed;
        for (const core::MarkerModel& m : project.markers) {
            listed += (listed.empty() ? "" : ", ") + std::to_string(m.marker_id) + " \"" + m.name + "\"";
        }
        return "there is no marker " + std::to_string(*marker) +
               (listed.empty() ? std::string(": the project has none") : ". Markers: " + listed);
    }
    if (track != nullptr) {
        const auto clip = id_of(a, "clip_id");
        const core::ClipModel* c = clip ? project.find_clip(track->track_id, *clip) : nullptr;
        if (const auto ids = a.find("note_ids"); c != nullptr && ids != a.end() && ids->is_array()) {
            for (const json& id : *ids) {
                if (id.is_number_unsigned() && std::ranges::none_of(c->notes, [&](const core::MidiNote& n) {
                        return n.note_id == id.get<std::uint32_t>();
                    })) {
                    return "the clip has no note " + id.dump() + " (baccan://tracks/{id} lists the notes)";
                }
            }
        }
    }
    return needs(tool);
}

} // namespace baccan::ai
