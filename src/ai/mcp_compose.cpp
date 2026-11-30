#include "ai/mcp_compose.hpp"

#include "ai/mcp_refusals.hpp"
#include "core/sampler_zones.hpp"
#include "core/demo_projects.hpp"
#include "core/project_io.hpp"
#include "core/project_session.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <vector>

namespace baccan::ai {
namespace {

using nlohmann::json;

constexpr double kMaxBeat = 1e7;
constexpr double kMinNoteBeats = 0.0625;
constexpr double kMinClipBeats = 0.25;

ComposeReply fail(std::string why) {
    return {json{{"ok", false}, {"error", std::move(why)}}, true};
}

/// Reads typed arguments; the first thing wrong is remembered.
struct Reader {
    const json& object;
    std::string where; ///< prefix of messages, e.g. "notes[2]."
    std::string problem{};

    void complain(const std::string& why) {
        if (problem.empty()) {
            problem = where + why;
        }
    }
    std::optional<double> number(const char* key, double low, double high) {
        const auto it = object.find(key);
        if (it == object.end()) {
            return std::nullopt;
        }
        if (!it->is_number() || !std::isfinite(it->get<double>()) || it->get<double>() < low ||
            it->get<double>() > high) {
            complain(std::string(key) + " " + it->dump() + " must be a number from " + json(low).dump() + " to " +
                     json(high).dump());
            return std::nullopt;
        }
        return it->get<double>();
    }
    std::optional<std::int64_t> whole(const char* key, std::int64_t low, std::int64_t high) {
        const auto it = object.find(key);
        if (it == object.end()) {
            return std::nullopt;
        }
        if (!it->is_number_integer() || it->get<std::int64_t>() < low || it->get<std::int64_t>() > high) {
            complain(std::string(key) + " " + it->dump() + " must be a whole number from " + std::to_string(low) +
                     " to " + std::to_string(high));
            return std::nullopt;
        }
        return it->get<std::int64_t>();
    }
    bool flag(const char* key) {
        const auto it = object.find(key);
        if (it == object.end()) {
            return false;
        }
        if (!it->is_boolean()) {
            complain(std::string(key) + " must be true or false");
            return false;
        }
        return it->get<bool>();
    }
    void only(std::initializer_list<std::string_view> allowed) {
        for (const auto& [key, value] : object.items()) {
            if (std::ranges::find(allowed, std::string_view(key)) == allowed.end()) {
                complain("unknown field \"" + key + "\"");
            }
        }
    }
};

json note_json(const core::MidiNote& n) {
    json out{{"note_id", n.note_id},
             {"pitch", n.pitch},
             {"velocity", n.velocity},
             {"start_beat", n.start_beat},
             {"length_beats", n.length_beats}};
    if (n.has_glide()) {
        out["bend_start"] = n.bend_start;
        out["bend_end"] = n.bend_end;
    }
    return out;
}

struct Target {
    std::uint32_t track_id = 0;
    std::uint32_t clip_id = 0;
    const core::ClipModel* clip = nullptr;
};

/// The MIDI clip a note tool works on, unfrozen.
std::optional<Target> midi_clip(const std::string& tool, const json& args, const core::CommandBus& bus,
                                std::string& why) {
    Reader r{args, {}};
    const auto track = r.whole("track_id", 0, 0xFFFFFFFFLL);
    const auto clip = r.whole("clip_id", 0, 0xFFFFFFFFLL);
    if (!track || !clip) {
        why = r.problem.empty() ? "track_id and clip_id are required" : r.problem;
        return std::nullopt;
    }
    Target out{static_cast<std::uint32_t>(*track), static_cast<std::uint32_t>(*clip), nullptr};
    out.clip = bus.model().find_clip(out.track_id, out.clip_id);
    const core::TrackModel* owner = bus.model().find_track(out.track_id);
    if (out.clip == nullptr || (owner != nullptr && owner->frozen)) {
        why = explain_refusal(tool, args, bus);
        return std::nullopt;
    }
    if (out.clip->kind != core::ClipKind::Midi) {
        why = "that is an audio clip: notes belong to MIDI clips";
        return std::nullopt;
    }
    return out;
}

/// The fields of one note, over `note`. `required`: pitch, start and length must be given.
std::string read_note(const json& given, core::MidiNote& note, bool required, const std::string& where) {
    if (!given.is_object()) {
        return where + " is not a note object";
    }
    json item = given;
    if (const auto name = item.find("pitch"); name != item.end() && name->is_string()) { // "C5", "f#3"
        const std::optional<int> key = core::parse_note(name->get<std::string>());
        if (!key.has_value()) {
            return where + ".pitch " + name->dump() + " is not a note: give 0..127 or a name such as C4 or F#3";
        }
        *name = *key;
    }
    Reader r{item, where + "."};
    r.only({"note_id", "pitch", "velocity", "start_beat", "length_beats", "bend_start", "bend_end"});
    const auto pitch = r.whole("pitch", 0, 127);
    const auto velocity = r.whole("velocity", 1, 127);
    const auto start = r.number("start_beat", 0.0, kMaxBeat);
    const auto length = r.number("length_beats", kMinNoteBeats, kMaxBeat);
    const auto bend_start = r.number("bend_start", -core::kMaxGlideSemitones, core::kMaxGlideSemitones);
    const auto bend_end = r.number("bend_end", -core::kMaxGlideSemitones, core::kMaxGlideSemitones);
    if (required && (!pitch || !start || !length)) {
        r.complain("pitch, start_beat and length_beats are required");
    }
    note.pitch = static_cast<std::uint8_t>(pitch.value_or(note.pitch));
    note.velocity = static_cast<std::uint8_t>(velocity.value_or(note.velocity));
    note.start_beat = start.value_or(note.start_beat);
    note.length_beats = length.value_or(note.length_beats);
    note.bend_start = static_cast<float>(bend_start.value_or(note.bend_start));
    note.bend_end = static_cast<float>(bend_end.value_or(note.bend_end));
    return r.problem;
}

ComposeReply add_notes(const json& args, ComposeContext& ctx) {
    std::string why;
    const auto target = midi_clip("midi_add_notes", args, ctx.bus, why);
    if (!target) {
        return fail(why);
    }
    const auto list = args.find("notes");
    if (list == args.end() || !list->is_array() || list->empty()) {
        return fail("notes is required: [{pitch, start_beat, length_beats, velocity?}], beats from the clip's start");
    }
    std::vector<core::MidiNote> notes;
    std::size_t outside = 0;
    for (const json& item : *list) {
        core::MidiNote note;
        note.velocity = 100;
        why = read_note(item, note, true, "notes[" + std::to_string(notes.size()) + "]");
        if (!why.empty()) {
            return fail(why);
        }
        outside += note.start_beat >= target->clip->length_beats ? 1U : 0U;
        notes.push_back(note);
    }
    const std::vector<std::uint32_t> ids = ctx.bus.add_midi_notes(target->track_id, target->clip_id, notes);
    if (ids.empty()) {
        return fail(explain_refusal("midi_add_notes", args, ctx.bus));
    }
    json out{{"ok", true}, {"note_ids", ids}};
    if (outside > 0) {
        out["outside_clip"] = outside; // they sound only after clip_set_length makes the clip reach them
    }
    return {std::move(out), false};
}

/// `note_ids` (omitted: every note) as pointers into the clip; false names the missing one.
bool selected_notes(const json& args, const core::ClipModel& clip, std::vector<core::MidiNote>& out,
                    std::string& why) {
    const auto ids = args.find("note_ids");
    if (ids == args.end()) {
        out = clip.notes;
        return true;
    }
    if (!ids->is_array() || ids->empty()) {
        why = "note_ids is a list of note ids";
        return false;
    }
    for (const json& id : *ids) {
        const auto found = std::ranges::find_if(clip.notes, [&](const core::MidiNote& n) {
            return id.is_number_unsigned() && n.note_id == id.get<std::uint32_t>();
        });
        if (found == clip.notes.end()) {
            why = "the clip has no note " + id.dump() + " (baccan://tracks/{id} lists the notes)";
            return false;
        }
        out.push_back(*found);
    }
    return true;
}

ComposeReply update_notes(const json& args, ComposeContext& ctx) {
    std::string why;
    const auto target = midi_clip("midi_update_notes", args, ctx.bus, why);
    if (!target) {
        return fail(why);
    }
    std::vector<core::MidiNote> notes;
    const auto list = args.find("notes");
    if (list != args.end()) { // each note with its own new values
        if (!list->is_array() || list->empty()) {
            return fail("notes is a list of {note_id, and the fields to change}");
        }
        for (const char* other : {"note_ids", "transpose", "move_beats", "velocity_delta", "velocity", "length_beats"}) {
            if (args.contains(other)) {
                return fail(std::string("give notes (each with its own new values) or one change for a selection, not "
                                        "both: ") +
                            other + " cannot go with notes");
            }
        }
        for (const json& item : *list) {
            const auto id = item.is_object() ? item.find("note_id") : item.end();
            if (!item.is_object() || id == item.end() || !id->is_number_unsigned()) {
                return fail("every entry of notes needs note_id");
            }
            const auto found = std::ranges::find_if(target->clip->notes, [&](const core::MidiNote& n) {
                return n.note_id == id->get<std::uint32_t>();
            });
            if (found == target->clip->notes.end()) {
                return fail("the clip has no note " + id->dump());
            }
            core::MidiNote note = *found;
            why = read_note(item, note, false, "notes[" + std::to_string(notes.size()) + "]");
            if (!why.empty()) {
                return fail(why);
            }
            notes.push_back(note);
        }
    } else { // one change for a selection
        if (!selected_notes(args, *target->clip, notes, why)) {
            return fail(why);
        }
        Reader r{args, {}};
        const auto transpose = r.whole("transpose", -127, 127);
        const auto move = r.number("move_beats", -kMaxBeat, kMaxBeat);
        const auto velocity_delta = r.whole("velocity_delta", -127, 127);
        const auto velocity = r.whole("velocity", 1, 127);
        const auto length = r.number("length_beats", kMinNoteBeats, kMaxBeat);
        if (!r.problem.empty()) {
            return fail(r.problem);
        }
        if (!transpose && !move && !velocity_delta && !velocity && !length) {
            return fail("give notes (one entry per note) or a change: transpose, move_beats, velocity_delta, "
                        "velocity or length_beats");
        }
        for (core::MidiNote& n : notes) {
            const std::int64_t pitch = n.pitch + transpose.value_or(0);
            const double start = n.start_beat + move.value_or(0.0);
            if (pitch < 0 || pitch > 127) {
                return fail("transpose would move note " + std::to_string(n.note_id) + " outside 0..127");
            }
            if (start < -1e-9) {
                return fail("move_beats would move note " + std::to_string(n.note_id) + " before the clip's start");
            }
            n.pitch = static_cast<std::uint8_t>(pitch);
            n.start_beat = std::max(0.0, start);
            n.velocity = static_cast<std::uint8_t>(std::clamp<std::int64_t>(
                velocity.value_or(n.velocity + velocity_delta.value_or(0)), 1, 127));
            n.length_beats = length.value_or(n.length_beats);
        }
    }
    const bool changed = !notes.empty() && ctx.bus.update_midi_notes(target->track_id, target->clip_id, notes);
    json after = json::array();
    if (const core::ClipModel* clip = ctx.bus.model().find_clip(target->track_id, target->clip_id)) {
        for (const core::MidiNote& wanted : notes) {
            for (const core::MidiNote& n : clip->notes) {
                if (n.note_id == wanted.note_id) {
                    after.push_back(note_json(n));
                }
            }
        }
    }
    return {json{{"ok", true}, {"changed", changed}, {"notes", std::move(after)}}, false};
}

ComposeReply delete_notes(const json& args, ComposeContext& ctx) {
    std::string why;
    const auto target = midi_clip("midi_delete_notes", args, ctx.bus, why);
    if (!target) {
        return fail(why);
    }
    Reader r{args, {}};
    const bool all = r.flag("all");
    if (!r.problem.empty()) {
        return fail(r.problem);
    }
    if (all == args.contains("note_ids")) {
        return fail("give note_ids, or all: true to empty the clip");
    }
    std::vector<core::MidiNote> notes;
    if (!selected_notes(args, *target->clip, notes, why)) {
        return fail(why);
    }
    std::vector<std::uint32_t> ids;
    for (const core::MidiNote& n : notes) {
        ids.push_back(n.note_id);
    }
    if (ids.empty() || !ctx.bus.delete_midi_notes(target->track_id, target->clip_id, ids)) {
        return fail(ids.empty() ? std::string("the clip has no notes")
                                : explain_refusal("midi_delete_notes", args, ctx.bus));
    }
    return {json{{"ok", true}, {"deleted", ids.size()}}, false};
}

/// One point of a controller curve, as dragging it in the piano roll does.
ComposeReply edit_controller_point(const json& args, ComposeContext& ctx) {
    std::string why;
    const auto target = midi_clip("midi_edit_controller_point", args, ctx.bus, why);
    if (!target) {
        return fail(why);
    }
    if (ctx.bus.model().find_track(target->track_id)->frozen) {
        return fail("track " + std::to_string(target->track_id) + " is frozen: unfreeze it first (track_unfreeze)");
    }
    const auto action = args.find("action");
    const std::string what = action != args.end() && action->is_string() ? action->get<std::string>() : "";
    if (what != "add" && what != "move" && what != "delete") {
        return fail("action is add, move or delete");
    }
    const auto kind_arg = args.find("kind");
    const std::string kind_name = kind_arg != args.end() && kind_arg->is_string() ? kind_arg->get<std::string>() : "cc";
    if (kind_name != "cc" && kind_name != "pitch_bend" && kind_name != "channel_pressure") {
        return fail("kind is cc, pitch_bend or channel_pressure");
    }
    const core::ControllerKind kind = kind_name == "pitch_bend"         ? core::ControllerKind::PitchBend
                                      : kind_name == "channel_pressure" ? core::ControllerKind::ChannelPressure
                                                                        : core::ControllerKind::CC;
    Reader r{args, {}};
    const auto number = r.whole("number", 0, 127);
    const auto beat = r.number("beat", 0.0, kMaxBeat);
    const auto value = r.number("value", 0.0, 1.0);
    const auto point_id = r.whole("point_id", 1, 0xFFFFFFFFLL);
    if (!r.problem.empty()) {
        return fail(r.problem);
    }
    if (kind == core::ControllerKind::CC && !number) {
        return fail("a cc curve needs number, the controller (1 mod wheel, 11 expression, 64 sustain)");
    }
    const auto num = static_cast<std::uint8_t>(kind == core::ControllerKind::CC ? *number : 0);
    if (what == "add") {
        if (!beat || !value) {
            return fail("add needs beat (from the clip's start) and value (0..1)");
        }
        const std::uint32_t made = ctx.bus.add_controller_point(target->track_id, target->clip_id, kind, num, *beat,
                                                                static_cast<float>(*value));
        if (made == 0) {
            return fail("the point could not be added");
        }
        return {json{{"ok", true}, {"point_id", made}}, false};
    }
    const core::ControllerPoint* found = nullptr;
    for (const core::ControllerLane& lane : target->clip->controllers) {
        if (lane.kind == kind && lane.number == num) {
            for (const core::ControllerPoint& p : lane.points) {
                if (point_id && p.point_id == *point_id) {
                    found = &p;
                }
            }
        }
    }
    if (found == nullptr) {
        return fail("give point_id, a point of that curve (baccan://tracks/{id} lists them under controllers)");
    }
    const std::uint32_t id = found->point_id;
    if (what == "delete") {
        if (!ctx.bus.delete_controller_point(target->track_id, target->clip_id, kind, num, id)) {
            return fail("the point could not be deleted");
        }
        return {json{{"ok", true}, {"point_id", id}}, false};
    }
    if (!beat && !value) {
        return fail("move needs beat and / or value");
    }
    const bool changed = ctx.bus.move_controller_point(
        target->track_id, target->clip_id, kind, num, id, beat.value_or(found->beat),
        value ? static_cast<float>(*value) : found->value);
    return {json{{"ok", true}, {"point_id", id}, {"changed", changed}}, false};
}

/// `clips` ([{track_id, clip_id}]) or the single `track_id` + `clip_id`; every one must exist.
bool clip_list(const std::string& tool, const json& args, const core::CommandBus& bus,
               std::vector<core::CommandBus::ClipRef>& out, std::string& why) {
    json list = args.value("clips", json::array());
    if (!args.contains("clips")) {
        list = json::array({json{{"track_id", args.value("track_id", json())}, {"clip_id", args.value("clip_id", json())}}});
    }
    if (!list.is_array() || list.empty()) {
        why = "give clips ([{track_id, clip_id}]) or track_id and clip_id";
        return false;
    }
    for (const json& ref : list) {
        Reader r{ref.is_object() ? ref : json::object(), {}};
        const auto track = r.whole("track_id", 0, 0xFFFFFFFFLL);
        const auto clip = r.whole("clip_id", 0, 0xFFFFFFFFLL);
        if (!ref.is_object() || !track || !clip) {
            why = "every clip needs track_id and clip_id";
            return false;
        }
        const auto t = static_cast<std::uint32_t>(*track);
        const auto c = static_cast<std::uint32_t>(*clip);
        const core::ClipModel* model = bus.model().find_clip(t, c);
        const core::TrackModel* owner = bus.model().find_track(t);
        if (model == nullptr || owner->frozen) {
            why = explain_refusal(tool, json{{"track_id", t}, {"clip_id", c}}, bus);
            return false;
        }
        if (std::ranges::none_of(out, [&](const auto& o) { return o.track_id == t && o.clip_id == c; })) {
            out.push_back({t, c, model->start_beat});
        }
    }
    return true;
}

ComposeReply move_clips(const json& args, ComposeContext& ctx) {
    std::vector<core::CommandBus::ClipRef> clips;
    std::string why;
    if (!clip_list("clip_move", args, ctx.bus, clips, why)) {
        return fail(why);
    }
    Reader r{args, {}};
    const auto delta = r.number("delta_beats", -kMaxBeat, kMaxBeat);
    const auto at = r.number("at_beat", 0.0, kMaxBeat);
    const auto target = r.whole("target_track_id", 1, 0xFFFFFFFFLL);
    if (!r.problem.empty()) {
        return fail(r.problem);
    }
    if (delta && at) {
        return fail("give delta_beats or at_beat, not both");
    }
    if (!delta && !at && !target) {
        return fail("give delta_beats, at_beat (where the earliest clip goes) and / or target_track_id");
    }
    double earliest = kMaxBeat;
    for (const auto& c : clips) {
        earliest = std::min(earliest, c.start_beat);
    }
    const double shift = at ? *at - earliest : delta.value_or(0.0);
    if (earliest + shift < -1e-9) {
        return fail("that would move a clip before beat 0");
    }
    std::vector<core::CommandBus::ClipMove> moves;
    for (const auto& c : clips) {
        const auto to = static_cast<std::uint32_t>(target.value_or(c.track_id));
        const core::TrackModel* destination = ctx.bus.model().find_track(to);
        const core::ClipModel* clip = ctx.bus.model().find_clip(c.track_id, c.clip_id);
        if (destination == nullptr) {
            return fail(explain_refusal("clip_move", json{{"target_track_id", to}}, ctx.bus));
        }
        const bool fits = clip->kind == core::ClipKind::Midi ? destination->kind == core::TrackCategory::Instrument
                                                             : destination->kind == core::TrackCategory::Audio;
        if (!fits || destination->frozen) {
            return fail("clip " + std::to_string(c.clip_id) + " cannot go to track " + std::to_string(to) +
                        ": MIDI clips go on instrument tracks, audio clips on audio tracks, never on a frozen one");
        }
        moves.push_back({c.track_id, c.clip_id, to, std::max(0.0, c.start_beat + shift)});
    }
    const bool changed = ctx.bus.relocate_clips(moves);
    json placed = json::array();
    for (const auto& m : moves) {
        placed.push_back({{"track_id", m.to_track_id}, {"clip_id", m.clip_id}, {"start_beat", m.start_beat}});
    }
    return {json{{"ok", true}, {"changed", changed}, {"clips", std::move(placed)}}, false};
}

ComposeReply set_clip_length(const json& args, ComposeContext& ctx) {
    std::vector<core::CommandBus::ClipRef> clips;
    std::string why;
    if (!clip_list("clip_set_length", args, ctx.bus, clips, why)) {
        return fail(why);
    }
    Reader r{args, {}};
    const auto length = r.number("length_beats", kMinClipBeats, kMaxBeat);
    if (!length) {
        return fail(r.problem.empty() ? "length_beats is required (at least 0.25)" : r.problem);
    }
    if (clips.size() != 1) {
        return fail("one clip at a time: track_id and clip_id");
    }
    const bool changed =
        ctx.bus.move_resize_clip(clips[0].track_id, clips[0].clip_id, clips[0].start_beat, *length);
    return {json{{"ok", true}, {"changed", changed}, {"start_beat", clips[0].start_beat}, {"length_beats", *length}},
            false};
}

ComposeReply delete_clips(const json& args, ComposeContext& ctx) {
    std::vector<core::CommandBus::ClipRef> clips;
    std::string why;
    if (!clip_list("clips_delete", args, ctx.bus, clips, why)) {
        return fail(why);
    }
    if (!ctx.bus.delete_clips(clips)) {
        return fail(explain_refusal("clips_delete", args, ctx.bus));
    }
    return {json{{"ok", true}, {"deleted", clips.size()}}, false};
}

json project_summary(const core::ProjectModel& project) {
    json tracks = json::array();
    for (const core::TrackModel& t : project.tracks) {
        tracks.push_back({{"track_id", t.track_id}, {"name", t.name}});
    }
    return json{{"ok", true}, {"bpm", project.transport.bpm}, {"tracks", std::move(tracks)}};
}

ComposeReply change_project(const std::string& name, const json& args, ComposeContext& ctx) {
    Reader r{args, {}};
    const bool discard = r.flag("discard_changes");
    if (!r.problem.empty()) {
        return fail(r.problem);
    }
    const bool modified = ctx.host.modified ? ctx.host.modified() : ctx.bus.revision() != ctx.saved_revision;
    if (modified && !discard) {
        return fail("the open project has unsaved changes: save it first (project_save), or pass discard_changes: "
                    "true to lose them");
    }
    std::string error;
    if (name == "project_open") {
        const auto path = args.find("path");
        if (path == args.end() || !path->is_string() || path->get<std::string>().empty()) {
            return fail("path is required (a .baccan file)");
        }
        std::error_code ec;
        const std::filesystem::path file = std::filesystem::absolute(path->get<std::string>(), ec);
        if (ctx.host.open_async && ctx.defer) { // read in the background, answered once it is open
            if (ToolFinisher finish = ctx.defer()) {
                ctx.host.open_async(file, [finish, file, &bus = ctx.bus, &rev = ctx.saved_revision,
                                           &saved = ctx.saved_file](bool ok, const std::string& why) {
                    if (!ok) {
                        finish(json{{"ok", false}, {"error", why.empty() ? "the project cannot be opened" : why}}, true);
                        return;
                    }
                    saved = file;
                    rev = bus.revision();
                    finish(project_summary(bus.model()), false);
                });
                return {json::object(), false, true};
            }
        }
        if (ctx.host.open) {
            if (!ctx.host.open(file, error)) {
                return fail(error.empty() ? "the project cannot be opened" : error);
            }
        } else {
            auto loaded = core::load_project_file(file, &error);
            if (!loaded.has_value()) {
                return fail(error.empty() ? "the project cannot be opened" : error);
            }
            ctx.bus.reset_model(std::move(*loaded));
        }
        ctx.saved_file = file;
    } else {
        const auto demo_arg = args.find("demo");
        const std::string demo = demo_arg != args.end() && demo_arg->is_string() ? demo_arg->get<std::string>() : "";
        std::string ids;
        bool known = demo.empty();
        for (const core::DemoSong& song : core::demo_catalog()) {
            ids += (ids.empty() ? "" : ", ") + std::string(song.id);
            known = known || demo == song.id;
        }
        if (!known) {
            return fail("unknown demo \"" + demo + "\". Demos: " + ids);
        }
        if (ctx.host.create_async && ctx.defer) {
            if (ToolFinisher finish = ctx.defer()) {
                ctx.host.create_async(demo, [finish, &bus = ctx.bus, &rev = ctx.saved_revision,
                                             &saved = ctx.saved_file](bool ok, const std::string& why) {
                    if (!ok) {
                        finish(json{{"ok", false}, {"error", why.empty() ? "the project cannot be started" : why}}, true);
                        return;
                    }
                    saved.clear();
                    rev = bus.revision();
                    finish(project_summary(bus.model()), false);
                });
                return {json::object(), false, true};
            }
        }
        if (ctx.host.create) {
            if (!ctx.host.create(demo, error)) {
                return fail(error.empty() ? "the project cannot be started" : error);
            }
        } else if (demo.empty()) {
            ctx.bus.reset_model(core::make_empty_project());
        } else {
            return fail("demo songs need the application");
        }
    }
    ctx.saved_revision = ctx.bus.revision();
    if (name == "project_new") {
        ctx.saved_file.clear();
    }
    return {project_summary(ctx.bus.model()), false};
}

constexpr std::array<std::string_view, 9> kTools{"midi_add_notes", "midi_update_notes", "midi_delete_notes",
                                                 "clip_move",      "clip_set_length",   "clips_delete",
                                                 "project_new",    "project_open",      "midi_edit_controller_point"};

} // namespace

void append_compose_tools(json& tools) {
    const json integer{{"type", "integer"}};
    const json number{{"type", "number"}};
    const json flag{{"type", "boolean"}};
    const json text{{"type", "string"}};
    const json ids{{"type", "array"}, {"items", integer}};
    const json refs{{"type", "array"},
                    {"items", {{"type", "object"}, {"properties", {{"track_id", integer}, {"clip_id", integer}}}}}};
    const json notes{{"type", "array"},
                     {"items",
                      {{"type", "object"},
                       {"properties",
                        {{"note_id", integer},
                         {"pitch", {{"type", json::array({"integer", "string"})},
                                    {"description", "0..127 or a name (60 = C4)"}}},
                         {"velocity", integer}, {"start_beat", number},
                         {"length_beats", number}, {"bend_start", number}, {"bend_end", number}}}}}};
    const auto tool = [&](const char* name, const char* description, json properties, json required) {
        tools.push_back(json{
            {"name", name},
            {"description", description},
            {"inputSchema",
             {{"type", "object"}, {"required", std::move(required)}, {"properties", std::move(properties)}}},
        });
    };
    tool("midi_add_notes",
         "Adds notes to a MIDI clip, one undo step; returns their note_ids. A note: pitch 0..127 or a name (60 = C4), "
         "start_beat and length_beats counted from the clip's start, velocity 1..127 (default 100), optional "
         "bend_start / bend_end (a glide, in semitones).",
         {{"track_id", integer}, {"clip_id", integer}, {"notes", notes}},
         json::array({"track_id", "clip_id", "notes"}));
    tool("midi_update_notes",
         "Edits notes of a MIDI clip, one undo step, keeping their ids. Either notes ([{note_id, fields to "
         "change}]), or one change for note_ids (omitted: every note): transpose (semitones), move_beats, "
         "velocity_delta, velocity, length_beats. Returns the notes as they are afterwards.",
         {{"track_id", integer}, {"clip_id", integer}, {"notes", notes}, {"note_ids", ids},
          {"transpose", integer}, {"move_beats", number}, {"velocity_delta", integer}, {"velocity", integer},
          {"length_beats", number}},
         json::array({"track_id", "clip_id"}));
    tool("midi_delete_notes", "Deletes notes of a MIDI clip (note_ids, or all: true), one undo step.",
         {{"track_id", integer}, {"clip_id", integer}, {"note_ids", ids}, {"all", flag}},
         json::array({"track_id", "clip_id"}));
    tool("midi_edit_controller_point",
         "One point of a controller curve in a MIDI clip: action add (beat from the clip's start, value 0..1; a point "
         "already there is changed), move or delete (point_id). kind cc (with number), pitch_bend (0.5 = centre) or "
         "channel_pressure. midi_set_controller replaces a whole curve.",
         {{"track_id", integer}, {"clip_id", integer},
          {"action", {{"type", "string"}, {"enum", json::array({"add", "move", "delete"})}}},
          {"kind", {{"type", "string"}, {"enum", json::array({"cc", "pitch_bend", "channel_pressure"})}}},
          {"number", integer}, {"point_id", integer}, {"beat", number}, {"value", number}},
         json::array({"track_id", "clip_id", "action"}));
    tool("clip_move",
         "Moves clips (clips, or track_id and clip_id) in time and / or to another track, keeping their ids, one "
         "undo step: delta_beats shifts them, at_beat puts the earliest there; target_track_id sends them all to "
         "that track (MIDI to instrument tracks, audio to audio tracks).",
         {{"clips", refs}, {"track_id", integer}, {"clip_id", integer}, {"delta_beats", number},
          {"at_beat", number}, {"target_track_id", integer}},
         json::array());
    tool("clip_set_length",
         "Sets a clip's length in beats (its right edge; at least 0.25), one undo step. A longer MIDI clip leaves "
         "room for notes; an audio clip plays as far as its file reaches. clip_trim_start moves the left edge.",
         {{"track_id", integer}, {"clip_id", integer}, {"length_beats", number}},
         json::array({"track_id", "clip_id", "length_beats"}));
    tool("clips_delete", "Deletes several clips (clips: [{track_id, clip_id}]) in one undo step.", {{"clips", refs}, {"track_id", integer}, {"clip_id", integer}},
         json::array({"clips"}));
    tool("project_new",
         "Starts a new project: blank, or a demo song (demo: its id). Refused while the open project has unsaved "
         "changes unless discard_changes is true. Every id changes; returns the new tracks.",
         {{"demo", text}, {"discard_changes", flag}}, json::array());
    tool("project_open",
         "Opens a .baccan project (path). Refused while the open project has unsaved changes unless "
         "discard_changes is true. Every id changes; returns the tracks.",
         {{"path", text}, {"discard_changes", flag}}, json::array({"path"}));
}

bool is_compose_tool(std::string_view name) noexcept {
    return std::ranges::find(kTools, name) != kTools.end();
}

ComposeReply call_compose_tool(const std::string& name, const json& arguments, ComposeContext& ctx) {
    const json args = arguments.is_object() ? arguments : json::object();
    if (name == "midi_add_notes") {
        return add_notes(args, ctx);
    }
    if (name == "midi_update_notes") {
        return update_notes(args, ctx);
    }
    if (name == "midi_edit_controller_point") {
        return edit_controller_point(args, ctx);
    }
    if (name == "midi_delete_notes") {
        return delete_notes(args, ctx);
    }
    if (name == "clip_move") {
        return move_clips(args, ctx);
    }
    if (name == "clip_set_length") {
        return set_clip_length(args, ctx);
    }
    if (name == "clips_delete") {
        return delete_clips(args, ctx);
    }
    return change_project(name, args, ctx);
}

} // namespace baccan::ai
