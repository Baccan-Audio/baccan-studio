#include "ai/mcp_audio_edit.hpp"

#include "core/audio_edit.hpp"
#include "core/clip_channels.hpp"
#include "core/pitch_edit.hpp"
#include "tune/edit.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace baccan::ai {

using nlohmann::json;

namespace {

AudioEditReply fail(const std::string& code, const std::string& message) {
    return {json{{"ok", false}, {"error", {{"code", code}, {"message", message}}}}, true};
}

// ---- Arguments (a wrong type is reported, never thrown) -----------------------------------------

struct Args {
    const json& a;
    std::string problem; ///< the first argument that could not be read

    std::optional<double> number(const char* key) {
        const auto it = a.find(key);
        if (it == a.end() || it->is_null()) {
            return std::nullopt;
        }
        if (it->is_number()) {
            const double v = it->get<double>();
            if (std::isfinite(v) && std::fabs(v) < 1e15) {
                return v;
            }
        }
        if (problem.empty()) {
            problem = std::string(key) + " must be a number";
        }
        return std::nullopt;
    }
    /// A whole number of at least 0.
    std::optional<std::uint64_t> count(const char* key) {
        const auto it = a.find(key);
        if (it == a.end() || it->is_null()) {
            return std::nullopt;
        }
        if (it->is_number_integer() && (it->is_number_unsigned() || it->get<std::int64_t>() >= 0)) {
            return it->get<std::uint64_t>();
        }
        if (problem.empty()) {
            problem = std::string(key) + " must be a whole number, 0 or more";
        }
        return std::nullopt;
    }
};

/// The longest a request may wait for background work: requests run on the UI thread, so clients
/// poll instead (by default nothing is waited for).
constexpr double kMaxWaitMs = 50.0;

std::chrono::milliseconds wait_time(Args& args) {
    return std::chrono::milliseconds(
        static_cast<long long>(std::clamp(args.number("wait_ms").value_or(0.0), 0.0, kMaxWaitMs)));
}

/// `start` / `end` in samples, or `start_seconds` / `end_seconds`, or `at_beat` (a cursor). A start
/// without an end is a cursor. Nullopt when none is given.
std::optional<core::FrameRange> range_arg(Args& args, const core::ClipModel& clip, const core::TempoMap& tempo) {
    const double sr = clip.audio_buffer != nullptr ? clip.audio_buffer->sample_rate : 48000.0;
    const auto position = [&](const char* samples, const char* seconds) -> std::optional<std::size_t> {
        if (const auto v = args.count(samples)) {
            return static_cast<std::size_t>(*v);
        }
        if (const auto v = args.number(seconds)) {
            return static_cast<std::size_t>(std::llround(std::clamp(*v, 0.0, 1e9) * sr));
        }
        return std::nullopt;
    };
    std::optional<std::size_t> begin = position("start", "start_seconds");
    const std::optional<std::size_t> end = position("end", "end_seconds");
    if (const auto beat = args.number("at_beat"); beat.has_value() && !begin.has_value()) {
        const core::ClipTuneMap map = core::clip_tune_map(clip, tempo);
        const core::ClipAudioRegion region = core::clip_audio_region(clip, tempo);
        const double seconds = std::clamp(map.source_at_beat(tempo, std::clamp(*beat, 0.0, 1e7)), 0.0, 1e9);
        const long long frame = std::llround(seconds * sr) - static_cast<long long>(region.first);
        begin = static_cast<std::size_t>(std::max(0LL, frame));
    }
    if (!begin.has_value() && !end.has_value()) {
        return std::nullopt;
    }
    core::FrameRange range;
    range.begin = begin.value_or(0);
    range.end = end.value_or(range.begin);
    if (range.end < range.begin && args.problem.empty()) {
        args.problem = "end must not be before start";
    }
    return range;
}

json range_json(core::FrameRange range) {
    return json{{"start", range.begin}, {"end", range.end}};
}

json status_json(const audio::AudioEditStatus& s, const audio::AudioEditService& service) {
    json out{{"ok", s.state != audio::AudioEditState::Failed},
             {"job", s.job},
             {"state", audio::audio_edit_state_name(s.state)},
             {"operation", s.operation},
             {"track_id", s.track_id},
             {"clip_id", s.clip_id},
             {"changed", s.changed},
             {"clipboard_frames", service.clipboard() != nullptr ? service.clipboard()->frame_count() : 0}};
    if (s.zone_id.has_value()) {
        out["zone_id"] = *s.zone_id;
    }
    if (!s.selection.empty()) {
        out["selection"] = range_json(s.selection); // what to look at now
    }
    if (!s.message.empty()) {
        out["message"] = s.message;
    }
    if (!s.error.empty()) {
        out["error"] = s.error;
    }
    if (!s.file.empty()) {
        out["file"] = s.file;
    }
    if (s.state == audio::AudioEditState::Running) {
        out["next"] = "Call audio_edit_status until state is done or failed.";
    }
    return out;
}

/// What an edit works on: an audio clip, or the sample of a sampler zone seen as one.
struct Target {
    std::uint32_t track_id = 0;
    std::uint32_t clip_id = 0;
    std::optional<std::uint32_t> zone_id;
    core::ClipModel clip;
    core::TempoMap tempo{120.0};
};

AudioEditReply clip_info(Args& args, const Target& target, AudioEditContext& ctx) {
    const std::uint32_t track_id = target.track_id;
    const std::uint32_t clip_id = target.clip_id;
    const core::TrackModel& track = *ctx.bus.model().find_track(track_id);
    const core::ClipModel& clip = target.clip;
    const core::TempoMap& tempo = target.tempo;
    const auto requested = range_arg(args, clip, tempo);
    const auto wait = wait_time(args);
    if (!args.problem.empty()) {
        return fail("bad_request", args.problem);
    }
    audio::AudioEditView view = ctx.service.view(clip);
    if (view.peaks == nullptr && view.error.empty() && ctx.service.wait_analysis(wait)) {
        view = ctx.service.view(clip);
    }
    const std::size_t source_frames = view.peaks != nullptr ? view.peaks->buffer()->frame_count() : 0;
    const core::ClipAudioRegion region = core::clip_audio_region(clip, tempo, source_frames);
    const double sr = std::max(1U, region.sample_rate);
    std::size_t shared = 0;
    if (!clip.audio_path.empty()) {
        for (const core::TrackModel& t : ctx.bus.model().tracks) {
            shared += static_cast<std::size_t>(std::ranges::count_if(t.clips, [&](const core::ClipModel& c) {
                return c.clip_id != clip_id && c.audio_path == clip.audio_path;
            }));
        }
    }
    json out{{"ok", true},
             {"track_id", track_id},
             {"clip_id", clip_id},
             {"clip_name", clip.name},
             {"file", clip.audio_path},
             {"sample_rate", region.sample_rate},
             {"length_frames", region.length()},
             {"length_seconds", static_cast<double>(region.length()) / sr},
             {"positions", target.zone_id
                               ? "samples of the zone's file; 0 is the first sample of the file (the zone plays "
                                 "zone_start to zone_end)"
                               : "samples of the clip's audio at its own speed; 0 is the first one the clip plays"},
             {"speed", region.rate},
             {"preserve_pitch", clip.preserve_pitch},
             {"follow_tempo", core::clip_follows_tempo(clip)},
             {"source_bpm", clip.source_tempo.known() ? json(clip.source_tempo.bpm) : json(nullptr)},
             {"frozen", track.frozen},
             {"pitch_edits", clip.pitch_edit != nullptr && !clip.pitch_edit->is_identity()},
             {"clip_gain_db", clip.gain_db},
             {"other_clips_using_file", shared},
             {"clipboard_frames", ctx.service.clipboard() != nullptr ? ctx.service.clipboard()->frame_count() : 0}};
    if (view.peaks == nullptr) {
        out["audio"] = view.error.empty() ? "loading" : "unavailable";
        if (!view.error.empty()) {
            out["audio_error"] = view.error;
        }
        return {std::move(out), false};
    }
    out["audio"] = "ready";
    out["channels"] = view.peaks->dual_mono() ? "mono" : "stereo";
    core::FrameRange range = requested.value_or(core::FrameRange{});
    range.begin = std::min(range.begin, region.length());
    range.end = std::clamp(range.end, range.begin, region.length());
    if (range.empty()) {
        range = {0, region.length()};
    }
    const core::FrameRange absolute{region.first + range.begin, region.first + range.end};
    auto stats = ctx.service.stats(view.peaks->buffer(), absolute);
    if (!stats.has_value() && ctx.service.wait_analysis(wait)) {
        stats = ctx.service.stats(view.peaks->buffer(), absolute);
    }
    json measured{{"selection", range_json(range)}, {"state", stats.has_value() ? "ready" : "measuring"}};
    if (stats.has_value()) {
        measured["peak_dbfs"] = stats->peak_db;
        measured["true_peak_dbtp"] = stats->true_peak_db;
        measured["rms_db"] = stats->rms_db;
        measured["loudness_lufs"] = stats->lufs.has_value() ? json(*stats->lufs) : json(nullptr);
        measured["dc_offset"] = stats->dc_offset;
        measured["note"] = "The audio itself: the clip's gain and fades are applied on top when it plays.";
    }
    out["measurements"] = std::move(measured);
    if (target.zone_id) {
        out["zone_id"] = *target.zone_id;
        const core::TrackModel* owner = ctx.bus.model().find_track(target.track_id);
        if (owner != nullptr && owner->instrument.has_value()) {
            if (const core::SampleSlotModel* zone = owner->instrument->find_sample(*target.zone_id)) {
                out["zone_start"] = zone->zone.start;
                out["zone_end"] = zone->zone.end != 0 ? zone->zone.end : source_frames;
            }
        }
    }
    return {std::move(out), false};
}

AudioEditReply clip_edit(Args& args, const Target& target, AudioEditContext& ctx) {
    const std::uint32_t track_id = target.track_id;
    const std::uint32_t clip_id = target.clip_id;
    const core::ClipModel& clip = target.clip;
    const auto it = args.a.find("operation");
    const std::string operation = it != args.a.end() && it->is_string() ? it->get<std::string>() : std::string{};
    const auto op = core::parse_audio_edit_op(operation);
    if (!op.has_value() && operation != "save_sample") {
        std::string names;
        for (std::size_t i = 0; i < core::kAudioEditOpCount; ++i) {
            names += std::string(core::audio_edit_op_slug(static_cast<core::AudioEditOp>(i))) + ", ";
        }
        return fail("bad_request", "operation must be one of " + names + "save_sample");
    }
    core::FrameRange selection = range_arg(args, clip, target.tempo).value_or(core::FrameRange{});
    json snapped = json::array();
    if (const auto snap = args.a.find("snap_to_zero");
        snap != args.a.end() && snap->is_boolean() && snap->get<bool>() && args.problem.empty()) {
        // As the editor's "Snap to zero crossings" does while selecting.
        if (const auto source = core::clip_source_audio(clip, ctx.bus.model().source_dir); source != nullptr) {
            const core::ClipAudioRegion region = core::clip_audio_region(clip, target.tempo, source->frame_count());
            const auto reach = static_cast<std::size_t>(0.01 * region.sample_rate);
            for (const auto& [name, position] :
                 {std::pair{"start", &selection.begin}, std::pair{"end", &selection.end}}) {
                if (*position == 0 || *position >= region.length()) {
                    continue;
                }
                const std::size_t crossing = core::nearest_zero_crossing(*source, region.first + *position, reach);
                const std::size_t to = std::clamp(crossing, region.first, region.end) - region.first;
                if (to != *position) {
                    snapped.push_back({{"argument", name}, {"requested", *position}, {"applied", to}});
                    *position = to;
                }
            }
        }
    }
    core::AudioEditParams params;
    const auto gain = args.number("gain_db");
    params.gain_db = gain.value_or(0.0);
    params.peak_db = args.number("peak_db").value_or(params.peak_db);
    params.lufs = args.number("lufs").value_or(params.lufs);
    if (const auto ceiling = args.a.find("ceiling_db"); ceiling != args.a.end()) {
        if (ceiling->is_null()) {
            params.ceiling_db = std::nullopt; // no limit
        } else if (const auto v = args.number("ceiling_db")) {
            params.ceiling_db = *v;
        }
    }
    if (const auto channel = args.a.find("channel"); channel != args.a.end()) {
        const std::string name = channel->is_string() ? channel->get<std::string>() : std::string{};
        if (name == "mix") {
            params.mono = core::MonoSource::Mix;
        } else if (name == "left") {
            params.mono = core::MonoSource::Left;
        } else if (name == "right") {
            params.mono = core::MonoSource::Right;
        } else {
            return fail("bad_request", "channel must be mix, left or right");
        }
    }
    const auto wait = wait_time(args);
    if (!args.problem.empty()) {
        return fail("bad_request", args.problem);
    }
    if (op == core::AudioEditOp::Gain && !gain.has_value()) {
        return fail("bad_request", "gain needs gain_db");
    }
    const std::size_t length = core::clip_audio_region(clip, target.tempo).length();
    if (length > 0 && selection.end > length + 1) {
        return fail("bad_request", "end " + std::to_string(selection.end) + " is past the clip's last sample (length " +
                                       std::to_string(length) + ")");
    }
    const auto clip_ids = [&ctx, track_id] {
        std::vector<std::uint32_t> ids;
        if (const core::TrackModel* t = ctx.bus.model().find_track(track_id)) {
            for (const core::ClipModel& c : t->clips) {
                ids.push_back(c.clip_id);
            }
        }
        return ids;
    };
    const std::vector<std::uint32_t> before = clip_ids();
    audio::AudioEditStatus status =
        op.has_value() ? ctx.service.start(track_id, clip_id, *op, selection, params, target.zone_id)
                       : ctx.service.save_selection(track_id, clip_id, selection, target.zone_id);
    if (status.job == 0) {
        return fail("refused", status.error);
    }
    if (status.state == audio::AudioEditState::Running) {
        (void)ctx.service.wait(wait);
        status = ctx.service.status();
    }
    json out = status_json(status, ctx.service);
    json created = json::array();
    for (const std::uint32_t id : clip_ids()) {
        if (std::ranges::find(before, id) == before.end()) {
            created.push_back(id); // a split or "to new clip" makes more than the one named
        }
    }
    if (!created.empty()) {
        out["created_clip_ids"] = std::move(created);
    }
    if (!snapped.empty()) {
        out["snapped"] = std::move(snapped);
    }
    return {std::move(out), status.state == audio::AudioEditState::Failed};
}

} // namespace

