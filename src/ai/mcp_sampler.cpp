#include "ai/mcp_sampler.hpp"

#include "core/audio_edit.hpp"
#include "core/sample_analysis.hpp"
#include "core/sample_processing.hpp"
#include "core/sampler_zones.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <system_error>
#include <tuple>
#include <vector>

namespace baccan::ai {

using nlohmann::json;
namespace sampler = audio::sampler;

namespace {

constexpr std::array<const char*, 3> kLoopNames{"off", "forward", "until_release"};

SamplerToolResult fail(std::string why) {
    return {json{{"ok", false}, {"error", std::move(why)}}, true};
}

/// Reads arguments, remembering the first one that is out of place (nothing is thrown).
struct Args {
    const json& a;
    std::string problem;

    void complain(std::string why) {
        if (problem.empty()) {
            problem = std::move(why);
        }
    }
    [[nodiscard]] const json* find(const char* key) const {
        const auto it = a.find(key);
        return it == a.end() || it->is_null() ? nullptr : &*it;
    }
    std::optional<double> number(const char* key, double low, double high) {
        const json* v = find(key);
        if (v == nullptr) {
            return std::nullopt;
        }
        if (v->is_number()) {
            const double d = v->get<double>();
            if (std::isfinite(d) && d >= low && d <= high) {
                return d;
            }
        }
        complain(std::string(key) + " must be a number from " + json(low).dump() + " to " + json(high).dump());
        return std::nullopt;
    }
    std::optional<std::uint64_t> whole(const char* key, std::uint64_t high) {
        const json* v = find(key);
        if (v == nullptr) {
            return std::nullopt;
        }
        if (v->is_number_integer() && (v->is_number_unsigned() || v->get<std::int64_t>() >= 0) &&
            v->get<std::uint64_t>() <= high) {
            return v->get<std::uint64_t>();
        }
        complain(std::string(key) + " must be a whole number from 0 to " + std::to_string(high));
        return std::nullopt;
    }
    std::optional<std::uint32_t> id(const char* key) {
        const auto v = whole(key, 0xFFFFFFFEULL);
        return v.has_value() ? std::optional<std::uint32_t>(static_cast<std::uint32_t>(*v)) : std::nullopt;
    }
    std::optional<bool> flag(const char* key) {
        const json* v = find(key);
        if (v == nullptr) {
            return std::nullopt;
        }
        if (v->is_boolean()) {
            return v->get<bool>();
        }
        complain(std::string(key) + " must be true or false");
        return std::nullopt;
    }
    std::optional<std::string> text(const char* key) {
        const json* v = find(key);
        if (v == nullptr) {
            return std::nullopt;
        }
        if (v->is_string() && !v->get<std::string>().empty()) {
            return v->get<std::string>();
        }
        complain(std::string(key) + " must be a non-empty string");
        return std::nullopt;
    }
    /// A MIDI note as a number 0..127 or a name such as "C4".
    std::optional<std::uint8_t> note(const char* key) {
        const json* v = find(key);
        if (v == nullptr) {
            return std::nullopt;
        }
        std::optional<int> parsed;
        if (v->is_string()) {
            parsed = core::parse_note(v->get<std::string>());
        } else if (v->is_number_integer() && v->get<std::int64_t>() >= 0 && v->get<std::int64_t>() <= 127) {
            parsed = static_cast<int>(v->get<std::int64_t>());
        }
        if (parsed.has_value()) {
            return static_cast<std::uint8_t>(*parsed);
        }
        complain(std::string(key) + " must be a MIDI note 0-127 or a name such as \"C4\"");
        return std::nullopt;
    }
};

std::filesystem::path absolute_path(const std::string& given) {
    std::error_code ec;
    const std::filesystem::path file = std::filesystem::absolute(given, ec);
    return ec ? std::filesystem::path(given) : file;
}

json credit_json(const core::SampleCredit& credit) {
    return json{{"author", credit.author}, {"source", credit.source}, {"licence", credit.licence}};
}

/// The credit fields given in the arguments, over `credit`; true when any was given.
bool credit_args(Args& args, core::SampleCredit& credit) {
    bool given = false;
    for (const auto& [key, field] : {std::pair<const char*, std::string*>{"author", &credit.author},
                                     {"source", &credit.source},
                                     {"licence", &credit.licence}}) {
        const json* v = args.find(key);
        if (v == nullptr) {
            continue;
        }
        if (!v->is_string()) {
            args.complain(std::string(key) + " must be a string");
            continue;
        }
        *field = v->get<std::string>(); // empty clears it
        given = true;
    }
    return given;
}

json zone_json(const core::SampleSlotModel& s) {
    const core::SampleZone& z = s.zone;
    json out{{"zone_id", s.slot},
             {"name", s.name},
             {"audio_path", s.audio_path},
             {"missing", s.missing()},
             {"key_low", z.key_low},
             {"key_high", z.key_high},
             {"root_key", z.root_key},
             {"root_note", core::note_name(z.root_key)},
             {"velocity_low", z.velocity_low},
             {"velocity_high", z.velocity_high},
             {"key_track", z.key_track},
             {"tune_cents", z.tune_cents},
             {"gain_db", z.gain_db},
             {"pan", z.pan},
             {"loop", kLoopNames[static_cast<std::size_t>(z.loop)]},
             {"crossfade_ms", z.crossfade_ms},
             {"one_shot", z.one_shot},
             {"reverse", z.reverse},
             {"choke_group", z.choke_group},
             {"rr_group", z.rr_group},
             {"credit", credit_json(s.credit)}};
    if (s.buffer != nullptr) {
        const std::uint64_t frames = s.buffer->frame_count();
        const core::ZonePoints p = core::resolve_zone_points(z, frames);
        out["frames"] = frames;
        out["sample_rate"] = s.buffer->sample_rate;
        out["duration_s"] = static_cast<double>(frames) / std::max(1U, s.buffer->sample_rate);
        out["start"] = p.start;
        out["end"] = p.end;
        out["loop_start"] = p.loop_start;
        out["loop_end"] = p.loop_end;
    } else {
        out["start"] = z.start;
        out["end"] = z.end;
        out["loop_start"] = z.loop_start;
        out["loop_end"] = z.loop_end;
    }
    return out;
}

const char* layout_name(core::SamplerLayout layout) {
    switch (layout) {
    case core::SamplerLayout::Classic: return "classic";
    case core::SamplerLayout::Slices: return "slices";
    case core::SamplerLayout::Zones: return "zones";
    }
    return "";
}

json sampler_json(const core::TrackModel& track) {
    json zones = json::array();
    for (const core::SampleSlotModel& s : track.instrument->samples) {
        zones.push_back(zone_json(s));
    }
    json credits = json::array();
    for (const core::SampleCredit& credit : core::instrument_credits(*track.instrument)) {
        credits.push_back(credit_json(credit));
    }
    return json{{"track_id", track.track_id},
                {"track_name", track.name},
                {"instance_id", track.instrument->instance_id},
                {"frozen", track.frozen},
                {"layout", layout_name(core::sampler_layout(*track.instrument))},
                {"credits", std::move(credits)},
                {"zones", std::move(zones)}};
}

SamplerToolResult result_of(const sampler::Result& r, const core::CommandBus& bus) {
    if (!r.ok) {
        return fail(r.error);
    }
    json out{{"ok", true}, {"track_id", r.track_id}, {"message", r.message}, {"zone_ids", r.zone_ids}};
    if (!r.file.empty()) {
        out["file"] = r.file;
    }
    if (r.root.has_value()) {
        out["detected_root"] = {{"key", r.root->key},
                                {"note", core::note_name(r.root->key)},
                                {"cents", r.root->cents},
                                {"confidence", r.root->confidence}};
    }
    if (r.clip_id != 0) {
        out["clip_id"] = r.clip_id;
    }
    if (!r.unread.empty()) { // the others were loaded
        out["unread_files"] = r.unread;
    }
    if (const core::TrackModel* t = bus.model().find_track(r.track_id);
        t != nullptr && sampler::find_sampler(bus.model(), r.track_id) != nullptr) {
        out["sampler"] = sampler_json(*t);
    }
    return {std::move(out), false};
}

sampler::ImportOptions import_options(Args& args, sampler::ImportOptions options = {}) {
    options.auto_trim = args.flag("auto_trim").value_or(options.auto_trim);
    options.detect_root = args.flag("detect_root").value_or(options.detect_root);
    (void)credit_args(args, options.credit);
    return options;
}

SamplerToolResult set_zone(Args& args, std::uint32_t track_id, SamplerContext& ctx) {
    const core::DeviceInstanceModel* device = sampler::find_sampler(ctx.bus.model(), track_id);
    if (device == nullptr) {
        return fail("The track's instrument is not Baccan Sampler (baccan.sampler)");
    }
    if (ctx.bus.model().find_track(track_id)->frozen) {
        return fail("The track is frozen: unfreeze it first");
    }
    const auto zone_id = args.id("zone_id");
    const auto path = args.text("audio_path");
    core::SampleSlotModel zone;
    if (zone_id.has_value()) {
        const core::SampleSlotModel* found = device->find_sample(*zone_id);
        if (found == nullptr) {
            return fail("No such zone");
        }
        zone = *found;
    } else if (!path.has_value() && args.problem.empty()) {
        return fail("audio_path is required for a new zone");
    }
    const core::SampleSlotModel before = zone;
    if (path.has_value()) {
        core::SampleCache cache;
        cache.adopt(*device);
        core::SampleSlotModel loaded = core::make_sampler_zone(absolute_path(*path), &cache);
        if (loaded.missing()) {
            return fail("Cannot read audio from " + *path);
        }
        loaded.slot = zone_id.value_or(core::kNewZone);
        if (zone_id.has_value()) { // keep the mapping; the points belonged to the old audio
            loaded.zone = zone.zone;
            loaded.zone.start = loaded.zone.end = loaded.zone.loop_start = loaded.zone.loop_end = 0;
        }
        zone = std::move(loaded);
    }
    const std::uint64_t frames = zone.buffer != nullptr ? zone.buffer->frame_count() : 0;
    const double rate = zone.buffer != nullptr ? zone.buffer->sample_rate : 48000.0;

    if (args.flag("auto_trim").value_or(false) && !core::auto_trim_zone(zone)) {
        return fail("The sample is silent or missing: nothing to trim");
    }
    if (args.flag("detect_root").value_or(path.has_value() && !zone_id.has_value()) &&
        !(path.has_value() && core::apply_root_from_file(zone))) {
        (void)core::apply_detected_root(zone);
    }
    core::SampleZone& z = zone.zone;
    if (const auto v = args.note("key_low")) {
        z.key_low = *v;
    }
    if (const auto v = args.note("key_high")) {
        z.key_high = *v;
    }
    if (const auto v = args.note("root_key")) {
        z.root_key = *v;
    }
    if (z.key_low > z.key_high && args.problem.empty()) {
        args.complain("key_low must not be above key_high");
    }
    for (const auto& [key, target] : {std::pair{"velocity_low", &z.velocity_low},
                                      std::pair{"velocity_high", &z.velocity_high}}) {
        if (const auto v = args.whole(key, 127)) {
            if (*v == 0 && args.problem.empty()) {
                args.complain(std::string(key) + " must be 1..127 (a note of velocity 0 is a note off)");
            }
            *target = static_cast<std::uint8_t>(std::max<std::uint64_t>(1, *v));
        }
    }
    if (z.velocity_low > z.velocity_high && args.problem.empty()) {
        args.complain("velocity_low must not be above velocity_high");
    }
    z.key_track = args.flag("key_track").value_or(z.key_track);
    if (const auto v = args.number("tune_cents", -core::kZoneMaxTuneCents, core::kZoneMaxTuneCents)) {
        z.tune_cents = static_cast<float>(*v);
    }
    if (const auto v = args.number("gain_db", core::kZoneMinGainDb, core::kZoneMaxGainDb)) {
        z.gain_db = static_cast<float>(*v);
    }
    if (const auto v = args.number("pan", -1.0, 1.0)) {
        z.pan = static_cast<float>(*v);
    }
    // Positions in frames, or in seconds with the _seconds suffix.
    const auto position = [&](const char* name, const char* seconds_name, std::uint64_t& out) {
        if (const auto v = args.whole(name, 0xFFFFFFFFFFULL)) {
            out = *v;
        } else if (const auto s = args.number(seconds_name, 0.0, 1.0e7)) {
            out = static_cast<std::uint64_t>(std::llround(*s * rate));
        }
        if (frames > 0 && out > frames && args.problem.empty()) {
            args.complain(std::string(name) + " is past the end of the sample (" + std::to_string(frames) +
                          " frames)");
        }
    };
    position("start", "start_seconds", z.start);
    position("end", "end_seconds", z.end);
    position("loop_start", "loop_start_seconds", z.loop_start);
    position("loop_end", "loop_end_seconds", z.loop_end);
    json snapped = json::array();
    if (args.flag("snap_to_zero").value_or(false) && zone.buffer != nullptr && args.problem.empty()) {
        // The points given now go to the nearest zero crossing, as dragging them with the editor's snap does.
        const auto reach = static_cast<std::size_t>(0.005 * rate);
        for (const auto& [name, seconds_name, point] :
             {std::tuple{"start", "start_seconds", &z.start}, std::tuple{"end", "end_seconds", &z.end},
              std::tuple{"loop_start", "loop_start_seconds", &z.loop_start},
              std::tuple{"loop_end", "loop_end_seconds", &z.loop_end}}) {
            if ((!args.a.contains(name) && !args.a.contains(seconds_name)) || *point == 0 || *point >= frames) {
                continue;
            }
            const std::uint64_t to =
                core::nearest_zero_crossing(*zone.buffer, static_cast<std::size_t>(*point), reach);
            if (to != *point) {
                snapped.push_back({{"argument", name}, {"requested", *point}, {"applied", to}});
                *point = to;
            }
        }
    }
    if (args.problem.empty() && z.end != 0 && z.start >= z.end) {
        args.complain("start must be before end");
    }
    if (args.problem.empty() && z.loop_end != 0 && z.loop_start >= z.loop_end) {
        args.complain("loop_start must be before loop_end");
    }
    if (const auto v = args.text("loop")) {
        const auto it = std::ranges::find(kLoopNames, *v);
        if (it == kLoopNames.end()) {
            args.complain("loop must be off, forward or until_release");
        } else {
            z.loop = static_cast<core::ZoneLoop>(it - kLoopNames.begin());
        }
    }
    if (const auto v = args.number("crossfade_ms", 0.0, core::kZoneMaxCrossfadeMs)) {
        z.crossfade_ms = static_cast<float>(*v);
    }
    z.one_shot = args.flag("one_shot").value_or(z.one_shot);
    z.reverse = args.flag("reverse").value_or(z.reverse);
    if (const auto v = args.whole("choke_group", 255)) {
        z.choke_group = static_cast<std::uint8_t>(*v);
    }
    if (const auto v = args.whole("rr_group", 255)) {
        z.rr_group = static_cast<std::uint8_t>(*v);
    }
    if (const auto v = args.text("name")) {
        zone.name = *v;
    }
    const bool credited = credit_args(args, zone.credit);
    const bool credit_all = args.flag("credit_all_zones_of_file").value_or(false);
    if (!args.problem.empty()) {
        return fail(args.problem);
    }
    core::sanitize_zone(zone.zone, frames);
    core::sanitize_credit(zone.credit);
    const std::string file = zone.audio_path;
    const core::SampleCredit credit = zone.credit;
    std::uint32_t id = zone_id.value_or(0);
    const bool unchanged = zone_id.has_value() && zone == before && zone.buffer == before.buffer;
    if (!unchanged) {
        const auto set = ctx.bus.set_sampler_zone(track_id, std::move(zone));
        if (!set.has_value()) {
            return fail("The zone could not be set (is the sampler full?)");
        }
        id = *set;
    }
    if (credited && credit_all) { // a second step: the other zones that play the file
        std::vector<std::uint32_t> slots;
        for (const core::SampleSlotModel& s : sampler::find_sampler(ctx.bus.model(), track_id)->samples) {
            if (s.audio_path == file) {
                slots.push_back(s.slot);
            }
        }
        (void)ctx.bus.set_sample_credits(track_id, slots, credit);
    }
    const core::DeviceInstanceModel* after = sampler::find_sampler(ctx.bus.model(), track_id);
    json out{{"ok", true}, {"track_id", track_id}, {"zone_id", id}, {"changed", !unchanged}};
    if (const core::SampleSlotModel* s = after->find_sample(id)) {
        out["zone"] = zone_json(*s);
    }
    if (!snapped.empty()) {
        out["snapped"] = std::move(snapped);
    }
    return {std::move(out), false};
}

SamplerToolResult record(Args& args, SamplerContext& ctx) {
    const std::string action = args.text("action").value_or("status");
    sampler::Recorder& recorder = ctx.recorder;
    const auto status = [&] {
        return json{{"ok", true},
                    {"recording", recorder.recording()},
                    {"source", recorder.source() == sampler::RecordSource::Master ? "master" : "input"},
                    {"seconds", recorder.seconds()},
                    {"peak", recorder.recording() ? recorder.live_peak() : 0.0F}};
    };
    if (action == "status") {
        return {status(), false};
    }
    if (action == "start") {
        const std::string source = args.text("source").value_or("input");
        const auto input = args.whole("input", audio::AudioEngine::kMaxInputs - 1).value_or(0);
        const bool stereo = args.flag("stereo").value_or(false);
        if (source != "input" && source != "master") {
            args.complain("source must be input or master");
        }
        if (!args.problem.empty()) {
            return fail(args.problem);
        }
        std::string error;
        if (!recorder.start(source == "master" ? sampler::RecordSource::Master : sampler::RecordSource::Input,
                            static_cast<int>(input), stereo, &error)) {
            return fail(error);
        }
        return {status(), false};
    }
    if (action == "cancel") {
        recorder.cancel();
        return {status(), false};
    }
    if (action == "stop") {
        const std::uint32_t target = args.id("track_id").value_or(0);
        const bool trim = args.flag("auto_trim").value_or(true);
        const bool root = args.flag("detect_root").value_or(true);
        if (!args.problem.empty()) {
            return fail(args.problem);
        }
        return result_of(recorder.stop(ctx.bus, target, ctx.directory(), trim, root), ctx.bus);
    }
    return fail("action must be start, stop, cancel or status");
}

} // namespace

void append_sampler_tools(json& tools) {
    const json integer{{"type", "integer"}};
    const json number{{"type", "number"}};
    const json boolean{{"type", "boolean"}};
    const json text{{"type", "string"}};
    const json note{{"description", "MIDI note 0-127 or a name such as \"C4\" (C4 = 60)"}};
    const json track{{"type", "integer"}, {"description", "A track whose instrument is baccan.sampler"}};
    const json new_track{{"type", "integer"},
                         {"description", "A baccan.sampler track; omitted or 0: a new track is created"}};
    const json author{{"type", "string"}, {"description", "Who made the sound (credit it, whatever the licence)"}};
    const json source{{"type", "string"}, {"description", "Where it comes from: URL or collection"}};
    const json licence{{"type", "string"}, {"description", "e.g. CC0 1.0"}};
    const auto credited = [&](json properties) {
        properties["author"] = author;
        properties["source"] = source;
        properties["licence"] = licence;
        return properties;
    };
    const auto tool = [&](const char* name, const char* description, json properties, json required) {
        tools.push_back(json{
            {"name", name},
            {"description", description},
            {"inputSchema",
             {{"type", "object"}, {"required", std::move(required)}, {"properties", std::move(properties)}}},
        });
    };
    tool("sampler_load",
         "Baccan Sampler, Classic mode: loads one audio file so that it plays across the whole keyboard (other zones "
         "of that sampler are replaced). The root key and tune come from the detected pitch (detect_root, default "
         "true); auto_trim cuts the silence around it. One undo step; the audio is embedded in .baccan projects. "
         "Shape the sound with plugin_set_param / plugin_load_preset; see baccan://sampler/zones.",
         credited({{"track_id", new_track}, {"audio_path", text}, {"auto_trim", boolean}, {"detect_root", boolean}}),
         json::array({"audio_path"}));
    tool("sampler_add_samples",
         "Baccan Sampler, multisample: adds one zone per file, root keys from the detected pitch (unpitched files get "
         "keys from C4 up), then spreads the key ranges between the roots (spread, default true; false: each zone on "
         "its root key only). One undo step.",
         credited({{"track_id", new_track}, {"audio_paths", {{"type", "array"}, {"items", text}}}, {"spread", boolean},
                   {"auto_trim", boolean}, {"detect_root", boolean}}),
         json::array({"audio_paths"}));
    tool("sampler_set_zone",
         "Baccan Sampler: changes a zone (zone_id) or adds one (no zone_id, audio_path required). Only the given fields "
         "change. Positions are frames of the file (or *_seconds); end / loop_end 0 = the end. loop: off, forward, "
         "until_release (loops while held, then plays the tail). one_shot plays to the end whatever the note length. "
         "choke_group: a new note of the group cuts the others. rr_group: matching zones of the group take turns. "
         "detect_root (default for a new zone) sets root_key and tune_cents from the pitch. author / source / licence "
         "credit the sound (credit_all_zones_of_file: also the other zones playing that file, a second undo step). "
         "One undo step.",
         credited({{"track_id", track}, {"zone_id", integer}, {"audio_path", text}, {"name", text}, {"key_low", note},
              {"key_high", note}, {"root_key", note}, {"velocity_low", integer}, {"velocity_high", integer},
              {"key_track", boolean}, {"tune_cents", number}, {"gain_db", number}, {"pan", number},
              {"start", integer}, {"end", integer}, {"start_seconds", number}, {"end_seconds", number},
              {"loop", {{"type", "string"}, {"enum", json::array({"off", "forward", "until_release"})}}},
              {"loop_start", integer}, {"loop_end", integer}, {"loop_start_seconds", number},
              {"loop_end_seconds", number}, {"crossfade_ms", number}, {"one_shot", boolean}, {"reverse", boolean},
              {"choke_group", integer}, {"rr_group", integer}, {"auto_trim", boolean}, {"detect_root", boolean},
              {"credit_all_zones_of_file", boolean}, {"snap_to_zero", boolean}}),
         json::array({"track_id"}));
    tool("sampler_clear_zone",
         "Baccan Sampler: removes one zone (zone_id) or every zone (all: true). One undo step.",
         json{{"track_id", track}, {"zone_id", integer}, {"all", boolean}}, json::array({"track_id"}));
    tool("sampler_spread_keys",
         "Baccan Sampler: gives every zone the keys half way to the neighbouring root keys. One undo step.",
         json{{"track_id", track}}, json::array({"track_id"}));
    tool("sampler_move_slice",
         "Baccan Sampler, Slice mode: moves the start of a slice to a frame of its file; the slice before it ends "
         "there. One undo step (audio_waveform finds zero crossings).",
         json{{"track_id", track}, {"zone_id", integer}, {"frame", integer}},
         json::array({"track_id", "zone_id", "frame"}));
    tool("sampler_slice",
         "Baccan Sampler, Slice mode: cuts the region of a zone (default: the first; a sampler already sliced is "
         "re-cut over the same span) into slices mapped to consecutive keys from base_key (default C2 = 36), replacing "
         "the zones. method: transients (sensitivity 0..1), beats (bpm of the audio, beats_per_slice e.g. 0.25 for "
         "sixteenths) or equal (count). write_midi adds a MIDI clip at at_beat that plays the slices in order at "
         "source_bpm (default bpm, else the project tempo). One undo step.",
         json{{"track_id", track}, {"zone_id", integer},
              {"method", {{"type", "string"}, {"enum", json::array({"transients", "beats", "equal"})}}},
              {"sensitivity", number}, {"bpm", number}, {"beats_per_slice", number}, {"count", integer},
              {"base_key", note}, {"one_shot", boolean}, {"cut_self", boolean}, {"write_midi", boolean},
              {"at_beat", number}, {"source_bpm", number}},
         json::array({"track_id"}));
    tool("sampler_send_clip",
         "Send to Sampler: renders what an audio clip plays (trim, gain, fades, stretch, pitch edits) into a new WAV "
         "and loads it into a sampler (Classic). One undo step.",
         json{{"track_id", {{"type", "integer"}, {"description", "The track of the audio clip"}}},
              {"clip_id", integer}, {"target_track_id", new_track}, {"auto_trim", boolean},
              {"detect_root", boolean}},
         json::array({"track_id", "clip_id"}));
    tool("sampler_record",
         "Records into the sampler on the fly. action: start (source input with the 0-based input and stereo, or "
         "master to record the mix as it plays), stop (loads the take into track_id, or a new sampler track, trimmed "
         "and with its root detected; a silent take is refused), cancel, status. Not available while the transport "
         "is recording.",
         json{{"action", {{"type", "string"}, {"enum", json::array({"start", "stop", "cancel", "status"})}}},
              {"source", {{"type", "string"}, {"enum", json::array({"input", "master"})}}}, {"input", integer},
              {"stereo", boolean}, {"track_id", new_track}, {"auto_trim", boolean}, {"detect_root", boolean}},
         json::array({"action"}));
    tool("sampler_resample",
         "Resample: renders offline what a track (source_track_id, post fader) or the Master (omitted or 0) plays "
         "from start_beat to end_beat (default: the loop region) and loads it into a sampler. The target cannot be "
         "the source track. One undo step.",
         json{{"source_track_id", integer}, {"start_beat", number}, {"end_beat", number},
              {"target_track_id", new_track}, {"auto_trim", boolean}, {"detect_root", boolean}},
         json::array());
    tool("sampler_open_editor",
         "Shows the sampler window of a track (needs the app window). view: a mode (classic, slice, zones) or a "
         "section (sample, envelopes, filter, modulation, effects, about).",
         json{{"track_id", track}, {"view", text}}, json::array({"track_id"}));
}

bool is_sampler_tool(std::string_view name) noexcept {
    return name.starts_with("sampler_");
}

SamplerToolResult call_sampler_tool(const std::string& name, const json& arguments, SamplerContext& ctx) {
    const json object = arguments.is_object() ? arguments : json::object();
    Args args{object, {}};
    const auto required_track = [&args]() { return args.id("track_id"); };

    if (name == "sampler_load") {
        const auto path = args.text("audio_path");
        const std::uint32_t track = args.id("track_id").value_or(0);
        const sampler::ImportOptions options = import_options(args);
        if (!args.problem.empty() || !path.has_value()) {
            return fail(args.problem.empty() ? "audio_path is required" : args.problem);
        }
        return result_of(sampler::load_sample(ctx.bus, track, absolute_path(*path), options), ctx.bus);
    }
    if (name == "sampler_add_samples") {
        std::vector<std::filesystem::path> files;
        if (const json* list = args.find("audio_paths"); list != nullptr && list->is_array()) {
            for (const json& v : *list) {
                if (!v.is_string() || v.get<std::string>().empty()) {
                    return fail("audio_paths must be a list of file paths");
                }
                files.push_back(absolute_path(v.get<std::string>()));
            }
        }
        const std::uint32_t track = args.id("track_id").value_or(0);
        const sampler::ImportOptions options = import_options(args);
        const bool spread = args.flag("spread").value_or(true);
        if (!args.problem.empty() || files.empty()) {
            return fail(args.problem.empty() ? "audio_paths is required" : args.problem);
        }
        return result_of(sampler::add_samples(ctx.bus, track, files, options, spread), ctx.bus);
    }
    if (name == "sampler_spread_keys" || name == "sampler_move_slice") {
        const auto track = required_track();
        const auto zone = args.id("zone_id");
        const auto frame = args.a.find("frame");
        const bool moving = name == "sampler_move_slice";
        if (!track.has_value() || (moving && (!zone.has_value() || frame == args.a.end() ||
                                              !frame->is_number_unsigned()))) {
            return fail(moving ? "track_id, zone_id and frame are required" : "track_id is required");
        }
        const core::TrackModel* t = ctx.bus.model().find_track(*track);
        if (t == nullptr || !t->instrument.has_value() || !core::is_sampler(*t->instrument) || t->frozen ||
            t->instrument->samples.empty()) {
            return fail("that needs an unfrozen Baccan Sampler track with zones");
        }
        if (moving && core::sampler_layout(*t->instrument) != core::SamplerLayout::Slices) {
            return fail("this sampler is not sliced (one zone per key, all cut from one file): sampler_slice cuts a "
                        "file, sampler_set_zone sets the points of any zone");
        }
        std::vector<core::SampleSlotModel> zones = t->instrument->samples;
        std::optional<std::uint64_t> applied;
        if (!moving) {
            core::spread_key_ranges(zones);
        } else if (!(applied = core::move_slice_start(zones, *zone, frame->get<std::uint64_t>()))) {
            return fail("no zone " + std::to_string(*zone) + " with audio (baccan://sampler/zones lists them)");
        }
        const bool changed = zones != t->instrument->samples &&
                             ctx.bus.set_sampler_zones(*track, std::move(zones),
                                                       moving ? "Move Slice" : "Spread Key Ranges");
        json out{{"ok", true}, {"changed", changed}, {"track_id", *track}};
        if (moving) {
            out["start"] = *applied;
            if (*applied != frame->get<std::uint64_t>()) { // a slice keeps at least one sample on each side
                out["clamped"] = json::array({{{"argument", "frame"},
                                               {"requested", frame->get<std::uint64_t>()},
                                               {"applied", *applied}}});
            }
        }
        return {std::move(out), false};
    }
    if (name == "sampler_set_zone") {
        const auto track = required_track();
        return track.has_value() ? set_zone(args, *track, ctx) : fail("track_id is required");
    }
    if (name == "sampler_clear_zone") {
        const auto track = required_track();
        const auto zone = args.id("zone_id");
        const bool all = args.flag("all").value_or(false);
        if (!args.problem.empty() || !track.has_value()) {
            return fail(args.problem.empty() ? "track_id is required" : args.problem);
        }
        if (sampler::find_sampler(ctx.bus.model(), *track) == nullptr) {
            return fail("The track's instrument is not Baccan Sampler (baccan.sampler)");
        }
        if (zone.has_value() == all) {
            return fail("Give either zone_id or all: true");
        }
        const bool done = all ? ctx.bus.set_sampler_zones(*track, {}, "Clear Sampler")
                              : ctx.bus.remove_sampler_zone(*track, *zone);
        if (!done) {
            return fail(all ? "The sampler is already empty (or the track is frozen)"
                            : "No such zone (or the track is frozen)");
        }
        return {json{{"ok", true}, {"sampler", sampler_json(*ctx.bus.model().find_track(*track))}}, false};
    }
    if (name == "sampler_slice") {
        const auto track = required_track();
        sampler::SliceRequest request;
        if (const auto method = args.text("method")) {
            const auto parsed = core::parse_slice_method(*method);
            if (!parsed.has_value()) {
                return fail("method must be transients, beats or equal");
            }
            request.slicing.method = *parsed;
        }
        request.slicing.sensitivity = args.number("sensitivity", 0.0, 1.0).value_or(0.5);
        request.slicing.bpm = args.number("bpm", 20.0, 999.0).value_or(0.0);
        request.slicing.beats_per_slice = args.number("beats_per_slice", 1.0 / 64.0, 64.0).value_or(1.0);
        request.slicing.count = static_cast<int>(args.whole("count", core::kSamplerMaxZones).value_or(16));
        if (const auto key = args.note("base_key")) {
            request.zones.base_key = *key;
        }
        request.zones.one_shot = args.flag("one_shot").value_or(true);
        request.zones.cut_self = args.flag("cut_self").value_or(true);
        request.write_midi = args.flag("write_midi").value_or(false);
        request.at_beat = args.number("at_beat", 0.0, 1.0e7).value_or(0.0);
        request.source_bpm = args.number("source_bpm", 20.0, 999.0).value_or(0.0);
        const auto zone = args.id("zone_id");
        if (!args.problem.empty() || !track.has_value()) {
            return fail(args.problem.empty() ? "track_id is required" : args.problem);
        }
        const core::DeviceInstanceModel* device = sampler::find_sampler(ctx.bus.model(), *track);
        if (device == nullptr) {
            return fail("The track's instrument is not Baccan Sampler (baccan.sampler)");
        }
        if (device->samples.empty()) {
            return fail("The sampler has no sample to slice");
        }
        request.zone_id = zone.value_or(device->samples.front().slot);
        return result_of(sampler::slice(ctx.bus, *track, request), ctx.bus);
    }
    if (name == "sampler_send_clip") {
        const auto track = required_track();
        const auto clip = args.id("clip_id");
        const std::uint32_t target = args.id("target_track_id").value_or(0);
        const sampler::ImportOptions options = import_options(args);
        if (!args.problem.empty() || !track.has_value() || !clip.has_value()) {
            return fail(args.problem.empty() ? "track_id and clip_id are required" : args.problem);
        }
        return result_of(sampler::send_clip(ctx.bus, *track, *clip, target, ctx.directory(), options), ctx.bus);
    }
    if (name == "sampler_record") {
        return record(args, ctx);
    }
    if (name == "sampler_resample") {
        const std::uint32_t source = args.id("source_track_id").value_or(0);
        const std::uint32_t target = args.id("target_track_id").value_or(0);
        auto start = args.number("start_beat", 0.0, 1.0e7);
        auto end = args.number("end_beat", 0.0, 1.0e7);
        const sampler::ImportOptions options = import_options(
            args, {.auto_trim = true, .detect_root = true, .trim_db = sampler::kRecordTrimDb});
        if (!args.problem.empty()) {
            return fail(args.problem);
        }
        const core::TransportModel& transport = ctx.bus.model().transport;
        if (!start.has_value() && !end.has_value()) {
            start = transport.loop_start_beats;
            end = transport.loop_end_beats;
        }
        if (!start.has_value() || !end.has_value()) {
            return fail("Give both start_beat and end_beat, or neither (the loop region)");
        }
        return result_of(sampler::resample(ctx.bus, source, *start, *end, target, ctx.directory(), ctx.sample_rate,
                                           options),
                         ctx.bus);
    }
    if (name == "sampler_open_editor") {
        const auto track = required_track();
        if (!track.has_value() || sampler::find_sampler(ctx.bus.model(), *track) == nullptr) {
            return fail("track_id must name a track with Baccan Sampler");
        }
        const std::string view = args.text("view").value_or("");
        constexpr std::array<std::string_view, 10> kViews{"",       "classic",    "slice",   "zones",   "sample",
                                                          "envelopes", "filter", "modulation", "effects", "about"};
        if (!args.problem.empty() || std::ranges::find(kViews, view) == kViews.end()) {
            return fail("view must be classic, slice, zones, sample, envelopes, filter, modulation, effects or about");
        }
        if (!ctx.open_editor) {
            return fail("The sampler editor needs the application window");
        }
        ctx.open_editor(*track, view);
        return {json{{"ok", true}, {"track_id", *track}}, false};
    }
    return fail("Unknown sampler tool");
}

json build_resource_sampler_zones(const core::ProjectModel& project) {
    json samplers = json::array();
    for (const core::TrackModel& track : project.tracks) {
        if (track.instrument.has_value() && core::is_sampler(*track.instrument)) {
            samplers.push_back(sampler_json(track));
        }
    }
    return json{{"samplers", std::move(samplers)}};
}

} // namespace baccan::ai