void append_audio_edit_tools(json& tools) {
    const json integer{{"type", "integer"}};
    const json number{{"type", "number"}};
    const json text{{"type", "string"}};
    const auto tool = [&](const char* name, const char* description, json properties, json required) {
        tools.push_back(json{
            {"name", name},
            {"description", description},
            {"inputSchema",
             {{"type", "object"}, {"required", std::move(required)}, {"properties", std::move(properties)}}},
        });
    };
    const auto with_clip = [&](json properties) {
        properties["track_id"] = integer;
        properties["clip_id"] = {{"type", "integer"}, {"description", "An audio clip"}};
        properties["zone_id"] = {{"type", "integer"},
                                 {"description", "Instead of clip_id: a Baccan Sampler zone of that track, to edit its "
                                                 "sample (every zone using the file follows; split, to_new_clip and "
                                                 "bake_pitch do not apply; trim sets the zone's start and end)"}};
        return properties;
    };
    const json range{{"start", integer}, {"end", integer}, {"start_seconds", number}, {"end_seconds", number},
                     {"wait_ms", integer}};
    tool("audio_clip_info",
         "Audio Editor: an audio clip's length in samples, channels, speed, whether it is frozen or has pitch edits, "
         "and peak, true peak, RMS, integrated loudness (LUFS, null below 0.4 s) and DC offset of a selection "
         "(omitted: the whole clip). Positions are samples of the clip's audio at its own speed, 0 = the first one "
         "it plays. For a clip that follows the tempo (follow_tempo, source_bpm) speed is its average. Read only. "
         "The audio is loaded and measured in the background: while audio is 'loading' or "
         "measurements.state is 'measuring', call again.",
         with_clip(range), json::array({"track_id"}));
    json edit = range;
    edit["operation"] = {{"type", "string"}};
    edit["at_beat"] = number;
    edit["gain_db"] = number;
    edit["peak_db"] = number;
    edit["lufs"] = number;
    edit["ceiling_db"] = {{"type", json::array({"number", "null"})}};
    edit["channel"] = text;
    edit["snap_to_zero"] = {{"type", "boolean"}};
    tool("audio_clip_edit",
         "Audio Editor: edits an audio clip, one undo step, never overwriting a file (new audio goes into a new WAV "
         "that only this clip uses). operation: trim (keep only the selection), split (at start, or at_beat), "
         "to_new_clip (the selection becomes its own clip), cut, copy, delete (what follows moves up), paste (at "
         "start, or replacing the selection), silence, fade_in, fade_out, gain (gain_db), normalize_peak (peak_db, "
         "default -1), normalize_loudness (lufs, default -14; ceiling_db limits the true peak, default -1, null = no "
         "limit), remove_dc, reverse, mono (channel mix | left | right; whole clip), bake_pitch (print the Pitch "
         "Editor's changes into the audio), save_sample (write the selection to the sample folder). Selection: "
         "start / end in samples or start_seconds / end_seconds from the clip's first sample; omitted = the whole clip "
         "(trim, to_new_clip, cut and delete need one). cut, delete, paste and reverse are refused while the clip has "
         "pitch edits (bake_pitch first); frozen tracks are read only. Edits that compute audio are done in the "
         "background and usually return state running: poll audio_edit_status with that job number until it is done "
         "or failed. wait_ms (at most 50) waits that long first. For a sampler zone positions count from the first "
         "sample of its file (audio_clip_info gives zone_start and zone_end).",
         with_clip(edit), json::array({"track_id", "operation"}));
    tool("audio_edit_status",
         "Audio Editor: an edit (running, done or failed, with its message and new file): the one numbered job, or "
         "the latest.",
         json{{"job", integer}, {"wait_ms", integer}}, json::array());
    tool("audio_editor_open",
         "Audio Editor: shows the editor on this clip, optionally with a selection and zoomed to it (needs the app "
         "window).",
         with_clip(json{{"start", integer}, {"end", integer}, {"start_seconds", number}, {"end_seconds", number},
                        {"zoom_to_selection", {{"type", "boolean"}}}}),
         json::array({"track_id"}));
}

bool is_audio_edit_tool(std::string_view name) noexcept {
    return name == "audio_clip_info" || name == "audio_clip_edit" || name == "audio_edit_status" ||
           name == "audio_editor_open";
}

AudioEditReply call_audio_edit_tool(const std::string& name, const json& arguments, AudioEditContext& ctx) {
    const json object = arguments.is_object() ? arguments : json::object();
    Args args{object, {}};
    ctx.service.poll(); // apply an edit that finished since the last call

    if (name == "audio_edit_status") {
        const auto wait = wait_time(args);
        if (!args.problem.empty()) {
            return fail("bad_request", args.problem);
        }
        if (ctx.service.busy()) {
            (void)ctx.service.wait(wait);
        }
        audio::AudioEditStatus status = ctx.service.status();
        if (const auto job = args.count("job")) {
            const auto found = ctx.service.status_of(*job);
            if (!found.has_value()) {
                return fail("unknown_job", "No edit with job " + std::to_string(*job) + " (the latest is " +
                                               std::to_string(status.job) + ")");
            }
            status = *found;
        }
        return {status_json(status, ctx.service), status.state == audio::AudioEditState::Failed};
    }
    const auto track_id = args.count("track_id");
    const auto clip_id = args.count("clip_id");
    const auto zone_id = args.count("zone_id");
    if (!track_id || (!clip_id && !zone_id) || (clip_id && zone_id) || *track_id > 0xFFFFFFFFULL ||
        clip_id.value_or(0) > 0xFFFFFFFFULL || zone_id.value_or(0) > 0xFFFFFFFFULL) {
        return fail("bad_request", "track_id and either clip_id or zone_id (a sampler zone) are required");
    }
    Target target;
    target.track_id = static_cast<std::uint32_t>(*track_id);
    if (zone_id) {
        target.zone_id = static_cast<std::uint32_t>(*zone_id);
        auto clip = core::zone_edit_clip(ctx.bus.model(), target.track_id, *target.zone_id);
        if (!clip) {
            return fail("not_a_zone", "No sampler zone with that track_id and zone_id (or its file is missing).");
        }
        target.clip = std::move(*clip);
        target.tempo = core::zone_edit_transport().tempo_map();
    } else {
        target.clip_id = static_cast<std::uint32_t>(*clip_id);
        const core::ClipModel* model = ctx.bus.model().find_clip(target.track_id, target.clip_id);
        if (model == nullptr || model->kind != core::ClipKind::Audio || model->audio_buffer == nullptr) {
            return fail("not_an_audio_clip", "No audio clip with that track_id and clip_id (or its file is missing).");
        }
        target.clip = *model;
        target.tempo = ctx.bus.model().transport.tempo_map();
    }
    if (name == "audio_clip_info") {
        return clip_info(args, target, ctx);
    }
    if (name == "audio_clip_edit") {
        return clip_edit(args, target, ctx);
    }
    if (name == "audio_editor_open") {
        const auto selection = range_arg(args, target.clip, target.tempo);
        if (!args.problem.empty()) {
            return fail("bad_request", args.problem);
        }
        const auto zoom = object.find("zoom_to_selection");
        const bool zoomed = zoom != object.end() && zoom->is_boolean() && zoom->get<bool>();
        if (target.zone_id ? !ctx.open_zone_editor : !ctx.open_editor) {
            return fail("no_window", "There is no application window in this session.");
        }
        json out{{"ok", true}, {"track_id", target.track_id}};
        if (target.zone_id) {
            ctx.open_zone_editor(target.track_id, *target.zone_id, selection, zoomed);
            out["zone_id"] = *target.zone_id;
        } else {
            ctx.open_editor(target.track_id, target.clip_id, selection, zoomed);
            out["clip_id"] = target.clip_id;
        }
        return {std::move(out), false};
    }
    return fail("unknown_tool", "Unknown audio editor tool.");
}

} // namespace baccan::ai
