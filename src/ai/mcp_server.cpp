#include "ai/mcp_server.hpp"
#include "ai/mcp_listen.hpp"
#include "ai/mcp_refusals.hpp"
#include "ai/mcp_schema.hpp"
#include "ai/mcp_tune.hpp"
#include "ai/mcp_drums.hpp"
#include "ai/mcp_sampler.hpp"
#include "ai/mcp_activity.hpp"
#include "core/frame_profiler.hpp"
#include "core/job_registry.hpp"
#include "audio/device_editing.hpp"
#include "audio/device_presets.hpp"
#include "core/app_settings.hpp"
#include "core/param_text.hpp"
#include "core/preset_aliases.hpp"
#include "core/user_presets.hpp"

#include "ai/ai_dsp_worker_pool.hpp"
#include "audio/channel_strip.hpp"
#include "audio/engine_command.hpp"
#include "audio/track_render.hpp"
#include "core/flp_import.hpp"
#include "core/midi_file.hpp"
#include "core/paths.hpp"
#include "core/project_io.hpp"
#include "core/project_harmony.hpp"
#include "core/sample_library.hpp"
#include "core/project_session.hpp"
#include "core/wav_io.hpp"
#include "core/video_decoder.hpp"
#include "core/video_project.hpp"
#include "plugins/plugin_scanner.hpp"

#include <nlohmann/json.hpp>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iterator>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace baccan::ai {

namespace {

using json = nlohmann::json;

bool equals_case_insensitive(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        const char ca = (a[i] >= 'A' && a[i] <= 'Z') ? static_cast<char>(a[i] - 'A' + 'a') : a[i];
        const char cb = (b[i] >= 'A' && b[i] <= 'Z') ? static_cast<char>(b[i] - 'A' + 'a') : b[i];
        if (ca != cb) {
            return false;
        }
    }
    return true;
}

bool contains_case_insensitive(std::string_view haystack, std::string_view needle) noexcept {
    if (needle.empty() || haystack.size() < needle.size()) {
        return false;
    }
    const auto found = std::ranges::search(
        haystack, needle,
        [](char a, char b) {
            const char ca = (a >= 'A' && a <= 'Z') ? static_cast<char>(a - 'A' + 'a') : a;
            const char cb = (b >= 'A' && b <= 'Z') ? static_cast<char>(b - 'A' + 'a') : b;
            return ca == cb;
        });
    return !found.empty();
}

std::optional<std::uint32_t> resolve_param_id_by_name(
    const audio::AudioDevice& dev,
    std::string_view          query) {
    const std::string query_slug = core::param_slug(query);
    const std::uint32_t count = dev.param_count();
    for (std::uint32_t i = 0; i < count; ++i) {
        const audio::ParamInfo info = dev.param_info(i);
        if (equals_case_insensitive(info.name, query) ||
            core::param_slug(info.name) == query_slug) {
            return info.id;
        }
    }
    return std::nullopt;
}

const char* track_category_label(core::TrackCategory kind) noexcept {
    switch (kind) {
    case core::TrackCategory::Instrument:
        return "instrument";
    case core::TrackCategory::Audio:
        return "audio";
    case core::TrackCategory::Aux:
        return "aux";
    case core::TrackCategory::Group:
        return "group";
    }
    return "instrument";
}

std::optional<core::TrackCategory> parse_track_category(std::string_view s) noexcept {
    if (s == "instrument" || s == "Instrument" || s == "inst") {
        return core::TrackCategory::Instrument;
    }
    if (s == "audio" || s == "Audio") {
        return core::TrackCategory::Audio;
    }
    if (s == "aux" || s == "Aux" || s == "return") {
        return core::TrackCategory::Aux;
    }
    if (s == "group" || s == "Group" || s == "bus") {
        return core::TrackCategory::Group;
    }
    return std::nullopt;
}

float linear_to_dbfs(float linear) noexcept {
    if (linear <= 1e-6F) {
        return -120.0F;
    }
    return 20.0F * std::log10(linear);
}

std::optional<std::uint32_t> parse_u32(std::string_view sv) noexcept {
    std::uint32_t val = 0;
    const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), val);
    if (ec == std::errc{} && ptr == (sv.data() + sv.size())) {
        return val;
    }
    return std::nullopt;
}

/// `baccan://analysis/harmony[?tracks=1,2&clips=3]`: nullopt for a malformed query (a typo must not
/// silently analyse the whole project).
std::optional<core::HarmonySelection> parse_harmony_query(std::string_view uri) {
    constexpr std::string_view kBase = "baccan://analysis/harmony";
    if (!uri.starts_with(kBase)) {
        return std::nullopt;
    }
    uri.remove_prefix(kBase.size());
    core::HarmonySelection out;
    if (uri.empty()) {
        return out;
    }
    if (uri.front() != '?') {
        return std::nullopt;
    }
    uri.remove_prefix(1);
    while (!uri.empty()) {
        const std::size_t amp = uri.find('&');
        const std::string_view pair = uri.substr(0, amp);
        uri = amp == std::string_view::npos ? std::string_view{} : uri.substr(amp + 1);
        const std::size_t eq = pair.find('=');
        if (eq == std::string_view::npos) {
            return std::nullopt;
        }
        const std::string_view name = pair.substr(0, eq);
        std::string_view value = pair.substr(eq + 1);
        if (name != "tracks" && name != "clips") {
            return std::nullopt;
        }
        std::vector<std::uint32_t>& ids = name == "tracks" ? out.track_ids : out.clip_ids;
        while (true) {
            const std::size_t comma = value.find(',');
            const auto id = parse_u32(value.substr(0, comma));
            if (!id.has_value()) {
                return std::nullopt;
            }
            ids.push_back(*id);
            if (comma == std::string_view::npos) {
                break;
            }
            value.remove_prefix(comma + 1);
        }
    }
    return out;
}

json make_jsonrpc_result(const json& id, json result) {
    return json{
        {"jsonrpc", "2.0"},
        {"id", id},
        {"result", std::move(result)},
    };
}

json make_jsonrpc_error(const json& id, int code, std::string_view message) {
    return json{
        {"jsonrpc", "2.0"},
        {"id", id},
        {"error", {{"code", code}, {"message", std::string(message)}}},
    };
}

json make_tool_response(const json& payload, bool is_error = false) {
    return json{
        {"content", json::array({{{"type", "text"}, {"text", payload.dump()}}})},
        {"structuredContent", payload},
        {"isError", is_error},
    };
}

/// Units of the normalized 0..1 values tools take, for descriptions and error messages.
constexpr const char* kParamUnits =
    "plugin parameter values are normalized, not Hz, dB or seconds: read the current value and its "
    "display from baccan://plugins/{instance_id}/parameters";
constexpr const char* kAutomationUnits =
    "automation values are normalized: volume and send level 0 = -60 dB, 0.909 = 0 dB, 1 = +6 dB; "
    "pan 0 = left, 0.5 = centre, 1 = right; device_param = the parameter's normalized value";

/// A normalized argument. A value outside 0..1 (usually Hz or dB sent by mistake) is refused with
/// `units` in the message, never clamped in silence; only rounding noise is absorbed.
std::optional<float> normalized_value(const json& value, std::string_view what, const char* units,
                                      std::string& error) {
    constexpr double kSlack = 1e-6;
    if (!value.is_number()) {
        error = std::string(what) + " must be a number from 0 to 1: " + units;
        return std::nullopt;
    }
    const double v = value.get<double>();
    if (!std::isfinite(v) || v < -kSlack || v > 1.0 + kSlack) {
        error = std::string(what) + " " + value.dump() + " is outside 0..1: " + units; // as it was sent
        return std::nullopt;
    }
    return static_cast<float>(std::clamp(v, 0.0, 1.0));
}

/// A value in physical units that the project limits to [lo, hi]: applied clamped, and the reply
/// says so in `clamped`.
float limited(float requested, float lo, float hi, const char* name, json& clamped) {
    const float applied = std::clamp(requested, lo, hi);
    if (applied != requested) {
        clamped.push_back({{"argument", name},
                           {"requested", requested},
                           {"applied", applied},
                           {"min", lo},
                           {"max", hi}});
    }
    return applied;
}

json automation_points_schema() {
    json beat = {{"type", "number"}, {"description", "Timeline position in beats"}};
    json value = {{"type", "number"}, {"minimum", 0}, {"maximum", 1}};
    value["description"] = std::string("0..1; ") + kAutomationUnits;
    json point = {{"type", "object"}, {"required", json::array({"beat", "value"})}};
    point["properties"] = {{"beat", std::move(beat)}, {"value", std::move(value)}};
    json points = {{"type", "array"}, {"description", "Every value must be 0..1, else nothing changes"}};
    points["items"] = std::move(point);
    return points;
}

/// Whether a device can be made from this id: built-in (also the old `builtin.*` ids) or a plugin
/// the scanner found working.
bool is_known_plugin_id(const std::string& plugin_id) {
    return audio::create_builtin_device(plugin_id, false) != nullptr ||
           plugins::PluginScanner::global().find_descriptor(plugin_id).has_value();
}

/// The first name in `object` that is not in `known`, as `"name"`; empty when all are known.
std::string unknown_field(const json& object, std::initializer_list<std::string_view> known) {
    for (auto it = object.begin(); it != object.end(); ++it) {
        if (std::ranges::find(known, std::string_view(it.key())) == known.end()) {
            return json(it.key()).dump();
        }
    }
    return {};
}

/// A value as it was sent, shortened for an error message.
std::string shown(const json& value) {
    std::string text = value.dump(-1, ' ', false, json::error_handler_t::replace);
    if (text.size() > 48) {
        text.resize(48);
        text += "...";
    }
    return text;
}

constexpr const char* kNoteShape = "a note is {pitch, start_beat, length_beats, velocity} (also bend_start, bend_end)";

/// The notes of `clip_create_midi`. A note that is not exactly what it says refuses the whole clip: a
/// default put in its place would be a note nobody wrote.
std::optional<std::vector<core::MidiNote>> read_midi_notes(const json& args, json& clamped, std::string& error) {
    const auto list = args.find("notes_array");
    if (list == args.end() || !list->is_array()) {
        error = std::string("notes_array is required, an array of notes: ") + kNoteShape;
        return std::nullopt;
    }
    std::vector<core::MidiNote> notes;
    notes.reserve(list->size());
    for (const json& item : *list) {
        const std::string where = "notes_array[" + std::to_string(notes.size()) + "]";
        if (!item.is_object()) {
            error = where + " is " + shown(item) + ", not a note: " + kNoteShape;
            return std::nullopt;
        }
        // note_id is what the track resource reports; new notes get new ids.
        if (const std::string other = unknown_field(item, {"pitch", "velocity", "start_beat", "length_beats",
                                                           "bend_start", "bend_end", "note_id"});
            !other.empty()) {
            error = where + " has an unknown field " + other + ": " + kNoteShape;
            return std::nullopt;
        }
        const auto number = [&](const char* key, double lo, double hi, const char* meaning,
                                std::optional<double> fallback) -> std::optional<double> {
            const auto it = item.find(key);
            if (it == item.end()) {
                if (!fallback.has_value()) {
                    error = where + " has no " + key + " (" + meaning + ")";
                }
                return fallback;
            }
            const double v = it->is_number() ? it->get<double>() : 0.0;
            if (!it->is_number() || !std::isfinite(v) || v < lo || v > hi) {
                error = where + "." + key + " " + shown(*it) + " is not valid: " + meaning;
                return std::nullopt;
            }
            return v;
        };
        constexpr double kAny = 1e7;
        constexpr const char* kPitch = "a MIDI note number, a whole number from 0 to 127 (60 = C4)";
        constexpr const char* kVelocity = "a whole number from 1 to 127, not a fraction of 1";
        const auto pitch = number("pitch", 0.0, 127.0, kPitch, std::nullopt);
        const auto velocity = pitch ? number("velocity", 1.0, 127.0, kVelocity, 100.0) : std::nullopt;
        const auto start = velocity
                               ? number("start_beat", 0.0, kAny, "beats from the clip start, 0 or more", std::nullopt)
                               : std::nullopt;
        const auto length = start ? number("length_beats", 0.0, kAny, "the note's length in beats, above 0",
                                           std::nullopt)
                                  : std::nullopt;
        const double glide = core::kMaxGlideSemitones;
        const auto bend_start = length ? number("bend_start", -glide, glide, "semitones of glide", 0.0) : std::nullopt;
        const auto bend_end = bend_start ? number("bend_end", -glide, glide, "semitones of glide", 0.0) : std::nullopt;
        if (!bend_end.has_value()) {
            return std::nullopt;
        }
        if (std::floor(*pitch) != *pitch || std::floor(*velocity) != *velocity) {
            const bool bad_pitch = std::floor(*pitch) != *pitch;
            error = where + (bad_pitch ? ".pitch " : ".velocity ") + shown(item[bad_pitch ? "pitch" : "velocity"]) +
                    " is not valid: " + (bad_pitch ? kPitch : kVelocity);
            return std::nullopt;
        }
        if (!(*length > 0.0)) {
            error = where + ".length_beats must be above 0";
            return std::nullopt;
        }
        core::MidiNote n{};
        n.note_id = static_cast<std::uint32_t>(notes.size() + 1U);
        n.pitch = static_cast<std::uint8_t>(*pitch);
        n.velocity = static_cast<std::uint8_t>(*velocity);
        n.start_beat = *start;
        constexpr double kShortest = 0.05;
        n.length_beats = std::max(*length, kShortest);
        if (*length < kShortest) {
            clamped.push_back({{"argument", where + ".length_beats"},
                               {"requested", *length},
                               {"applied", kShortest},
                               {"min", kShortest}});
        }
        n.bend_start = static_cast<float>(*bend_start);
        n.bend_end = static_cast<float>(*bend_end);
        notes.push_back(n);
    }
    return notes;
}

/// "#RRGGBB", "#RRGGBBAA" (the '#' or "0x" optional) as 0xRRGGBBAA.
std::optional<std::uint32_t> parse_hex_color(std::string_view text) {
    if (text.starts_with("#")) {
        text.remove_prefix(1);
    } else if (text.starts_with("0x") || text.starts_with("0X")) {
        text.remove_prefix(2);
    }
    if (text.size() != 6 && text.size() != 8) {
        return std::nullopt;
    }
    std::uint32_t value = 0;
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), value, 16);
    if (ec != std::errc{} || end != text.data() + text.size()) {
        return std::nullopt;
    }
    return text.size() == 6 ? (value << 8U) | 0xFFU : value;
}

/// The colour of `track_set_color`: `color_hex`, or `color_rgba` as 0xRRGGBBAA. A fully transparent
/// colour is refused: it is what an 0xRRGGBB number (or 0) turns into.
std::optional<std::uint32_t> read_track_color(const json& args, std::string& error) {
    constexpr const char* kShape =
        "give color_hex as \"#RRGGBB\" (red is \"#FF0000\"), or color_rgba as the number 0xRRGGBBAA "
        "(opaque red is 4278190335)";
    const bool hex = args.contains("color_hex");
    if (hex == args.contains("color_rgba")) {
        error = std::string(hex ? "give one of color_hex and color_rgba, not both: " : "no colour: ") + kShape;
        return std::nullopt;
    }
    const json& value = args[hex ? "color_hex" : "color_rgba"];
    std::optional<std::uint32_t> color;
    if (value.is_string()) {
        color = parse_hex_color(value.get<std::string>());
    } else if (!hex && value.is_number_unsigned() && value.get<std::uint64_t>() <= 0xFFFFFFFFULL) {
        color = value.get<std::uint32_t>();
    }
    if (!color.has_value() || (*color & 0xFFU) == 0U) {
        error = std::string(hex ? "color_hex " : "color_rgba ") + shown(value) +
                (color.has_value() ? " is fully transparent: " : " is not a colour: ") + kShape;
        return std::nullopt;
    }
    return color;
}

/// Ids `plugin_load` takes for a slot: the built-ins (installed CLAP / VST3 plugins are in the catalog).
json builtin_plugin_ids(bool instrument) {
    json ids = json::array();
    for (const auto& d : plugins::PluginScanner::global().listed_descriptors()) {
        if (d.format == plugins::PluginFormat::Builtin && (instrument ? d.is_instrument : d.is_effect)) {
            ids.push_back(d.id);
        }
    }
    return ids;
}

/// Why the project refused to put a device in that slot.
std::string load_refusal(const core::ProjectModel& project, std::uint32_t track_id, int slot_index) {
    const std::string track = "track " + std::to_string(track_id);
    const core::TrackModel* t = project.find_track(track_id);
    if (track_id != 0U && t == nullptr) {
        return "there is no " + track;
    }
    if (slot_index == -1 && (t == nullptr || t->kind != core::TrackCategory::Instrument)) {
        return (t == nullptr ? std::string("the Master") : track + " is not an instrument track and") +
               " has no instrument slot: use slot_role \"insert_fx\"";
    }
    const int slots = static_cast<int>(core::TrackModel::kMaxInserts);
    if (slot_index >= slots || slot_index < -1) {
        return "slot_index must be 0.." + std::to_string(slots - 1);
    }
    if (t != nullptr && t->frozen) {
        return track + " is frozen: unfreeze it first";
    }
    return "the project refused the change";
}

/// The device slot `plugin_load` writes to (-1 = the instrument); nullptr when there is no such slot.
const std::optional<core::DeviceInstanceModel>* device_slot(const core::ProjectModel& project, std::uint32_t track_id,
                                                            int slot_index) {
    if (track_id == 0U) {
        return slot_index >= 0 && std::cmp_less(slot_index, core::MasterModel::kMaxInserts)
                   ? &project.master.inserts[static_cast<std::size_t>(slot_index)]
                   : nullptr;
    }
    const core::TrackModel* t = project.find_track(track_id);
    if (t == nullptr) {
        return nullptr;
    }
    if (slot_index == -1) {
        return &t->instrument;
    }
    return slot_index >= 0 && std::cmp_less(slot_index, core::TrackModel::kMaxInserts)
               ? &t->inserts[static_cast<std::size_t>(slot_index)]
               : nullptr;
}

std::string track_label(std::uint32_t track_id) {
    return track_id == 0U ? std::string("the Master") : "track " + std::to_string(track_id);
}

/// The effect slots of a track (or the Master) with nothing in them.
std::vector<int> free_inserts(const core::ProjectModel& project, std::uint32_t track_id) {
    std::vector<int> free;
    for (int i = 0; const auto* slot = device_slot(project, track_id, i); ++i) {
        if (!slot->has_value()) {
            free.push_back(i);
        }
    }
    return free;
}

/// Why an effect was not put into the slot that holds `held`, and what to do instead.
std::string occupied_refusal(const core::ProjectModel& project, std::uint32_t track_id, int slot_index,
                             const core::DeviceInstanceModel& held) {
    std::string free;
    for (const int i : free_inserts(project, track_id)) {
        free += (free.empty() ? "" : ", ") + std::to_string(i);
    }
    return "slot " + std::to_string(slot_index) + " of " + track_label(track_id) + " already holds " +
           held.plugin_id + " (instance " + std::to_string(held.instance_id) + "). " +
           (free.empty() ? std::string("No slot is free: ")
                         : "To add an effect, leave slot_index out or give a free one (free: " + free + "). Only to swap it, ") +
           "pass replace: true, which drops that effect and its settings";
}

/// Why `plugin_load` without a `slot_index` found no place for an effect.
std::string full_refusal(const core::ProjectModel& project, std::uint32_t track_id) {
    std::string held;
    for (int i = 0; const auto* slot = device_slot(project, track_id, i); ++i) {
        if (slot->has_value()) {
            held += (held.empty() ? "" : ", ") + std::to_string(i) + " " + (*slot)->plugin_id;
        }
    }
    return "every effect slot of " + track_label(track_id) + " is taken (" + held +
           "): only to swap one, give its slot_index and replace: true";
}

/// Why `clip_split` cut nothing.
std::string split_refusal(const core::ProjectModel& project, std::uint32_t track_id, std::uint32_t clip_id,
                          double at_beat) {
    const core::TrackModel* t = project.find_track(track_id);
    if (t == nullptr) {
        return "there is no " + track_label(track_id);
    }
    const auto end_of = [](const core::ClipModel& c) { return c.start_beat + c.length_beats; };
    const core::ClipModel* clip = project.find_clip(track_id, clip_id);
    if (clip == nullptr) {
        if (t->clips.empty()) {
            return track_label(track_id) + " has no clips";
        }
        constexpr std::size_t kListed = 12;
        std::string listed;
        for (std::size_t i = 0; i < std::min(t->clips.size(), kListed); ++i) {
            const core::ClipModel& c = t->clips[i];
            listed += (listed.empty() ? "" : ", ") + std::to_string(c.clip_id) + " (beats " + shown(c.start_beat) +
                      " to " + shown(end_of(c)) + ")";
        }
        if (t->clips.size() > kListed) {
            listed += ", ... (baccan://tracks/" + std::to_string(track_id) + " has them all)";
        }
        return track_label(track_id) + " has no clip " + std::to_string(clip_id) + ". Its clips: " + listed;
    }
    if (t->frozen) {
        return track_label(track_id) + " is frozen: unfreeze it first";
    }
    return "at_beat " + shown(at_beat) + " does not cut clip " + std::to_string(clip_id) + ", which runs from beat " +
           shown(clip->start_beat) + " to " + shown(end_of(*clip)) +
           ": at_beat is a beat of the timeline (not counted from the clip's start) and must lie more than " +
           shown(core::CommandBus::kSplitMarginBeats) + " beats inside both ends";
}

/// Where a track sits in its part of the track list: source and aux tracks are ordered apart.
struct ListPlace {
    std::size_t index{0};
    std::size_t count{0};
    bool aux{false};
};

std::optional<ListPlace> list_place(const core::ProjectModel& project, std::uint32_t track_id) {
    const core::TrackModel* t = project.find_track(track_id);
    if (t == nullptr) {
        return std::nullopt;
    }
    ListPlace place{0, 0, t->kind == core::TrackCategory::Aux};
    for (const core::TrackModel& other : project.tracks) {
        if ((other.kind == core::TrackCategory::Aux) != place.aux) {
            continue;
        }
        if (&other == t) {
            place.index = place.count;
        }
        ++place.count;
    }
    return place;
}

/// Why `track_move` moved nothing.
std::string move_refusal(const core::ProjectModel& project, std::uint32_t track_id, std::size_t to_index) {
    if (track_id == 0U) {
        return "the Master cannot be moved";
    }
    const auto place = list_place(project, track_id);
    if (!place.has_value()) {
        return "there is no " + track_label(track_id);
    }
    if (std::min(to_index, place->count - 1) != place->index) {
        return "the project refused the change";
    }
    return track_label(track_id) + " is already at index " + std::to_string(place->index) + " of the " +
           (place->aux ? "aux" : "source") + " tracks (indexes 0.." + std::to_string(place->count - 1) +
           "; source and aux tracks are ordered apart), so nothing moved. track_move only reorders the track list: "
           "to pan a track use mixer_set_strip";
}

struct DeviceSlotRef {
    std::uint32_t                                 track_id{0};
    int                                           slot_index{-1};
    std::uint32_t                                 instance_id{0};
    std::string                                   plugin_id;
    audio::AudioDevice*                           device{nullptr};
    std::unique_ptr<audio::AudioDevice>           temp_device;
    std::vector<std::pair<std::uint32_t, float>>  model_params;
};

/// The project's record of a slot (-1 = instrument; track 0 = Master), null when it is empty.
const core::DeviceInstanceModel* model_device(const core::ProjectModel& project, std::uint32_t track_id,
                                              int slot_index) {
    const std::optional<core::DeviceInstanceModel>* slot = nullptr;
    if (track_id == 0) {
        if (slot_index >= 0 && std::cmp_less(slot_index, core::MasterModel::kMaxInserts)) {
            slot = &project.master.inserts[static_cast<std::size_t>(slot_index)];
        }
    } else if (const core::TrackModel* t = project.find_track(track_id); t != nullptr) {
        if (slot_index == -1) {
            slot = &t->instrument;
        } else if (slot_index >= 0 && std::cmp_less(slot_index, core::TrackModel::kMaxInserts)) {
            slot = &t->inserts[static_cast<std::size_t>(slot_index)];
        }
    }
    return slot != nullptr && slot->has_value() ? &**slot : nullptr;
}

bool track_frozen(const core::ProjectModel& project, std::uint32_t track_id) {
    const core::TrackModel* t = track_id != 0 ? project.find_track(track_id) : nullptr;
    return t != nullptr && t->frozen;
}

audio::AudioDevice* ensure_slot_device(DeviceSlotRef& slot) {
    if (slot.device != nullptr) {
        return slot.device;
    }
    if (!slot.temp_device && !slot.plugin_id.empty()) {
        slot.temp_device = plugins::PluginScanner::global().create_device(slot.plugin_id, false);
        if (slot.temp_device != nullptr) {
            for (const auto& [pid, val] : slot.model_params) {
                slot.temp_device->set_param_normalized(pid, val);
            }
        }
    }
    return slot.temp_device.get();
}

std::optional<DeviceSlotRef> find_device_by_instance_id(
    const core::ProjectModel& project,
    const audio::AudioGraph&  graph,
    std::uint32_t             instance_id) {
    for (const auto& tm : project.tracks) {
        const audio::ChannelStrip* strip = graph.find_strip(tm.track_id);
        if (const auto& inst_opt = tm.instrument;
            inst_opt.has_value() && inst_opt->instance_id == instance_id) {
            return DeviceSlotRef{
                tm.track_id,
                -1,
                inst_opt->instance_id,
                inst_opt->plugin_id,
                strip != nullptr ? strip->instrument() : nullptr,
                nullptr,
                inst_opt->params,
            };
        }
        for (std::size_t idx = 0; idx < tm.inserts.size(); ++idx) {
            if (const auto& ins_opt = tm.inserts[idx];
                ins_opt.has_value() && ins_opt->instance_id == instance_id) {
                return DeviceSlotRef{
                    tm.track_id,
                    static_cast<int>(idx),
                    ins_opt->instance_id,
                    ins_opt->plugin_id,
                    strip != nullptr ? strip->insert(idx) : nullptr,
                    nullptr,
                    ins_opt->params,
                };
            }
        }
    }
    const audio::ChannelStrip* master = graph.master_strip();
    for (std::size_t idx = 0; idx < project.master.inserts.size(); ++idx) {
        if (const auto& ins_opt = project.master.inserts[idx];
            ins_opt.has_value() && ins_opt->instance_id == instance_id) {
            return DeviceSlotRef{
                0U,
                static_cast<int>(idx),
                ins_opt->instance_id,
                ins_opt->plugin_id,
                master != nullptr ? master->insert(idx) : nullptr,
                nullptr,
                ins_opt->params,
            };
        }
    }
    return std::nullopt;
}

std::optional<DeviceSlotRef> resolve_device_slot(
    const core::ProjectModel& project,
    const audio::AudioGraph&  graph,
    const json&               args) {
    if (args.contains("instance_id") && args["instance_id"].is_number_unsigned()) {
        const std::uint32_t iid = args["instance_id"].get<std::uint32_t>();
        if (iid != 0U) {
            if (auto found = find_device_by_instance_id(project, graph, iid); found.has_value()) {
                return found;
            }
        }
    }
    if (args.contains("track_id") && args["track_id"].is_number_unsigned()) {
        const std::uint32_t tid = args["track_id"].get<std::uint32_t>();
        int sidx = args.value("slot_index", -1);
        if (args.contains("slot_role") && args["slot_role"].is_string()) {
            const std::string role = args["slot_role"].get<std::string>();
            if (role == "instrument") {
                sidx = -1;
            } else if (sidx < 0) {
                sidx = 0;
            }
        }
        if (tid == 0U) {
            if (sidx >= 0 && static_cast<std::size_t>(sidx) < project.master.inserts.size()) {
                const auto& ins_opt = project.master.inserts[static_cast<std::size_t>(sidx)];
                const audio::ChannelStrip* master = graph.master_strip();
                return DeviceSlotRef{
                    0U,
                    sidx,
                    ins_opt.has_value() ? ins_opt->instance_id : 0U,
                    ins_opt.has_value() ? ins_opt->plugin_id : std::string{},
                    master != nullptr ? master->insert(static_cast<std::size_t>(sidx)) : nullptr,
                    nullptr,
                    ins_opt.has_value() ? ins_opt->params
                                        : std::vector<std::pair<std::uint32_t, float>>{},
                };
            }
        } else if (const core::TrackModel* tm = project.find_track(tid); tm != nullptr) {
            const audio::ChannelStrip* strip = graph.find_strip(tid);
            if (sidx == -1) {
                return DeviceSlotRef{
                    tid,
                    -1,
                    tm->instrument.has_value() ? tm->instrument->instance_id : 0U,
                    tm->instrument.has_value() ? tm->instrument->plugin_id : std::string{},
                    strip != nullptr ? strip->instrument() : nullptr,
                    nullptr,
                    tm->instrument.has_value() ? tm->instrument->params
                                               : std::vector<std::pair<std::uint32_t, float>>{},
                };
            }
            if (sidx >= 0 && static_cast<std::size_t>(sidx) < tm->inserts.size()) {
                const auto& ins_opt = tm->inserts[static_cast<std::size_t>(sidx)];
                return DeviceSlotRef{
                    tid,
                    sidx,
                    ins_opt.has_value() ? ins_opt->instance_id : 0U,
                    ins_opt.has_value() ? ins_opt->plugin_id : std::string{},
                    strip != nullptr ? strip->insert(static_cast<std::size_t>(sidx)) : nullptr,
                    nullptr,
                    ins_opt.has_value() ? ins_opt->params
                                        : std::vector<std::pair<std::uint32_t, float>>{},
                };
            }
        }
    }
    return std::nullopt;
}

/// The choices of a switch-like parameter (filter type, mode, shape...): what it shows and the
/// normalized value that selects it. Empty for a continuous one. Found by asking the device to format
/// the whole range, so it is for the built-in devices only.
json parameter_choices(const audio::AudioDevice& device, std::uint32_t param_id) {
    constexpr int kSteps = 512;
    constexpr std::size_t kMaxChoices = 64;
    struct Run {
        std::string label;
        int first = 0;
        int last = 0;
    };
    std::vector<Run> runs;
    for (int k = 0; k <= kSteps; ++k) {
        std::array<char, 64> text{};
        device.format_param(param_id, static_cast<float>(k) / static_cast<float>(kSteps), text.data(), text.size());
        if (runs.empty() || runs.back().label != text.data()) {
            if (runs.size() >= kMaxChoices) {
                return json::array();
            }
            runs.push_back({text.data(), k, k});
        } else {
            runs.back().last = k;
        }
    }
    json out = json::array();
    if (runs.size() < 2) {
        return out;
    }
    for (std::size_t i = 0; i < runs.size(); ++i) {
        // The ends select themselves; in between, the middle of the stretch that shows the label.
        const double at = i == 0                  ? 0.0
                          : i + 1 == runs.size()  ? 1.0
                                                  : 0.5 * (runs[i].first + runs[i].last) / kSteps;
        out.push_back({{"label", runs[i].label}, {"normalized_value", at}});
    }
    return out;
}

/// The value a text selects: a choice's label, or what the parameter displays ("1.2 kHz", "-6 dB").
/// A number outside the range takes the nearest end, which `clamped` then says; a unit the parameter
/// does not use is refused.
std::optional<float> value_from_text(const audio::AudioDevice& device, std::uint32_t param_id,
                                     const std::string& text, std::string& error, json& clamped) {
    const core::ParamFormatFn format = [&device, param_id](float v, char* buf, std::size_t size) {
        device.format_param(param_id, v, buf, size);
    };
    const auto shown_at = [&format](float v) {
        std::array<char, 64> buf{};
        format(v, buf.data(), buf.size());
        return std::string(buf.data());
    };
    core::ParamTextReport report;
    if (float value = 0.0F; core::parse_param_text(format, text, value, &report)) {
        // The generic parser checked the unit and the range; a device that reads its own text (the
        // Baccan Limiter, a plugin's own text_to_value) then gives the exact value, as the app's
        // own "type a value" box does ("5 ms" is 5.0 ms, not the nearest step of the display).
        if (float exact = 0.0F; device.parse_param_text(param_id, text.c_str(), exact) && std::isfinite(exact)) {
            value = std::clamp(exact, 0.0F, 1.0F);
        }
        if (report.clamped) {
            clamped.push_back({{"argument", "value_text"},
                               {"param_id", param_id},
                               {"requested", text},
                               {"applied", shown_at(value)}});
        }
        return value;
    }
    if (report.foreign_unit) {
        error = "value_text \"" + text + "\" is in a unit this parameter does not use: it shows \"" + shown_at(0.0F) +
                "\" to \"" + shown_at(1.0F) + "\"";
        return std::nullopt;
    }
    std::string examples;
    std::size_t listed = 0;
    for (const json& choice : parameter_choices(device, param_id)) {
        if (listed++ < 24) {
            examples += (examples.empty() ? "" : ", ") + choice.at("label").get<std::string>();
        }
    }
    std::array<char, 64> shown_now{};
    device.format_param(param_id, device.get_param_normalized(param_id), shown_now.data(), shown_now.size());
    error = "value_text \"" + text + "\" means nothing to this parameter" +
            (examples.empty() ? std::string(": write it as the parameter shows it, e.g. \"") + shown_now.data() + "\""
                              : ". Choices: " + examples);
    return std::nullopt;
}

json build_resource_project_summary(
    const core::ProjectModel& project,
    const audio::AudioEngine& engine) {
    const auto& tp = engine.transport();
    json tracks_arr = json::array();
    double max_beat = project.transport.loop_end_beats;

    for (const auto& tm : project.tracks) {
        for (const auto& clip : tm.clips) {
            max_beat = std::max(max_beat, clip.start_beat + clip.length_beats);
        }
        std::string inst_id;
        std::uint32_t inst_instance_id = 0;
        if (const auto& inst_opt = tm.instrument; inst_opt.has_value()) {
            inst_id          = inst_opt->plugin_id;
            inst_instance_id = inst_opt->instance_id;
        }
        tracks_arr.push_back({
            {"track_id", tm.track_id},
            {"name", tm.name},
            {"kind", track_category_label(tm.kind)},
            {"clip_count", tm.clips.size()},
            {"instrument_id", inst_id},
            {"instrument_instance_id", inst_instance_id},
            {"mute", tm.strip.mute},
            {"solo", tm.strip.solo},
        });
    }

    return json{
        {"title", project.title},
        {"bpm", project.transport.bpm},
        {"time_signature", {project.transport.time_sig_num, project.transport.time_sig_den}},
        {"tempo_points", [&] {
            json a = json::array();
            for (const auto& tp : project.transport.tempo_points) {
                a.push_back({{"beat", tp.beat}, {"bpm", tp.bpm}, {"ramp", tp.ramp}});
            }
            return a;
        }()},
        {"signature_points", [&] {
            json a = json::array();
            for (const auto& sp : project.transport.signature_points) {
                a.push_back({{"beat", sp.beat}, {"num", sp.num}, {"den", sp.den}});
            }
            return a;
        }()},
        {"time_sig_num", project.transport.time_sig_num},
        {"time_sig_den", project.transport.time_sig_den},
        {"loop_enabled", project.transport.loop_enabled},
        {"loop_start_beats", project.transport.loop_start_beats},
        {"loop_end_beats", project.transport.loop_end_beats},
        {"play_scope", build_play_scope(engine)},
        {"length_beats", max_beat},
        {"markers", [&project]() {
             json arr = json::array();
             for (const core::MarkerModel& m : project.markers) {
                 arr.push_back({{"marker_id", m.marker_id}, {"beat", m.beat}, {"name", m.name},
                                {"color", m.color_rgba}});
             }
             return arr;
         }()},
        {"video", project.video.has_value()
                      ? json{{"path", project.video->path},
                             {"start_beat", project.video->start_beat},
                             {"offset_seconds", project.video->offset_seconds},
                             {"opacity", project.video->opacity}}
                      : json(nullptr)},
        {"lyrics", [&project]() {
             json arr = json::array();
             for (const core::LyricLineModel& l : project.lyrics) {
                 arr.push_back({{"line_id", l.line_id}, {"start_beat", l.start_beat},
                                {"length_beats", l.length_beats}, {"text", l.text}});
             }
             return arr;
         }()},
        {"playing", tp.is_playing()},
        {"metronome_enabled", tp.metronome_enabled()},
        {"position_samples", tp.sample_position()},
        {"position_beats", tp.beat_position()},
        {"tracks", std::move(tracks_arr)},
        {"engine", {
            {"backend", engine.backend_name()},
            {"running", engine.telemetry().backend_running.load()},
            {"jack_connected", engine.telemetry().jack_connected.load()},
            {"sample_rate", engine.telemetry().sample_rate.load()},
            {"buffer_size", engine.telemetry().buffer_size.load()},
            {"cpu_load_percent", engine.telemetry().cpu_load_percent.load()},
            {"xruns", engine.telemetry().xrun_count.load()},
            // M24 plugin delay compensation: latency of the whole mix at the Master output
            {"pdc_latency_samples", engine.graph().total_latency_samples()},
        }},
    };
}

/// D-022: the tempo settings of an audio clip, as the resources and clip_set_tempo report them.
void add_clip_tempo(json& out, const core::ClipModel& clip, std::uint32_t track_id,
                    const audio::TempoStretchService* stretcher) {
    out["follow_tempo"] = core::clip_follows_tempo(clip);
    out["source_bpm"] = clip.source_tempo.known() ? json(clip.source_tempo.bpm) : json(nullptr);
    if (!clip.source_tempo.points.empty()) {
        out["source_tempo_changes"] = clip.source_tempo.points.size();
    }
    if (stretcher != nullptr && core::clip_follows_tempo(clip) && clip.preserve_pitch) {
        const audio::StretchStatus status = stretcher->status(track_id, clip.clip_id);
        out["tempo_stretch"] = audio::stretch_state_name(status.state);
    }
}

std::optional<json> build_resource_track_detail(
    const core::ProjectModel& project,
    std::uint32_t             track_id,
    const audio::TempoStretchService* stretcher) {
    const core::TrackModel* tm = project.find_track(track_id);
    if (tm == nullptr) {
        return std::nullopt;
    }

    json clips_arr = json::array();
    for (const auto& clip : tm->clips) {
        json notes_arr = json::array();
        for (const auto& n : clip.notes) {
            notes_arr.push_back({
                {"note_id", n.note_id},
                {"pitch", n.pitch},
                {"velocity", n.velocity},
                {"start_beat", n.start_beat},
                {"length_beats", n.length_beats},
            });
            if (n.has_glide()) { // M23 glide: pitch slides from pitch+bend_start to pitch+bend_end
                notes_arr.back()["bend_start"] = n.bend_start;
                notes_arr.back()["bend_end"] = n.bend_end;
            }
        }
        clips_arr.push_back({
            {"clip_id", clip.clip_id},
            {"name", clip.name},
            {"kind", clip.kind == core::ClipKind::Midi ? "midi" : "audio"},
            {"start_beat", clip.start_beat},
            {"length_beats", clip.length_beats},
            {"muted", clip.muted},
            {"notes", std::move(notes_arr)},
            {"controllers", [&] {
                json lanes = json::array();
                for (const auto& lane : clip.controllers) {
                    json pts = json::array();
                    for (const auto& pt : lane.points) {
                        pts.push_back({{"point_id", pt.point_id}, {"beat", pt.beat}, {"value", pt.value}});
                    }
                    lanes.push_back({{"kind", lane.kind == core::ControllerKind::PitchBend        ? "pitch_bend"
                                              : lane.kind == core::ControllerKind::ChannelPressure ? "channel_pressure"
                                                                                                    : "cc"},
                                     {"number", lane.number}, {"points", std::move(pts)}});
                }
                return lanes;
            }()},
            {"audio_path", clip.audio_path},
            {"source_offset_beats", clip.source_offset_beats},
            {"playback_rate", clip.playback_rate},
            {"preserve_pitch", clip.preserve_pitch},
        });
        if (clip.kind == core::ClipKind::Audio) {
            add_clip_tempo(clips_arr.back(), clip, track_id, stretcher);
        }
    }

    json sends_arr = json::array();
    for (std::size_t idx = 0; idx < tm->sends.size(); ++idx) {
        const auto& sm = tm->sends[idx];
        if (sm.aux_track_id != 0U) {
            sends_arr.push_back({
                {"send_index", idx},
                {"aux_track_id", sm.aux_track_id},
                {"enabled", sm.enabled},
                {"gain_db", sm.gain_db},
                {"pre_fader", sm.pre_fader},
            });
        }
    }

    json plugins_arr = json::array();
    if (const auto& inst_opt = tm->instrument;
        inst_opt.has_value() && !inst_opt->plugin_id.empty()) {
        plugins_arr.push_back({
            {"slot_role", "instrument"},
            {"slot_index", -1},
            {"instance_id", inst_opt->instance_id},
            {"plugin_id", inst_opt->plugin_id},
        });
    }
    for (std::size_t idx = 0; idx < tm->inserts.size(); ++idx) {
        if (const auto& ins_opt = tm->inserts[idx];
            ins_opt.has_value() && !ins_opt->plugin_id.empty()) {
            plugins_arr.push_back({
                {"slot_role", "insert_fx"},
                {"slot_index", idx},
                {"instance_id", ins_opt->instance_id},
                {"plugin_id", ins_opt->plugin_id},
                {"bypassed", ins_opt->bypassed},
                {"compare", std::string(1, ins_opt->compare_slot)},
            });
        }
    }

    json auto_arr = json::array();
    for (const auto& lane : tm->automation_lanes) {
        json pts_arr = json::array();
        for (const auto& pt : lane.points) {
            pts_arr.push_back({
                {"point_id", pt.point_id},
                {"beat", pt.beat},
                {"value", pt.value},
            });
        }
        const char* target_str = "gain_db";
        if (lane.target_kind == core::AutomationTargetKind::StripPan) {
            target_str = "pan";
        } else if (lane.target_kind == core::AutomationTargetKind::DeviceParam) {
            target_str = "device_param";
        } else if (lane.target_kind == core::AutomationTargetKind::SendGain) {
            target_str = "send_gain";
        }
        auto_arr.push_back({
            {"lane_id", lane.lane_id},
            {"target", target_str},
            {"slot_index", lane.slot_index},
            {"param_id", lane.param_id},
            {"enabled", lane.enabled},
            {"points", std::move(pts_arr)},
        });
    }

    return json{
        {"track_id", tm->track_id},
        {"name", tm->name},
        {"kind", track_category_label(tm->kind)},
        {"color_rgba", tm->color_rgba},
        {"strip", {
            {"gain_db", tm->strip.gain_db},
            {"pan", tm->strip.pan},
            {"mute", tm->strip.mute},
            {"solo", tm->strip.solo},
        }},
        {"sends", std::move(sends_arr)},
        {"plugins", std::move(plugins_arr)},
        {"clips", std::move(clips_arr)},
        {"automation_lanes", std::move(auto_arr)},
    };
}

json build_resource_plugins_catalog() {
    auto all_descs = plugins::PluginScanner::global().listed_descriptors();
    for (const char* alias : {"builtin.basic_synth", "builtin.delay", "builtin.reverb"}) {
        if (std::ranges::none_of(all_descs, [alias](const auto& d) { return d.id == alias; })) {
            if (auto d = plugins::PluginScanner::global().find_descriptor(alias)) {
                all_descs.push_back(std::move(*d)); // older projects use these ids
            }
        }
    }
    json plugins_arr = json::array();

    for (const auto& d : all_descs) {
        if (d.status != plugins::ScanStatus::Ok) {
            continue;
        }
        auto proto = plugins::PluginScanner::global().create_device(d.id, false);
        json params_arr  = json::array();
        json presets_arr = json::array();

        if (proto != nullptr) {
            const std::uint32_t pcount = proto->param_count();
            for (std::uint32_t i = 0; i < pcount; ++i) {
                const audio::ParamInfo info = proto->param_info(i);
                std::array<char, 64> formatted{};
                proto->format_param(info.id, info.default_normalized,
                                    formatted.data(), formatted.size());
                params_arr.push_back({
                    {"id", info.id},
                    {"name", info.name},
                    {"slug", core::param_slug(info.name)},
                    {"group", info.group != nullptr ? info.group : "General"},
                    {"unit", info.unit},
                    {"default_normalized", info.default_normalized},
                    {"default_display", formatted.data()},
                });
                if (info.sample_slot >= 0) {
                    params_arr.back()["pad"] = info.sample_slot;
                }
                if (d.format == plugins::PluginFormat::Builtin) {
                    if (json choices = parameter_choices(*proto, info.id); !choices.empty()) {
                        params_arr.back()["choices"] = std::move(choices);
                    }
                }
            }
            const std::uint32_t prcount = proto->preset_count();
            for (std::uint32_t i = 0; i < prcount; ++i) {
                presets_arr.push_back({
                    {"index", i},
                    {"name", proto->preset_name(i)},
                });
            }
        }

        plugins_arr.push_back({
            {"supports_sidechain", proto != nullptr && proto->supports_sidechain()},
            {"plugin_id", d.id},
            {"name", d.name},
            {"vendor", d.vendor},
            {"version", d.version},
            {"format", plugins::plugin_format_label(d.format)},
            {"is_first_party", d.format == plugins::PluginFormat::Builtin ||
                               d.id.starts_with("baccan.")},
            {"is_instrument", d.is_instrument},
            {"is_effect", d.is_effect},
            {"legacy_alias", d.id.starts_with("builtin.") &&
                                 (d.id == "builtin.basic_synth" || d.id == "builtin.delay" || d.id == "builtin.reverb")},
            {"parameter_count", params_arr.size()},
            {"parameters", std::move(params_arr)},
            {"preset_count", presets_arr.size()},
            {"presets", std::move(presets_arr)},
        });
    }

    return json{
        {"plugin_count", plugins_arr.size()},
        {"plugins", std::move(plugins_arr)},
    };
}

std::optional<json> build_resource_plugin_parameters(
    const core::ProjectModel& project,
    const audio::AudioGraph&  graph,
    std::uint32_t             instance_id) {
    auto slot_opt = find_device_by_instance_id(project, graph, instance_id);
    if (!slot_opt.has_value()) {
        // Fallback: if instance_id matches a track_id with an instrument, return its instrument
        if (const audio::ChannelStrip* s = graph.find_strip(instance_id);
            s != nullptr && s->instrument() != nullptr) {
            slot_opt = DeviceSlotRef{
                instance_id,
                -1,
                instance_id,
                s->instrument()->id(),
                s->instrument(),
                nullptr,
                {},
            };
        }
    }
    if (!slot_opt.has_value()) {
        return std::nullopt;
    }
    const audio::AudioDevice* dev_ptr = ensure_slot_device(*slot_opt);
    if (dev_ptr == nullptr) {
        return std::nullopt;
    }

    const audio::AudioDevice& dev = *dev_ptr;
    json params_arr = json::array();
    const std::uint32_t count = dev.param_count();
    for (std::uint32_t i = 0; i < count; ++i) {
        const audio::ParamInfo info = dev.param_info(i);
        const float norm = dev.get_param_normalized(info.id);
        std::array<char, 64> formatted{};
        dev.format_param(info.id, norm, formatted.data(), formatted.size());
        params_arr.push_back({
            {"id", info.id},
            {"name", info.name},
            {"slug", core::param_slug(info.name)},
            {"group", info.group != nullptr ? info.group : "General"},
            {"unit", info.unit},
            {"normalized_value", norm},
            {"default_normalized", info.default_normalized},
            {"display", std::string(info.name) + ": " + formatted.data()},
        });
        if (info.sample_slot >= 0) {
            params_arr.back()["pad"] = info.sample_slot;
        }
        if (info.midi_controller) { // what a keyboard plays; its value is not a setting
            params_arr.back()["midi_controller"] = true;
        }
        const std::string_view device_id = dev.id();
        if (device_id.starts_with("baccan.") || device_id.starts_with("builtin.")) {
            if (json choices = parameter_choices(dev, info.id); !choices.empty()) {
                params_arr.back()["choices"] = std::move(choices);
            }
        }
    }

    json presets_arr = json::array();
    const std::uint32_t prcount = dev.preset_count();
    for (std::uint32_t i = 0; i < prcount; ++i) {
        presets_arr.push_back({
            {"index", i},
            {"name", dev.preset_name(i)},
        });
    }

    // M24: sidechain key of this insert (0 = none)
    std::uint32_t sidechain_key = 0;
    if (slot_opt->slot_index >= 0 &&
        slot_opt->slot_index < static_cast<int>(core::TrackModel::kMaxInserts)) {
        const auto idx = static_cast<std::size_t>(slot_opt->slot_index);
        const auto& model_slot = slot_opt->track_id == 0
                                     ? project.master.inserts[idx]
                                     : (project.find_track(slot_opt->track_id) != nullptr
                                            ? project.find_track(slot_opt->track_id)->inserts[idx]
                                            : std::optional<core::DeviceInstanceModel>{});
        if (model_slot.has_value()) {
            sidechain_key = model_slot->sidechain_track_id;
        }
    }

    return json{
        {"instance_id", instance_id},
        {"supports_sidechain", dev.supports_sidechain()},
        {"sidechain_track_id", sidechain_key},
        {"track_id", slot_opt->track_id},
        {"slot_index", slot_opt->slot_index},
        {"plugin_id", dev.id()},
        {"name", dev.name()},
        {"parameters", std::move(params_arr)},
        {"presets", std::move(presets_arr)},
    };
}

json build_resource_mixer_routing(
    const core::ProjectModel& project,
    const audio::AudioGraph&  graph) {
    auto strip_meter_json = [](const audio::ChannelStrip* strip) -> json {
        if (strip == nullptr) {
            return {
                {"peak_l_dbfs", -120.0F},
                {"peak_r_dbfs", -120.0F},
                {"rms_l_dbfs", -120.0F},
                {"rms_r_dbfs", -120.0F},
            };
        }
        const auto m = strip->meter_snapshot();
        return {
            {"peak_l_dbfs", linear_to_dbfs(m.peak_l)},
            {"peak_r_dbfs", linear_to_dbfs(m.peak_r)},
            {"rms_l_dbfs", linear_to_dbfs(m.rms_l)},
            {"rms_r_dbfs", linear_to_dbfs(m.rms_r)},
        };
    };

    json sources_arr = json::array();
    json aux_arr     = json::array();
    json sends_arr   = json::array();

    for (const auto& tm : project.tracks) {
        const audio::ChannelStrip* strip = graph.find_strip(tm.track_id);
        json item = {
            {"track_id", tm.track_id},
            {"name", tm.name},
            {"kind", track_category_label(tm.kind)},
            {"gain_db", tm.strip.gain_db},
            {"pan", tm.strip.pan},
            {"mute", tm.strip.mute},
            {"solo", tm.strip.solo},
            {"meters", strip_meter_json(strip)},
        };
        if (tm.kind == core::TrackCategory::Aux) {
            aux_arr.push_back(std::move(item));
        } else {
            item["output_track_id"] = tm.output_track_id; // M24: 0 = Master, else a Group track
            sources_arr.push_back(std::move(item));
            for (std::size_t idx = 0; idx < tm.sends.size(); ++idx) {
                const auto& sm = tm.sends[idx];
                if (sm.aux_track_id != 0U) {
                    sends_arr.push_back({
                        {"source_track_id", tm.track_id},
                        {"aux_track_id", sm.aux_track_id},
                        {"send_index", idx},
                        {"enabled", sm.enabled},
                        {"gain_db", sm.gain_db},
                        {"pre_fader", sm.pre_fader},
                    });
                }
            }
        }
    }

    const audio::ChannelStrip* master_strip = graph.master_strip();
    json master_json = {
        {"track_id", 0U},
        {"name", "Master"},
        {"gain_db", project.master.strip.gain_db},
        {"pan", project.master.strip.pan},
        {"mute", project.master.strip.mute},
        {"meters", strip_meter_json(master_strip)},
    };

    return json{
        {"sources", std::move(sources_arr)},
        {"sends", std::move(sends_arr)},
        {"aux_tracks", std::move(aux_arr)},
        {"master", std::move(master_json)},
    };
}

json build_resource_mixer_analysis(const core::ProjectModel& project,
                                   const audio::AudioGraph& graph) {
    auto analysis_entry = [](std::uint32_t track_id, const std::string& name,
                             const char* kind_str, float gain_db,
                             const audio::ChannelStrip* strip) -> json {
        const audio::StripAnalysisSnapshot a =
            (strip != nullptr) ? strip->analysis_snapshot() : audio::StripAnalysisSnapshot{};
        return json{
            {"track_id", track_id},
            {"name", name},
            {"kind", kind_str},
            {"gain_db", gain_db},
            {"lufs_momentary", a.lufs_momentary},
            {"true_peak_db", a.true_peak_db},
            {"band_low_db", a.band_low_db},
            {"band_mid_db", a.band_mid_db},
            {"band_high_db", a.band_high_db},
        };
    };

    json tracks_arr = json::array();
    for (const auto& t : project.tracks) {
        tracks_arr.push_back(analysis_entry(t.track_id, t.name, track_category_label(t.kind),
                                            t.strip.gain_db, graph.find_strip(t.track_id)));
    }

    return json{
        {"tracks", std::move(tracks_arr)},
        {"master", analysis_entry(0U, "Master", "master", project.master.strip.gain_db,
                                  graph.master_strip())},
    };
}

/// Why `patch` names a setting that does not exist; empty when every key does. Panel states are
/// keyed by window ids, so they are not checked.
std::string unknown_setting(const json& current, const json& patch, const std::string& at) {
    if (!current.is_object() || current.empty() || !patch.is_object() || at == "panels") {
        return {};
    }
    for (const auto& [key, value] : patch.items()) {
        const std::string path = at.empty() ? key : at + "." + key;
        const auto it = current.find(key);
        if (it == current.end()) {
            std::string keys;
            for (const auto& [name, ignored] : current.items()) {
                keys += (keys.empty() ? "" : ", ") + name;
            }
            return "unknown setting \"" + path + "\". Keys " + (at.empty() ? std::string("at the top") : "of " + at) +
                   ": " + keys;
        }
        if (std::string why = unknown_setting(*it, value, path); !why.empty()) {
            return why;
        }
    }
    return {};
}

/// Why a value of `patch` is of the wrong kind for its setting; empty when every one fits. A null
/// puts a setting back to its default.
std::string mistyped_setting(const json& current, const json& patch, const std::string& at) {
    if (patch.is_null() || at == "panels") {
        return {};
    }
    const auto wrong = [&at](const char* wanted) { return "setting \"" + at + "\" takes " + wanted; };
    if (current.is_object()) {
        if (!patch.is_object()) {
            return wrong("an object");
        }
        for (const auto& [key, value] : patch.items()) {
            const auto it = current.find(key);
            if (it != current.end()) {
                if (std::string why = mistyped_setting(*it, value, at.empty() ? key : at + "." + key); !why.empty()) {
                    return why;
                }
            }
        }
        return {};
    }
    if (current.is_boolean()) {
        return patch.is_boolean() ? std::string() : wrong("true or false");
    }
    if (current.is_number_float()) {
        return patch.is_number() ? std::string() : wrong("a number");
    }
    if (current.is_number()) { // every whole setting is a count or a size
        return patch.is_number_integer() && patch.get<double>() >= 0.0 && patch.get<double>() <= 4294967295.0
                   ? std::string()
                   : wrong("a whole number, 0 or more");
    }
    if (current.is_string()) {
        return patch.is_string() ? std::string() : wrong("a text");
    }
    if (current.is_array()) {
        return patch.is_array() && std::ranges::all_of(patch, [](const json& v) { return v.is_string(); })
                   ? std::string()
                   : wrong("a list of texts");
    }
    return {};
}

/// Compares what `patch` asks with the settings it leads to: a number the application limits is listed
/// in `clamped`, any other value it does not keep is the reason returned.
std::string unkept_setting(const json& result, const json& patch, const std::string& at, json& clamped) {
    if (patch.is_null() || at == "panels") {
        return {};
    }
    if (patch.is_object() && result.is_object()) {
        for (const auto& [key, value] : patch.items()) {
            const auto it = result.find(key);
            if (it != result.end()) {
                if (std::string why = unkept_setting(*it, value, at.empty() ? key : at + "." + key, clamped);
                    !why.empty()) {
                    return why;
                }
            }
        }
        return {};
    }
    if (patch.is_number() && result.is_number()) {
        if (std::fabs(patch.get<double>() - result.get<double>()) > 1e-5) {
            if (at == "mcp.http_port") {
                return "setting \"mcp.http_port\" takes a port from 1024 to 65535";
            }
            clamped.push_back({{"argument", at}, {"requested", patch}, {"applied", result}});
        }
        return {};
    }
    return patch == result ? std::string()
                           : "setting \"" + at + "\" does not take " + patch.dump() + " (it would stay " + result.dump() +
                                 ")";
}

/// Tool definition helper for the M22 editing tools.
json edit_tool(const char* name, const char* description, json properties, json required) {
    return json{
        {"name", name},
        {"description", description},
        {"inputSchema", {{"type", "object"},
                         {"required", std::move(required)},
                         {"properties", properties.is_object() ? std::move(properties) : json::object()}}},
    };
}

/// M22: clip and track editing tools (each is one undoable CommandBus step).
void append_edit_tools(json& tools) {
    const json integer{{"type", "integer"}};
    const json number{{"type", "number"}};
    const json clip_ref{{"type", "object"}, {"properties", {{"track_id", integer}, {"clip_id", integer}}}};
    tools.push_back(edit_tool("clip_split",
        "Splits a clip at an absolute timeline beat; returns the id of the new right-hand clip. at_beat "
        "counts from the start of the timeline, not of the clip, and must lie inside the clip, not at "
        "its ends. MIDI notes crossing the cut continue in the right clip; audio keeps source continuity.",
        {{"track_id", integer}, {"clip_id", integer}, {"at_beat", number}},
        json::array({"track_id", "clip_id", "at_beat"})));
    tools.push_back(edit_tool("clip_merge",
        "Merges clips of one track into the leftmost one (it keeps its id; returns it). MIDI clips "
        "always merge; audio clips only when they are seamless continuations (same source, touching - "
        "e.g. after clip_split). One undo step.",
        {{"track_id", integer}, {"clip_ids", {{"type", "array"}, {"items", integer}}}},
        json::array({"track_id", "clip_ids"})));
    tools.push_back(edit_tool("track_merge_clips",
        "\"Merge all\": MIDI track -> one clip; audio track -> every seamless run joined. Returns "
        "how many clips were merged away (0 = nothing to do). One undo step.",
        {{"track_id", integer}}, json::array({"track_id"})));
    tools.push_back(edit_tool("clip_set_tempo",
        "Audio clips and the project tempo, for one clip (track_id, clip_id) or several (clips), as one undo step. "
        "follow_tempo: true = the clip keeps its musical position and length in beats when the tempo changes; false = "
        "it plays at the file's own speed. preserve_pitch: true = time-stretch, false = the pitch follows the speed. "
        "source_bpm: the tempo the audio was made at, for files that carry none (a constant tempo; it does not switch "
        "following on by itself). Following a clip whose tempo is unknown assumes it sounds right at the current tempo. "
        "The clip keeps playing the same part of its file, so its length in beats can change. While a stretch is being "
        "made (tempo_stretch in baccan://tracks/{track_id}) the clip already plays in time, with the pitch off.",
        {{"track_id", integer}, {"clip_id", integer}, {"clips", {{"type", "array"}, {"items", clip_ref}}},
         {"follow_tempo", {{"type", "boolean"}}}, {"preserve_pitch", {{"type", "boolean"}}}, {"source_bpm", number}},
        json::array()));
    tools.push_back(edit_tool("clip_save_sample",
        "Saves what an audio clip plays on its own (trim, rate, gain, fades; no track effects) as a "
        "WAV in the user's sample save folder and returns its path. Never overwrites. Does not "
        "change the project. MIDI clips: bounce the track first.",
        {{"track_id", integer}, {"clip_id", integer}, {"name", {{"type", "string"}}}},
        json::array({"track_id", "clip_id"})));
    tools.push_back(edit_tool("clip_duplicate",
        "Duplicates clips on their own tracks, right after the selection (or shifted by offset_beats).",
        {{"clips", {{"type", "array"}, {"items", clip_ref}}}, {"offset_beats", number}},
        json::array({"clips"})));
    tools.push_back(edit_tool("clip_paste",
        "Copies clips to a position: they keep their relative spacing, the earliest one at at_beat; "
        "target_track_id (optional) puts them all on one track (MIDI -> instrument, audio -> audio).",
        {{"clips", {{"type", "array"}, {"items", clip_ref}}}, {"at_beat", number}, {"target_track_id", integer}},
        json::array({"clips", "at_beat"})));
    tools.push_back(edit_tool("clip_set_muted",
        "Mutes (deactivates) or unmutes clips: a muted clip stays on the timeline but is neither played nor "
        "rendered. One undo step. Returns how many changed.",
        {{"clips", {{"type", "array"}, {"items", clip_ref}}}, {"muted", {{"type", "boolean"}}}},
        json::array({"clips", "muted"})));
    tools.push_back(edit_tool("clip_rename", "Renames a clip.",
        {{"track_id", integer}, {"clip_id", integer}, {"name", {{"type", "string"}}}},
        json::array({"track_id", "clip_id", "name"})));
    tools.push_back(edit_tool("clip_trim_start",
        "Moves the left edge of a clip, keeping the right edge (audio keeps its alignment; MIDI notes "
        "shift and are cut at the new start).",
        {{"track_id", integer}, {"clip_id", integer}, {"new_start_beat", number}},
        json::array({"track_id", "clip_id", "new_start_beat"})));
    tools.push_back(edit_tool("clip_set_audio_params",
        "Audio clip gain (dB, -60..+24) and linear fade-in / fade-out lengths in beats.",
        {{"track_id", integer}, {"clip_id", integer}, {"gain_db", number}, {"fade_in_beats", number}, {"fade_out_beats", number}},
        json::array({"track_id", "clip_id"})));
    tools.push_back(edit_tool("midi_quantize",
        "Quantizes MIDI note starts towards a grid (note_ids omitted = all notes); strength 0..1.",
        {{"track_id", integer}, {"clip_id", integer}, {"grid_beats", number}, {"strength", number},
         {"note_ids", {{"type", "array"}, {"items", integer}}}},
        json::array({"track_id", "clip_id", "grid_beats"})));
    tools.push_back(edit_tool("midi_set_controller",
        "Draws a controller curve in a MIDI clip: kind cc (with `number`, e.g. 1 = mod wheel, 11 = "
        "expression, 64 = sustain), pitch_bend or channel_pressure (aftertouch); `points` are {beat (relative to the clip), value} with "
        "value 0..1 (CC 0..127; pitch bend 0.5 = centre; pressure 0..127). Replaces the whole lane; an empty list removes "
        "it. The instrument receives the events during playback (the built-in synth uses mod wheel, "
        "channel pressure (vibrato), sustain and pitch bend; CLAP / VST3 plugins receive them as MIDI). One undo step.",
        {{"track_id", integer}, {"clip_id", integer}, {"kind", {{"type", "string"}, {"enum", json::array({"cc", "pitch_bend", "channel_pressure"})}}},
         {"number", integer}, {"points", {{"type", "array"}}}},
        json::array({"track_id", "clip_id", "kind", "points"})));
    tools.push_back(edit_tool("midi_set_glide",
        "Glide notes (no pitch-bend events or automation): the pitch of each listed note slides in a "
        "straight line, in semitones, from pitch+bend_start at its start to pitch+bend_end at its end "
        "(range +-48; both 0 = plain note). Omit a field to keep it. Played by the built-in synth and "
        "by CLAP instruments that support note-expression tuning. One undo step.",
        {{"track_id", integer}, {"clip_id", integer}, {"note_ids", {{"type", "array"}, {"items", integer}}},
         {"bend_start", number}, {"bend_end", number}},
        json::array({"track_id", "clip_id", "note_ids"})));
    tools.push_back(edit_tool("track_set_output",
        "Routes a Source or Group track's output to a Group track (output_track_id 0 = Master). "
        "Loops and non-Group targets are rejected. Aux tracks always feed the Master. One undo step.",
        {{"track_id", integer}, {"output_track_id", integer}}, json::array({"track_id"})));
    tools.push_back(edit_tool("automation_record_mode",
        "Sets automation recording (M25): off | write | touch. While the project plays, every fader, pan, "
        "send-level and plugin-parameter change (from the UI, MIDI or tools such as mixer_set_strip / "
        "plugin_set_param) is recorded into that parameter's lane; the take is one undo step when the "
        "pass ends (Stop, mode off, or - in touch mode - 0.4 s after the last change).",
        {{"mode", {{"type", "string"}, {"enum", json::array({"off", "write", "touch"})}}}}, json::array({"mode"})));
    {
        const json target_props{
            {"track_id", integer}, {"target", {{"type", "string"}, {"enum", json::array({"gain_db", "pan", "send_gain", "device_param"})}}},
            {"slot_role", {{"type", "string"}, {"enum", json::array({"instrument", "insert_fx"})}}},
            {"slot_index", integer}, {"param_id", integer}, {"param_name", {{"type", "string"}}}, {"send_index", integer}};
        json set_props = target_props;
        set_props["cc"] = integer;
        set_props["channel"] = {{"type", "integer"}, {"description", "0..15, omit or -1 = any channel"}};
        tools.push_back(edit_tool("midi_learn_set",
            "Binds a hardware controller (MIDI CC number, optional channel) to a parameter: the fader (gain_db), "
            "pan, a send level (send_gain + send_index) or a plugin parameter (device_param with slot_role / "
            "slot_index and param_id or param_name) of a track (track_id 0 = Master). A bound controller moves "
            "the parameter (CC 0..127 -> 0..1) and is not sent to the instrument. One mapping per parameter. "
            "One undo step; mappings are saved in the project.",
            set_props, json::array({"track_id", "target", "cc"})));
        tools.push_back(edit_tool("midi_learn_start",
            "Puts a parameter in learn state (same target arguments as midi_learn_set): the next control "
            "change from the hardware is bound to it. midi_learn_cancel leaves the state.",
            target_props, json::array({"track_id", "target"})));
    }
    tools.push_back(edit_tool("midi_learn_cancel", "Leaves MIDI learn without binding anything.", {}, json::array()));
    tools.push_back(edit_tool("midi_learn_remove",
        "Forgets a mapping by `mapping_id` (see baccan://midi/mappings); omit it to clear all mappings.",
        {{"mapping_id", integer}}, json::array()));
    tools.push_back(edit_tool("midi_inject_cc",
        "Behaves as if the hardware sent this control change (channel 0..15, cc, value 0..127): moves a bound "
        "parameter, or binds the controller when a parameter is in learn state. For tests and scripts.",
        {{"cc", integer}, {"value", integer}, {"channel", integer}}, json::array({"cc", "value"})));
    tools.push_back(edit_tool("midi_import",
        "Imports a Standard MIDI File (.mid, format 0 or 1): one Instrument track with a MIDI clip per "
        "track (format 0: per channel). replace_tempo (default true) also takes the file's tempo changes "
        "and time signatures. One undo step. Returns the new track ids.",
        {{"path", {{"type", "string"}}}, {"replace_tempo", {{"type", "boolean"}}}}, json::array({"path"})));
    tools.push_back(edit_tool("midi_export",
        "Writes the project's MIDI clips (one track per Instrument track, tempo map and time signatures "
        "in the first track) to a Standard MIDI File (format 1, 960 ticks per quarter note).",
        {{"path", {{"type", "string"}}}}, json::array({"path"})));
    tools.push_back(edit_tool("tempo_set_point",
        "Sets the tempo at a beat of the tempo map (beat 0 = the project's base tempo); ramp = true "
        "moves the tempo linearly to the next point. A point at an existing beat is replaced. One "
        "undo step. Read the map from baccan://project/summary (tempo_points).",
        {{"beat", number}, {"bpm", number}, {"ramp", {{"type", "boolean"}}}}, json::array({"beat", "bpm"})));
    tools.push_back(edit_tool("tempo_delete_point", "Deletes the tempo point at `beat`.",
        {{"beat", number}}, json::array({"beat"})));
    tools.push_back(edit_tool("tempo_move_point", "Moves a tempo point to another beat.",
        {{"from_beat", number}, {"to_beat", number}}, json::array({"from_beat", "to_beat"})));
    tools.push_back(edit_tool("signature_set",
        "Sets the time signature from the bar that contains `beat` (snapped to the bar start; beat 0 = "
        "the initial signature). Numerator 1..32, denominator 1, 2, 4, 8, 16 or 32. A bar is "
        "numerator * 4 / denominator quarter-note beats long.",
        {{"beat", number}, {"numerator", integer}, {"denominator", integer}},
        json::array({"beat", "numerator", "denominator"})));
    tools.push_back(edit_tool("signature_delete", "Deletes the time-signature change at `beat`.",
        {{"beat", number}}, json::array({"beat"})));
    tools.push_back(edit_tool("loudness_reset",
        "Restarts the Master loudness measurement (integrated LUFS, range, peaks); read it with the "
        "baccan://master/loudness resource while the project plays.",
        {}, json::array()));
    tools.push_back(edit_tool("track_freeze",
        "Freezes a Source track: renders it after its instrument and inserts (before the fader), plays "
        "the rendered audio instead and bypasses the instrument and inserts to save CPU. The track's "
        "clips and devices are locked until track_unfreeze. One undo step. tail_beats (default 4) is "
        "added after the last clip for reverb / release tails.",
        {{"track_id", integer}, {"tail_beats", number}}, json::array({"track_id"})));
    tools.push_back(edit_tool("track_unfreeze", "Unfreezes a frozen track (restores editing and the live chain).",
        {{"track_id", integer}}, json::array({"track_id"})));
    tools.push_back(edit_tool("track_bounce",
        "Render in place: renders a Source track (after inserts, before fader) into an audio clip on a "
        "new Audio track right below it (same fader, pan, output, sends and their automation, no effects) "
        "and mutes the original. With clip_ids only those clips are rendered and muted, the rest of the "
        "track keeps playing. Returns new_track_id. One undo step.",
        {{"track_id", integer}, {"tail_beats", number}, {"clip_ids", {{"type", "array"}, {"items", integer}}}},
        json::array({"track_id"})));
    tools.push_back(edit_tool("export_stems",
        "Writes one audio file per Source / Group / Aux track (post-fader, aligned to the timeline, mute "
        "and solo ignored) plus the Master mix into a folder. format: wav16 | wav24 | float32 | flac | "
        "ogg | opus | mp3 | aac (default wav24). Returns the files.",
        {{"directory", {{"type", "string"}}}, {"format", {{"type", "string"}}},
         {"sample_rate", integer}, {"include_master", {{"type", "boolean"}}},
         {"include_groups", {{"type", "boolean"}}}, {"include_aux", {{"type", "boolean"}}}},
        json::array()));
    tools.push_back(edit_tool("track_group",
        "Creates a Group (bus) track where the first track is and routes all the given Source / "
        "Group tracks into it; returns the new group's id. One undo step.",
        {{"track_ids", {{"type", "array"}, {"items", integer}}}, {"name", {{"type", "string"}}}},
        json::array({"track_ids"})));
    tools.push_back(edit_tool("track_move",
        "Reorders the track list: moves a track to a zero-based index within its group (source tracks "
        "stay before aux tracks). It does not pan. The reply holds the index the track ended at; an "
        "index past the last place is limited to it and listed in `clamped`.",
        {{"track_id", integer}, {"to_index", integer}}, json::array({"track_id", "to_index"})));
    const json slot_props{{"track_id", integer}, {"slot_index", integer}, {"instance_id", integer}};
    const auto with_slot = [&slot_props](json more) {
        json all = slot_props;
        for (auto& [k, v] : more.items()) {
            all[k] = v;
        }
        return all;
    };
    tools.push_back(edit_tool("plugin_set_bypass",
        "Bypasses an effect insert (bypassed: true): its input passes through untouched, it uses no CPU and adds "
        "no latency, and its settings stay. false turns it back on. One undo step, saved with the project. "
        "Instruments cannot be bypassed (mute the track instead); a frozen track keeps its effects as they are.",
        with_slot({{"bypassed", {{"type", "boolean"}, {"description", "true: bypass; false: turn back on"}}}}),
        json::array({"bypassed"})));
    tools.push_back(edit_tool("plugin_compare",
        "A/B compare of a plugin's settings, as the editor's A / B buttons: action switch makes the other setting "
        "the current one (the first switch makes B a copy of A, so nothing changes until it is edited), copy "
        "writes the current setting over the other one, status only reports. Switch and copy are one undo step "
        "each and are saved with the project. The reply says which setting is current.",
        with_slot({{"action", {{"type", "string"}, {"enum", json::array({"switch", "copy", "status"})},
                               {"description", "switch, copy or status"}}}}),
        json::array({"action"})));
    tools.push_back(edit_tool("plugin_randomize",
        "Moves every parameter of a plugin a random amount from where it is, as the editor's Randomise button: "
        "at most `amount` of each range (0.05..1; default: the randomize_amount setting). On / off switches, "
        "triggers, pad sample settings and MIDI-controller stand-ins are left alone. The same seed gives the same "
        "result; the reply names the seed used. One undo step.",
        with_slot({{"amount", {{"type", "number"}, {"description", "0.05..1: how far each parameter may move"}}},
                   {"seed", {{"type", "integer"}, {"description", "Repeatable randomness (default: from the clock)"}}}}),
        json::array()));
    tools.push_back(edit_tool("plugin_list_presets",
        "Lists the factory presets and the user presets of the plugin in a slot (track_id + slot_index "
        "or instance_id), with the one the plugin holds now (`current`, null when edited) and the ones starred as "
        "favourites (`favorite`; the favorite_presets setting, \"<plugin id>/<preset name>\").",
        {{"track_id", integer}, {"slot_index", integer}, {"instance_id", integer}}, json::array()));
    tools.push_back(edit_tool("plugin_save_preset",
        "Saves the current settings of a plugin (parameters, plus the plugin state for third-party "
        "plugins) as a user preset named `name`; saving over an existing name replaces it. `info` describes it "
        "for the preset library (preset_library, preset_apply). Refused while the plugin is still loading. The "
        "reply's preset_id names it in the preset_* tools.",
        {{"track_id", integer}, {"slot_index", integer}, {"instance_id", integer}, {"name", {{"type", "string"}}},
         {"info", {{"type", "object"},
                   {"description", "What helps composing: description, category, tags (list), instrument, "
                                   "articulation, family, library, range_low / range_high (MIDI notes), keyswitches "
                                   "([{note, name}]), controllers ([{cc, name}])"}}}},
        json::array({"name"})));
    tools.push_back(edit_tool("plugin_delete_preset", "Deletes a user preset of the plugin in a slot.",
        {{"track_id", integer}, {"slot_index", integer}, {"instance_id", integer}, {"name", {{"type", "string"}}}},
        json::array({"name"})));
    tools.push_back(edit_tool("plugin_open_editor",
        "Shows (open: true, default) or hides the editor window of a plugin, selected by track_id + slot_index or "
        "instance_id: the window Baccan draws for first-party devices (Spectrum, Scope, Vectorscope, Meter, "
        "Equalizer, Voice, Bus Compressor) or the plugin's own window (CLAP, VST3, Windows plugins through yabridge), as the "
        "Inspector's editor button does. `window` in the reply says which. Only changes what is on screen; "
        "needs the application window. A client cannot see or click inside a plugin's own window.",
        {{"track_id", integer}, {"slot_index", integer}, {"instance_id", integer},
         {"open", {{"type", "boolean"}}}},
        json::array()));
    tools.push_back(edit_tool("track_duplicate",
        "Duplicates a source track with its instrument, effects (state included), clips, automation and sends.",
        {{"track_id", integer}}, json::array({"track_id"})));
    tools.push_back(edit_tool("track_set_color",
        "Sets a track colour. Give color_hex (\"#RRGGBB\", e.g. \"#FF0000\" for red), or color_rgba as the "
        "number 0xRRGGBBAA (alpha 255 = opaque).",
        {{"track_id", integer},
         {"color_hex", {{"type", "string"}, {"description", "\"#RRGGBB\" or \"#RRGGBBAA\""}}},
         {"color_rgba", {{"type", "integer"}, {"description", "0xRRGGBBAA as a number"}}}},
        json::array({"track_id"})));
}

json build_tools_list() {
    json result{
        {"tools", json::array({
            {
                {"name", "transport_set_state"},
                {"description", "Controls playback transport state, BPM, and playhead position."},
                {"inputSchema", {
                    {"type", "object"},
                    {"properties", {
                        {"playing", {{"type", "boolean"}}},
                        {"bpm", {{"type", "number"}}},
                        {"position_beats", {{"type", "number"}}},
                        {"metronome", {{"type", "boolean"}}},
                    }},
                }},
            },
            {
                {"name", "transport_audition"},
                {"description", "Plays a note on a track's instrument live, as clicking a key does: on true starts it, on false releases it. Changes nothing in the project; heard only while the application has an audio device."},
                {"inputSchema", {
                    {"type", "object"},
                    {"required", json::array({"track_id", "note", "on"})},
                    {"properties", {
                        {"track_id", {{"type", "integer"}}},
                        {"note", {{"type", "integer"}, {"minimum", 0}, {"maximum", 127}}},
                        {"on", {{"type", "boolean"}}},
                        {"velocity", {{"type", "integer"}, {"minimum", 1}, {"maximum", 127}}},
                    }},
                }},
            },
            {
                {"name", "automation_clear_all"},
                {"description", "Deletes every automation lane of a track (track_id 0 or omitted: of the whole project), one undo step."},
                {"inputSchema", {
                    {"type", "object"},
                    {"properties", {{"track_id", {{"type", "integer"}}}}},
                }},
            },
            {
                {"name", "track_create"},
                {"description", "Creates a new Source (instrument/audio), Aux Return or Group (bus) track."},
                {"inputSchema", {
                    {"type", "object"},
                    {"required", json::array({"name", "kind"})},
                    {"properties", {
                        {"name", {{"type", "string"}}},
                        {"kind", {{"type", "string"}, {"enum", json::array({"instrument", "audio", "aux", "group"})}}},
                        {"color", {{"type", "integer"}}},
                    }},
                }},
            },
            {
                {"name", "clip_create_midi"},
                {"description", "Creates a MIDI clip on an Instrument track with a list of MIDI notes."},
                {"inputSchema", {
                    {"type", "object"},
                    {"required", json::array({"track_id", "start_beat", "length_beats", "notes_array"})},
                    {"properties", {
                        {"track_id", {{"type", "integer"}}},
                        {"name", {{"type", "string"}}},
                        {"start_beat", {{"type", "number"}}},
                        {"length_beats", {{"type", "number"}}},
                        {"notes_array", {{"type", "array"},
                            {"description", "Objects {pitch (0..127, 60 = C4), start_beat (from the clip start), "
                                            "length_beats, velocity (1..127, default 100), optional bend_start / "
                                            "bend_end (glide, semitones)}. One wrong note refuses the whole clip."},
                            {"items", {{"type", "object"}, {"required", json::array({"pitch", "start_beat", "length_beats"})}}}}},
                    }},
                }},
            },
            {
                {"name", "clip_create_audio"},
                {"description",
                 "Imports an audio file (WAV, FLAC, MP3, Ogg...) as an Audio Clip on an Audio track. length_beats defaults to the "
                 "file duration at the current tempo; source_offset_beats skips into the file. The clip plays at "
                 "its own speed unless follow_tempo is set (then source_bpm says what tempo the file was made at; "
                 "without it the file is taken to be at the project tempo, and playback_rate is ignored)."},
                {"inputSchema", {
                    {"type", "object"},
                    {"required", json::array({"track_id", "audio_path", "start_beat"})},
                    {"properties", {
                        {"track_id", {{"type", "integer"}}},
                        {"audio_path", {{"type", "string"}}},
                        {"name", {{"type", "string"}}},
                        {"start_beat", {{"type", "number"}}},
                        {"length_beats", {{"type", "number"}}},
                        {"source_offset_beats", {{"type", "number"}}},
                        {"playback_rate", {{"type", "number"},
                                           {"description", "Source speed (1 = original, 2 = twice as fast)"}}},
                        {"preserve_pitch", {{"type", "boolean"},
                                            {"description", "true: time-stretch; false: varispeed"}}},
                        {"follow_tempo", {{"type", "boolean"},
                                          {"description", "Follow the project tempo (default false)"}}},
                        {"source_bpm", {{"type", "number"}, {"description", "Tempo of the file, 20..999"}}},
                    }},
                }},
            },
            {
                {"name", "track_arm"},
                {"description", "Arms / disarms an Audio track for recording."},
                {"inputSchema", {
                    {"type", "object"},
                    {"required", json::array({"track_id", "armed"})},
                    {"properties", {
                        {"track_id", {{"type", "integer"}}},
                        {"armed", {{"type", "boolean"}}},
                    }},
                }},
            },
            {
                {"name", "track_set_input"},
                {"description",
                 "Sets the recording input of an Audio track: first_input (1-based engine input "
                 "in_1..in_8), stereo pair or mono, and input monitoring."},
                {"inputSchema", {
                    {"type", "object"},
                    {"required", json::array({"track_id"})},
                    {"properties", {
                        {"track_id", {{"type", "integer"}}},
                        {"first_input", {{"type", "integer"}, {"minimum", 1}, {"maximum", 8}}},
                        {"stereo", {{"type", "boolean"}}},
                        {"monitor", {{"type", "boolean"}}},
                    }},
                }},
            },
            {
                {"name", "transport_record"},
                {"description",
                 "Starts or stops recording every armed Audio track from its own input. On stop, "
                 "each take becomes a WAV next to the project and an audio clip (undoable)."},
                {"inputSchema", {
                    {"type", "object"},
                    {"required", json::array({"action"})},
                    {"properties", {
                        {"action", {{"type", "string"}, {"enum", json::array({"start", "stop"})}}},
                        {"count_in", {{"type", "boolean"}}},
                        {"punch", {{"type", "boolean"},
                                   {"description", "keep only the part inside the loop region"}}},
                    }},
                }},
            },
            {
                {"name", "transport_set_loop"},
                {"description", "Sets the loop region (beats) and/or enables/disables looping."},
                {"inputSchema", {
                    {"type", "object"},
                    {"properties", {
                        {"enabled", {{"type", "boolean"}}},
                        {"start_beat", {{"type", "number"}}},
                        {"end_beat", {{"type", "number"}}},
                    }},
                }},
            },
            {
                {"name", "marker_add"},
                {"description", "Adds a named Timeline section marker at a beat position (undoable)."},
                {"inputSchema", {
                    {"type", "object"},
                    {"required", json::array({"beat"})},
                    {"properties", {
                        {"beat", {{"type", "number"}}},
                        {"name", {{"type", "string"}}},
                        {"color", {{"type", "integer"}, {"description", "0xRRGGBBAA"}}},
                    }},
                }},
            },
            {
                {"name", "marker_update"},
                {"description", "Moves, renames or recolours a marker (omitted fields are kept)."},
                {"inputSchema", {
                    {"type", "object"},
                    {"required", json::array({"marker_id"})},
                    {"properties", {
                        {"marker_id", {{"type", "integer"}}},
                        {"beat", {{"type", "number"}}},
                        {"name", {{"type", "string"}}},
                        {"color", {{"type", "integer"}}},
                    }},
                }},
            },
            {
                {"name", "marker_delete"},
                {"description", "Deletes a marker."},
                {"inputSchema", {
                    {"type", "object"},
                    {"required", json::array({"marker_id"})},
                    {"properties", {{"marker_id", {{"type", "integer"}}}}},
                }},
            },
            {
                {"name", "video_set"},
                {"description",
                 "Sets the project's video, shown in the Video panel in sync with the Timeline for scoring to "
                 "picture (undoable). Give `path` to load a file (MP4/H.264 best; MOV, MKV, WebM too); "
                 "`start_beat` is where its first shown frame sits on the Timeline, `offset_seconds` how far "
                 "into the file playback starts, `opacity` 0..1. Omitted fields keep their value (a new "
                 "video starts at beat 0). The project summary shows the current video."},
                {"inputSchema", {
                    {"type", "object"},
                    {"properties", {
                        {"path", {{"type", "string"}, {"description", "video file; relative = project folder"}}},
                        {"start_beat", {{"type", "number"}, {"minimum", 0},
                                        {"description", "Timeline beat where the video starts"}}},
                        {"offset_seconds", {{"type", "number"}, {"minimum", 0},
                                            {"description", "seconds into the file where playback starts"}}},
                        {"opacity", {{"type", "number"}, {"minimum", 0}, {"maximum", 1},
                                     {"description", "0 hides the picture, 1 shows it fully"}}},
                    }},
                }},
            },
            {
                {"name", "video_clear"},
                {"description", "Removes the project's video (undoable)."},
                {"inputSchema", {{"type", "object"}, {"properties", json::object()}}},
            },
            {
                {"name", "video_import_sound"},
                {"description",
                 "Puts the sound of the project's video on a new audio track, lined up with the picture "
                 "(clip at the video's start_beat, skipping offset_seconds of the file)."},
                {"inputSchema", {{"type", "object"}, {"properties", json::object()}}},
            },
            {
                {"name", "lyrics_set_text"},
                {"description",
                 "Teleprompter (0.2): sets the song's lyrics from text, one line per non-empty line, shown "
                 "in the Teleprompter panel while the playhead is inside each line (undoable). Lines whose "
                 "text is unchanged keep their timing and a changed line keeps the place of the line it "
                 "replaces; new lines follow the line before them, `line_beats` long (default 4), starting "
                 "at `start_beat` (default 0) when the song had no lyrics. Empty text removes them all. "
                 "The project summary lists the lines (`lyrics`)."},
                {"inputSchema", {
                    {"type", "object"},
                    {"required", json::array({"text"})},
                    {"properties", {
                        {"text", {{"type", "string"}, {"description", "the song text, one line per line"}}},
                        {"start_beat", {{"type", "number"}, {"minimum", 0},
                                        {"description", "where the first line goes when the song has no lyrics yet"}}},
                        {"line_beats", {{"type", "number"}, {"exclusiveMinimum", 0},
                                        {"description", "length of each new line in beats (default 4)"}}},
                    }},
                }},
            },
            {
                {"name", "lyrics_line_add"},
                {"description", "Adds one lyrics line at a beat (undoable); returns its line_id."},
                {"inputSchema", {
                    {"type", "object"},
                    {"required", json::array({"start_beat", "text"})},
                    {"properties", {
                        {"start_beat", {{"type", "number"}, {"minimum", 0}, {"description", "Timeline beat where the line shows"}}},
                        {"length_beats", {{"type", "number"}, {"exclusiveMinimum", 0},
                                          {"description", "how long it stays, in beats (default 4)"}}},
                        {"text", {{"type", "string"}, {"description", "the words of the line"}}},
                    }},
                }},
            },
            {
                {"name", "lyrics_line_update"},
                {"description", "Moves, resizes or rewrites a lyrics line (omitted fields are kept; undoable)."},
                {"inputSchema", {
                    {"type", "object"},
                    {"required", json::array({"line_id"})},
                    {"properties", {
                        {"line_id", {{"type", "integer"}, {"description", "from `lyrics` in the project summary"}}},
                        {"start_beat", {{"type", "number"}, {"minimum", 0}, {"description", "new start (Timeline beat)"}}},
                        {"length_beats", {{"type", "number"}, {"exclusiveMinimum", 0}, {"description", "new length in beats"}}},
                        {"text", {{"type", "string"}, {"description", "new words (empty keeps them)"}}},
                    }},
                }},
            },
            {
                {"name", "lyrics_line_delete"},
                {"description", "Deletes a lyrics line (undoable)."},
                {"inputSchema", {
                    {"type", "object"},
                    {"required", json::array({"line_id"})},
                    {"properties", {{"line_id", {{"type", "integer"}, {"description", "from `lyrics` in the project summary"}}}}},
                }},
            },
            {
                {"name", "lyrics_clear"},
                {"description", "Removes all the song's lyrics (undoable)."},
                {"inputSchema", {{"type", "object"}, {"properties", json::object()}}},
            },
            {
                {"name", "settings_set"},
                {"description",
                 "Changes application settings (persisted in settings.json). Pass either `patch` "
                 "(JSON merge-patch object, e.g. {\"audio\":{\"requested_buffer_size\":256}}) or "
                 "`path` + `value` (e.g. path \"mcp.http_enabled\", value true). Read the current "
                 "values from the baccan://settings resource. Changes are applied on the next UI "
                 "frame (audio engine / MCP transports restart when needed)."},
                {"inputSchema", {
                    {"type", "object"},
                    {"properties", {
                        {"patch", {{"type", "object"}}},
                        {"path", {{"type", "string"}}},
                        {"value", json::object()},
                    }},
                }},
            },
            {
                {"name", "project_import_flp"},
                {"description",
                 "Imports an FL Studio project (.flp, FL 12-26) replacing the current project in a "
                 "single undoable step: tempo, channels (mapped to Baccan instruments), patterns, "
                 "playlist, audio clips and mixer levels/effects. Returns a conversion report."},
                {"inputSchema", {
                    {"type", "object"},
                    {"required", json::array({"path"})},
                    {"properties", {
                        {"path", {{"type", "string"}}},
                        {"sample_dirs", {{"type", "array"}, {"items", {{"type", "string"}}}}},
                    }},
                }},
            },
            {
                {"name", "clip_delete"},
                {"description", "Deletes a clip from a track."},
                {"inputSchema", {
                    {"type", "object"},
                    {"required", json::array({"track_id", "clip_id"})},
                    {"properties", {
                        {"track_id", {{"type", "integer"}}},
                        {"clip_id", {{"type", "integer"}}},
                    }},
                }},
            },
            {
                {"name", "track_rename"},
                {"description", "Renames a track."},
                {"inputSchema", {
                    {"type", "object"},
                    {"required", json::array({"track_id", "name"})},
                    {"properties", {
                        {"track_id", {{"type", "integer"}}},
                        {"name", {{"type", "string"}}},
                    }},
                }},
            },
            {
                {"name", "project_set_title"},
                {"description", "Sets the project title (undoable). It is stored in the project file and shown "
                                "in the status bar; it is not the file name."},
                {"inputSchema", {
                    {"type", "object"},
                    {"required", json::array({"title"})},
                    {"properties", {
                        {"title", {{"type", "string"}}},
                    }},
                }},
            },
            {
                {"name", "project_save"},
                {"description", "Saves the project. Without `path` it saves to the project's current file "
                                "(like File > Save; fails while the project has never been saved). With "
                                "`path` it saves there (like File > Save As; `.baccan` is appended when "
                                "missing, relative paths resolve against the app's working directory) and "
                                "that file becomes the current project. A `.baccan` file is a self-contained "
                                "container with every audio source."},
                {"inputSchema", {
                    {"type", "object"},
                    {"properties", {
                        {"path", {{"type", "string"}}},
                    }},
                }},
            },
            {
                {"name", "track_remove"},
                {"description", "Removes a track (its channel strip, clips and sends targeting it)."},
                {"inputSchema", {
                    {"type", "object"},
                    {"required", json::array({"track_id"})},
                    {"properties", {
                        {"track_id", {{"type", "integer"}}},
                    }},
                }},
            },
            {
                {"name", "plugin_load"},
                {"description", "Loads a built-in, CLAP, or VST3 plugin into a track's instrument or FX insert slot. plugin_id must be one listed by baccan://plugins/catalog (an empty string empties the slot). To add an effect leave slot_index out: it goes into the first free slot. An effect slot that holds something is refused unless replace is true. A track has one instrument, so loading one swaps it. The reply names what left the slot in `replaced`."},
                {"inputSchema", {
                    {"type", "object"},
                    {"required", json::array({"track_id", "slot_role", "plugin_id"})},
                    {"properties", {
                        {"track_id", {{"type", "integer"}}},
                        {"slot_role", {{"type", "string"}, {"enum", json::array({"instrument", "insert_fx"})}}},
                        {"slot_index", {{"type", "integer"}, {"description", "Effect slot, from 0. Omit to add an effect in the first free one; required to empty a slot"}}},
                        {"plugin_id", {{"type", "string"}}},
                        {"replace", {{"type", "boolean"}, {"description", "true to swap the effect already in slot_index, dropping its settings. Only when the user asked to swap it"}}},
                    }},
                }},
            },
            {
                {"name", "plugin_set_param"},
                {"description", "Sets one parameter of a plugin instance, by numeric param_id or human/slug param_name, to normalized_value (0..1) or to value_text (as it shows it)."},
                {"inputSchema", {
                    {"type", "object"},
                    {"required", json::array()},
                    {"properties", {
                        {"instance_id", {{"type", "integer"}}},
                        {"track_id", {{"type", "integer"}}},
                        {"slot_role", {{"type", "string"}, {"enum", json::array({"instrument", "insert_fx"})}}},
                        {"slot_index", {{"type", "integer"}}},
                        {"param_id", {{"type", "integer"}}},
                        {"param_name", {{"type", "string"}}},
                        {"normalized_value", {{"type", "number"}, {"minimum", 0}, {"maximum", 1}, {"description", std::string("0..1; ") + kParamUnits + ". Values outside 0..1 are refused."}}},
                        {"value_text", {{"type", "string"}, {"description", "Instead of normalized_value: as the parameter shows it, e.g. \"1.2 kHz\", \"-6 dB\", \"Low Pass 24\" (switches list their choices in the parameters resource)"}}},
                        {"merge", {{"type", "boolean"}, {"description", "Default true: consecutive changes of this parameter share one undo step"}}},
                    }},
                }},
            },
            {
                {"name", "plugin_set_params_batch"},
                {"description", "Atomically sets multiple parameters (by param_id or param_name/slug) on a plugin instance in a single CommandBus undo step."},
                {"inputSchema", {
                    {"type", "object"},
                    {"required", json::array({"params"})},
                    {"properties", {
                        {"instance_id", {{"type", "integer"}}},
                        {"track_id", {{"type", "integer"}}},
                        {"slot_role", {{"type", "string"}, {"enum", json::array({"instrument", "insert_fx"})}}},
                        {"slot_index", {{"type", "integer"}}},
                        {"params", {{"description", std::string("Object mapping param_name/slug -> value, or array of {param_id|param_name, normalized_value | value_text}. A number is normalized 0..1 (") + kParamUnits + "); a string is the value as the parameter shows it. One wrong entry refuses the whole batch."}}},
                    }},
                }},
            },
            {
                {"name", "plugin_load_preset"},
                {"description", "Loads a factory preset (by preset_index or preset_name) on a first-party Baccan plugin instance in a single CommandBus undo step. step 1 / -1 loads the next / previous entry of the editor's preset list (factory presets, then user presets) after the one in use, as the editor's arrows do."},
                {"inputSchema", {
                    {"type", "object"},
                    {"properties", {
                        {"instance_id", {{"type", "integer"}}},
                        {"track_id", {{"type", "integer"}}},
                        {"slot_role", {{"type", "string"}, {"enum", json::array({"instrument", "insert_fx"})}}},
                        {"slot_index", {{"type", "integer"}}},
                        {"preset_index", {{"type", "integer"}}},
                        {"preset_name", {{"type", "string"}}},
                        {"step", {{"type", "integer"}, {"description", "1: next preset, -1: previous (instead of preset_index / preset_name)"}}},
                    }},
                }},
            },
            {
                {"name", "plugin_set_sidechain"},
                {"description", "Keys an FX insert from another Source track's signal (taken after that track's inserts, before its fader) so e.g. the Baccan Bus Compressor ducks on a kick. key_track_id 0 clears it. Rejects non-Source keys and keying loops. One undo step. Check supports_sidechain in baccan://plugins/{instance_id}/parameters first."},
                {"inputSchema", {
                    {"type", "object"},
                    {"required", json::array({"key_track_id"})},
                    {"properties", {
                        {"instance_id", {{"type", "integer"}}},
                        {"track_id", {{"type", "integer"}, {"description", "0 = Master"}}},
                        {"slot_index", {{"type", "integer"}, {"description", "FX insert 0..3"}}},
                        {"key_track_id", {{"type", "integer"}}},
                    }},
                }},
            },
            {
                {"name", "mixer_set_strip"},
                {"description", "Updates fader gain_db, pan, mute, or solo on a track channel strip. To silence a track set mute: true, not a low gain_db. A gain or pan outside its range is limited to it and listed in `clamped`."},
                {"inputSchema", {
                    {"type", "object"},
                    {"required", json::array({"track_id"})},
                    {"properties", {
                        {"track_id", {{"type", "integer"}}},
                        {"gain_db", {{"type", "number"}, {"description", "Fader in dB, -60..6"}}},
                        {"pan", {{"type", "number"}, {"description", "-1 = left, 0 = centre, 1 = right"}}},
                        {"mute", {{"type", "boolean"}}},
                        {"solo", {{"type", "boolean"}}},
                    }},
                }},
            },
            {
                {"name", "send_set_routing"},
                {"description", "Configures a Pre/Post-Fader Send from a Source track to an Aux track."},
                {"inputSchema", {
                    {"type", "object"},
                    {"required", json::array({"source_track_id", "aux_track_id"})},
                    {"properties", {
                        {"source_track_id", {{"type", "integer"}}},
                        {"aux_track_id", {{"type", "integer"}}},
                        {"send_index", {{"type", "integer"}}},
                        {"enabled", {{"type", "boolean"}}},
                        {"gain_db", {{"type", "number"}, {"description", "Send level in dB, -60..6; limited to it and listed in `clamped`"}}},
                        {"pre_fader", {{"type", "boolean"}}},
                    }},
                }},
            },
            {
                {"name", "automation_set_lane"},
                {"description", std::string("Creates or replaces a piecewise-linear automation curve for Track Volume (gain_db), Pan (pan), a send level (send_gain) or any plugin parameter (by param_id or param_name/slug) in a single CommandBus undo step. Units: ") + kAutomationUnits + "."},
                {"inputSchema", {
                    {"type", "object"},
                    {"required", json::array({"track_id", "target", "points"})},
                    {"properties", {
                        {"track_id", {{"type", "integer"}}},
                        {"target", {{"type", "string"}, {"enum", json::array({"gain_db", "pan", "send_gain", "device_param"})}}},
                        {"send_index", {{"type", "integer"}, {"description", "For send_gain"}}},
                        {"slot_role", {{"type", "string"}, {"enum", json::array({"instrument", "insert_fx"})}}},
                        {"slot_index", {{"type", "integer"}}},
                        {"param_id", {{"type", "integer"}}},
                        {"param_name", {{"type", "string"}}},
                        {"enabled", {{"type", "boolean"}}},
                        {"points", automation_points_schema()},
                    }},
                }},
            },
            {
                {"name", "automation_clear_lane"},
                {"description", "Removes an automation lane from a track by lane_id."},
                {"inputSchema", {
                    {"type", "object"},
                    {"required", json::array({"track_id", "lane_id"})},
                    {"properties", {
                        {"track_id", {{"type", "integer"}}},
                        {"lane_id", {{"type", "integer"}}},
                    }},
                }},
            },
            {
                {"name", "ai_audio_to_midi"},
                {"description",
                 "Transcribes a pitched Audio Clip into MIDI notes (autocorrelation pitch + RMS onset detection) and creates an undoable MIDI clip on an Instrument track."},
                {"inputSchema", {
                    {"type", "object"},
                    {"required", json::array({"track_id"})},
                    {"properties", {
                        {"track_id", {{"type", "integer"}}},
                        {"clip_id", {{"type", "integer"}}},
                        {"target_track_id", {{"type", "integer"}}},
                    }},
                }},
            },
            {
                {"name", "ai_separate_stems"},
                {"description",
                 "Splits an Audio Clip into 3 FREQUENCY BANDS (below 250 Hz, middle, above 3.5 kHz; method \"band_split\") - this is a filter, not instrument separation - writes WAV files next to the project's recordings (or output_dir) and creates 3 undoable Audio tracks/clips."},
                {"inputSchema", {
                    {"type", "object"},
                    {"required", json::array({"track_id"})},
                    {"properties", {
                        {"track_id", {{"type", "integer"}}},
                        {"clip_id", {{"type", "integer"}}},
                        {"output_dir", {{"type", "string"}}},
                    }},
                }},
            },
            {
                {"name", "ai_auto_mix"},
                {"description",
                 "Analyzes per-strip LUFS & 3-band spectral telemetry and balances track faders (plus optional baccan.eq3 spectral shaping) via undoable CommandBus mutations."},
                {"inputSchema", {
                    {"type", "object"},
                    {"properties", {
                        {"target_lufs", {{"type", "number"}}},
                        {"apply_eq", {{"type", "boolean"}}},
                    }},
                }},
            },
            {
                {"name", "command_undo"},
                {"description", "Undoes the most recent CommandBus mutation."},
                {"inputSchema", {{"type", "object"}}},
            },
            {
                {"name", "command_redo"},
                {"description", "Redoes the most recently undone CommandBus mutation."},
                {"inputSchema", {{"type", "object"}}},
            },
        })},
    };
    append_edit_tools(result["tools"]);
    append_tune_tools(result["tools"]);
    append_drum_tools(result["tools"]);
    append_sampler_tools(result["tools"]);
    append_player_tools(result["tools"]);
    append_presets_tools(result["tools"]);
    append_compose_tools(result["tools"]);
    append_listen_tools(result["tools"]);
    append_app_tools(result["tools"]);
    append_layout_tools(result["tools"]);
    append_help_tools(result["tools"]); // mcp_help.cpp
    append_activity_tools(result["tools"]); // mcp_activity.cpp
    append_audio_edit_tools(result["tools"]);
    return result;
}

} // namespace

audio::TuneService& McpServer::tune_service() {
    if (tune_service_ == nullptr) {
        own_tune_service_ = std::make_unique<audio::TuneService>();
        tune_service_ = own_tune_service_.get();
    }
    return *tune_service_;
}

audio::sampler::Recorder& McpServer::sampler_recorder() {
    if (sampler_recorder_ == nullptr) {
        own_sampler_recorder_ = std::make_unique<audio::sampler::Recorder>(engine_);
        sampler_recorder_ = own_sampler_recorder_.get();
    }
    return *sampler_recorder_;
}

audio::player::PlayerService& McpServer::player_service() {
    if (player_service_ == nullptr) {
        own_player_service_ = std::make_unique<audio::player::PlayerService>(bus_);
        player_service_ = own_player_service_.get();
    }
    return *player_service_;
}

core::SoundSetup& McpServer::sound_setup() {
    if (sound_setup_ == nullptr) {
        own_sound_setup_ = std::make_unique<core::SoundSetup>();
        sound_setup_ = own_sound_setup_.get();
    }
    return *sound_setup_;
}

audio::AudioEditService& McpServer::audio_edit_service() {
    if (audio_edit_service_ == nullptr) {
        own_audio_edit_service_ = std::make_unique<audio::AudioEditService>(bus_);
        own_audio_edit_service_->set_output_directory([this] {
            return recordings_dir_ ? recordings_dir_()
                                   : std::filesystem::temp_directory_path() / "baccan-edits";
        });
        own_audio_edit_service_->set_sample_directory(
            [this] { return sample_dir_ ? sample_dir_() : core::default_sample_dir(); },
            [this] {
                if (sample_saved_) {
                    sample_saved_();
                }
            });
        audio_edit_service_ = own_audio_edit_service_.get();
    }
    return *audio_edit_service_;
}

McpServer::McpServer(core::CommandBus& command_bus, audio::AudioEngine& audio_engine)
    : bus_(command_bus)
    , engine_(audio_engine)
    , saved_revision_(command_bus.revision()) {
}

McpServer::~McpServer() {
    stop_http_server();
    stop();
}

void McpServer::set_settings_handlers(SettingsGetter getter, SettingsSetter setter) {
    const std::scoped_lock lock(dispatch_mutex_);
    settings_getter_ = std::move(getter);
    settings_setter_ = std::move(setter);
}

void McpServer::set_project_saver(ProjectSaver saver) {
    const std::scoped_lock lock(dispatch_mutex_);
    project_saver_ = std::move(saver);
}

std::string McpServer::handle_jsonrpc_message(std::string_view request_json, bool over_http) {
    try {
        return process_message(request_json, over_http);
    } catch (const std::exception& e) {
        const json req = json::parse(request_json, nullptr, false);
        const json id = req.is_object() && req.contains("id") ? req["id"] : json(nullptr);
        return make_jsonrpc_error(id, -32602, std::string("Invalid request: ") + e.what())
            .dump(-1, ' ', false, json::error_handler_t::replace);
    }
}

std::string McpServer::process_message(std::string_view request_json, bool over_http) {
    const std::scoped_lock lock(dispatch_mutex_);
    struct Depth { // nested calls (an extension sending commands back) cannot answer later
        int& depth;
        explicit Depth(int& d) : depth(d) { ++depth; }
        ~Depth() { --depth; }
        Depth(const Depth&) = delete;
        Depth& operator=(const Depth&) = delete;
    } const depth(dispatch_depth_);
    return with_reason(request_json, dispatch_message(request_json, over_http));
}

ToolFinisher McpServer::defer_reply(const json& id) {
    if (current_request_ == nullptr || dispatch_depth_ != 1) {
        return {};
    }
    current_request_->deferred = true;
    std::shared_ptr<PendingRequest> req = current_request_;
    return make_tool_finisher(id, [req](std::string reply) { req->response.set_value(std::move(reply)); });
}

std::string McpServer::with_reason(std::string_view request_json, std::string reply) const {
    json response = json::parse(reply, nullptr, false);
    if (!response.is_object() || !response.contains("result") || !response["result"].is_object() ||
        !response["result"].value("isError", false) || !response["result"].contains("structuredContent")) {
        return reply;
    }
    json payload = response["result"]["structuredContent"];
    if (!payload.is_object() || payload.contains("error")) {
        return reply;
    }
    const json request = json::parse(request_json, nullptr, false);
    const json params = request.is_object() ? request.value("params", json::object()) : json::object();
    const std::string tool = params.value("name", std::string{});
    const json arguments = params.value("arguments", json::object());
    if (already_as_asked(tool, arguments, bus_)) {
        payload["ok"] = true;
        payload["changed"] = false;
        response["result"] = make_tool_response(payload, false);
        return response.dump(-1, ' ', false, json::error_handler_t::replace);
    }
    const std::string message = payload.value("message", std::string{});
    payload["ok"] = false;
    payload["error"] = !message.empty() ? message : explain_refusal(tool, arguments, bus_);
    response["result"] = make_tool_response(payload, true);
    return response.dump(-1, ' ', false, json::error_handler_t::replace);
}

std::string McpServer::unknown_argument(const std::string& tool, const json& args) {
    if (!args.is_object()) {
        return {};
    }
    if (argument_names_.empty()) {
        json listed = build_tools_list();
        complete_tool_schemas(listed["tools"]);
        for (const json& entry : listed["tools"]) {
            std::vector<std::string>& names = argument_names_[entry.value("name", std::string{})];
            for (const auto& [name, property] : entry["inputSchema"]["properties"].items()) {
                names.push_back(name);
            }
        }
    }
    const auto found = argument_names_.find(tool);
    if (found == argument_names_.end()) {
        return {}; // an unknown tool is answered below
    }
    for (const auto& [name, value] : args.items()) {
        if (std::ranges::find(found->second, name) == found->second.end()) {
            std::string valid;
            for (const std::string& known : found->second) {
                valid += (valid.empty() ? "" : ", ") + known;
            }
            return "unknown argument \"" + name + "\" for " + tool + ". Arguments: " +
                   (valid.empty() ? std::string("none") : valid);
        }
    }
    return {};
}

std::string McpServer::dispatch_message(std::string_view request_json, bool over_http) {

    const json req = json::parse(request_json, nullptr, false);
    if (req.is_discarded() || !req.is_object()) {
        return make_jsonrpc_error(nullptr, -32700, "Parse error").dump();
    }

    const json id = req.contains("id") ? req["id"] : json(nullptr);
    const std::string method = req.value("method", std::string{});
    const json params = req.value("params", json::object());

    if (method == "initialize") {
        return make_jsonrpc_result(id, {
            {"protocolVersion", "2024-11-05"},
            {"capabilities", {
                {"resources", json::object()},
                {"tools", json::object()},
            }},
            {"serverInfo", {
                {"name", "baccan-studio-mcp"},
                {"version", "0.2.0-alpha"},
            }},
        }).dump();
    }

    if (method == "notifications/initialized" || method == "ping") {
        return make_jsonrpc_result(id, json::object()).dump();
    }

    if (method == "resources/list") {
        return make_jsonrpc_result(id, {
            {"resources", json::array({
                {
                    {"uri", "baccan://project/summary"},
                    {"name", "Project Summary"},
                    {"mimeType", "application/json"},
                },
                {
                    {"uri", "baccan://tracks/{track_id}"},
                    {"name", "Track Details"},
                    {"mimeType", "application/json"},
                },
                {
                    {"uri", "baccan://plugins/catalog"},
                    {"name", "First-Party & Scanned Plugins Catalog (Parameters & Presets)"},
                    {"mimeType", "application/json"},
                },
                {
                    {"uri", "baccan://plugins/{instance_id}/parameters"},
                    {"name", "Plugin Parameters & Presets"},
                    {"mimeType", "application/json"},
                },
                {
                    {"uri", kDrumPadsUri},
                    {"name", "Drum machine pads: names, MIDI notes, loaded samples (file, missing) and per-pad sample parameters"},
                    {"mimeType", "application/json"},
                },
                {
                    {"uri", kSamplerZonesUri},
                    {"name", "Baccan Sampler zones: layout, files, key and velocity ranges, root, loop points and playback settings"},
                    {"mimeType", "application/json"},
                },
                {
                    {"uri", kPlayerCreditsUri},
                    {"name", "Preset player: the loaded sounds with the author, source and licence of every sample in use"},
                    {"mimeType", "application/json"},
                },
                {
                    {"uri", kPresetLibraryUri},
                    {"name", "Every saved preset of every plugin (no plugin loaded): name, plugin, info, available or why not"},
                    {"mimeType", "application/json"},
                },
                {
                    {"uri", kInstrumentCatalogUri},
                    {"name", "Installed instrument libraries of third-party plugins: definitions, libraries, counts by status"},
                    {"mimeType", "application/json"},
                },
                {
                    {"uri", "baccan://mixer/routing"},
                    {"name", "Mixer Routing & Meters"},
                    {"mimeType", "application/json"},
                },
                {
                    {"uri", "baccan://settings"},
                    {"name", "Application Settings (audio, MIDI, plugins, MCP, UI, library)"},
                    {"mimeType", "application/json"},
                },
                {
                    {"uri", "baccan://midi/mappings"},
                    {"name", "MIDI learn: controller mappings (cc, channel, target) and the learning state"},
                    {"mimeType", "application/json"},
                },
                {
                    {"uri", "baccan://master/loudness"},
                    {"name", "Master loudness (BS.1770 / EBU R 128: momentary, short-term, integrated LUFS, LRA, true peak) and 64-band spectrum"},
                    {"mimeType", "application/json"},
                },
                {
                    {"uri", "baccan://mixer/analysis"},
                    {"name", "Mixer Loudness (LUFS / True Peak) & 3-Band Spectral Analysis"},
                    {"mimeType", "application/json"},
                },
                {
                    {"uri", "baccan://autosaves"},
                    {"name", "Autosaves left by instances that did not close cleanly (autosave_recover)"},
                    {"mimeType", "application/json"},
                },
                {
                    {"uri", "baccan://extensions"},
                    {"name", "Actions of the Extensions menu (extension_action_run)"},
                    {"mimeType", "application/json"},
                },
                {
                    {"uri", "baccan://layouts"},
                    {"name", "Named layouts of the panels (layout_list, layout_load, ...) and unreadable layout files"},
                    {"mimeType", "application/json"},
                },
                {
                    {"uri", "baccan://window"},
                    {"name", "The main window: size, maximised / full screen, and the state saved for the next start"},
                    {"mimeType", "application/json"},
                },
                {
                    {"uri", "baccan://history"},
                    {"name", "Undo and redo history: what each step does, the next one first"},
                    {"mimeType", "application/json"},
                },
                {
                    {"uri", "baccan://player/map"},
                    {"name", "Each preset player's zones: keys, velocities and root of every sample"},
                    {"mimeType", "application/json"},
                },
                {
                    {"uri", "baccan://analysis/harmony"},
                    {"name", "Harmony analysis of the MIDI: key, chords per bar, progression. Select with ?tracks=1,2&clips=3"},
                    {"mimeType", "application/json"},
                },
                tune_resource_entry(),
                {{"uri", "baccan://activity"}, {"name", "What the application is doing in the background, and recent slow UI frames"}, {"mimeType", "application/json"}},
            })},
        }).dump();
    }

    if (method == "resources/templates/list") {
        // The resources whose address holds an id (resources/list names them too).
        const json listed = json::parse(dispatch_message(
            R"({"jsonrpc":"2.0","id":0,"method":"resources/list"})", over_http));
        json templates = json::array();
        for (const json& r : listed["result"]["resources"]) {
            const std::string uri = r.value("uri", std::string{});
            if (uri.find('{') != std::string::npos) {
                templates.push_back({{"uriTemplate", uri}, {"name", r.value("name", std::string{})},
                                     {"mimeType", r.value("mimeType", std::string{"application/json"})}});
            }
        }
        return make_jsonrpc_result(id, {{"resourceTemplates", std::move(templates)}}).dump();
    }

    if (method == "resources/read") {
        const std::string uri = params.value("uri", std::string{});
        std::optional<json> payload;

        if (uri == "baccan://project/summary") {
            payload = build_resource_project_summary(bus_.model(), engine_);
            const std::filesystem::path file = project_host_.file ? project_host_.file() : saved_file_;
            (*payload)["file"] = file.empty() ? json(nullptr) : json(file.string());
            (*payload)["unsaved_changes"] =
                project_host_.modified ? project_host_.modified() : bus_.revision() != saved_revision_;
        } else if (uri == "baccan://mixer/routing") {
            payload = build_resource_mixer_routing(bus_.model(), engine_.graph());
        } else if (uri == "baccan://midi/mappings") {
            json maps = json::array();
            for (const auto& m : bus_.model().midi_mappings) {
                const char* kind = m.kind == core::AutomationTargetKind::StripGain  ? "gain_db"
                                   : m.kind == core::AutomationTargetKind::StripPan ? "pan"
                                   : m.kind == core::AutomationTargetKind::SendGain ? "send_gain"
                                                                                    : "device_param";
                maps.push_back({{"mapping_id", m.mapping_id}, {"cc", m.cc}, {"channel", m.channel < 0 ? json(nullptr) : json(m.channel)},
                                {"target", kind}, {"track_id", m.track_id}, {"slot_index", m.slot_index},
                                {"param_id", m.param_id}});
            }
            payload = json{{"mappings", std::move(maps)},
                           {"learning", midi_learn_ != nullptr && midi_learn_->is_learning()}};
        } else if (uri == "baccan://master/loudness") {
            engine_.pump_master_analysis();
            const audio::MasterAnalysis::Results m = engine_.master_analysis().results();
            const auto num = [](double v) -> json { return std::isinf(v) ? json(nullptr) : json(v); };
            json bands = json::array();
            const auto& sp = m.spectrum_db;
            for (std::size_t i = 0; i < sp.size(); ++i) {
                bands.push_back({{"hz", audio::MasterAnalysis::band_frequency(i)}, {"db", sp[i]}});
            }
            payload = json{
                {"momentary_lufs", num(m.momentary)},
                {"short_term_lufs", num(m.short_term)},
                {"integrated_lufs", num(m.integrated)},
                {"loudness_range_lu", m.loudness_range},
                {"true_peak_dbtp", num(m.true_peak_db)},
                {"sample_peak_dbfs", num(m.sample_peak_db)},
                {"spectrum", std::move(bands)},
            };
        } else if (uri == "baccan://mixer/analysis") {
            payload = build_resource_mixer_analysis(bus_.model(), engine_.graph());
        } else if (uri == "baccan://settings") {
            if (settings_getter_) {
                json parsed = json::parse(settings_getter_(), nullptr, false);
                if (!parsed.is_discarded()) {
                    payload = std::move(parsed);
                }
            }
        } else if (uri == "baccan://activity") { // mcp_activity.cpp
            payload = build_resource_activity();
        } else if (uri == "baccan://autosaves") {
            payload = build_resource_autosaves(app_host_);
        } else if (uri == "baccan://layouts") {
            payload = build_resource_layouts(layout_host_);
        } else if (uri == "baccan://window") {
            payload = build_resource_window(layout_host_);
        } else if (uri == "baccan://extensions") {
            payload = build_resource_extensions(app_host_);
        } else if (uri == "baccan://history") {
            payload = json{{"undo", bus_.history(false)}, {"redo", bus_.history(true)}};
        } else if (uri == "baccan://player/map") {
            payload = build_resource_player_map(bus_.model());
        } else if (uri.starts_with("baccan://analysis/harmony")) {
            if (const auto selection = parse_harmony_query(uri); selection.has_value()) {
                payload = core::analyze_project_harmony(bus_.model(), *selection).to_json();
            }
        } else if (uri.starts_with("baccan://tune/")) {
            TuneContext tc{bus_, tune_service(), tune_editor_opener_, tune_renderer_};
            payload = read_tune_resource(uri, tc);
        } else if (uri == kPlayerCreditsUri) {
            payload = build_resource_player_credits(bus_.model());
        } else if (uri == kPresetLibraryUri) {
            payload = build_resource_preset_library();
        } else if (uri == kInstrumentCatalogUri) {
            payload = build_resource_instrument_catalog(*catalog_);
        } else if (uri == kSamplerZonesUri) {
            payload = build_resource_sampler_zones(bus_.model());
        } else if (uri == kDrumPadsUri) {
            payload = build_resource_drum_pads(bus_.model());
        } else if (uri == "baccan://plugins/catalog") {
            payload = build_resource_plugins_catalog();
        } else if (uri.starts_with("baccan://tracks/")) {
            const std::string_view id_part = std::string_view(uri).substr(16);
            if (const auto tid = parse_u32(id_part); tid.has_value()) {
                payload = build_resource_track_detail(bus_.model(), *tid, engine_.graph().stretch_service());
            }
        } else if (uri.starts_with("baccan://plugins/") && uri.ends_with("/parameters")) {
            std::string_view mid = std::string_view(uri).substr(17);
            mid.remove_suffix(11);
            if (const auto iid = parse_u32(mid); iid.has_value()) {
                payload = build_resource_plugin_parameters(bus_.model(), engine_.graph(), *iid);
            }
        }

        if (!payload.has_value()) {
            return make_jsonrpc_error(id, -32602, "Unknown or invalid resource URI").dump();
        }

        return make_jsonrpc_result(id, {
            {"contents", json::array({{
                {"uri", uri},
                {"mimeType", "application/json"},
                {"text", payload->dump()},
            }})},
        }).dump();
    }

    if (method == "tools/list") {
        json listed = build_tools_list();
        complete_tool_schemas(listed["tools"]);
        return make_jsonrpc_result(id, std::move(listed)).dump();
    }

    if (method == "tools/call") {
        const std::string tool_name = params.value("name", std::string{});
        const json args = params.value("arguments", json::object());
        // An argument the tool does not know is a mistake: obeying the rest would answer "ok" to a
        // request that was not followed.
        if (std::string unknown = unknown_argument(tool_name, args); !unknown.empty()) {
            return make_jsonrpc_result(id, make_tool_response({{"ok", false}, {"error", unknown}}, true)).dump();
        }

        if (is_audio_edit_tool(tool_name)) { // Audio Editor (mcp_audio_edit.cpp)
            AudioEditContext ac{bus_, audio_edit_service(), audio_editor_opener_, audio_zone_editor_opener_};
            const AudioEditReply reply = call_audio_edit_tool(tool_name, args, ac);
            return make_jsonrpc_result(id, make_tool_response(reply.payload, reply.error)).dump();
        }

        if (is_compose_tool(tool_name)) { // notes, clips and projects (mcp_compose.cpp)
            ComposeContext cc{bus_, project_host_, saved_revision_, saved_file_};
            cc.defer = [this, &id]() { return defer_reply(id); };
            const ComposeReply reply = call_compose_tool(tool_name, args, cc);
            if (reply.deferred) {
                return {}; // answered through a ToolFinisher
            }
            return make_jsonrpc_result(id, make_tool_response(reply.content, reply.is_error)).dump();
        }

        if (is_app_tool(tool_name)) { // previews, extensions, recovery, scans, meter readings (mcp_app.cpp)
            AppContext app{bus_, engine_, app_host_, tune_renderer_,
                           [this](std::uint32_t instance_id) -> const audio::AudioDevice* {
                               const auto slot =
                                   find_device_by_instance_id(bus_.model(), engine_.graph(), instance_id);
                               return slot.has_value() ? slot->device : nullptr;
                           },
                           project_host_.modified ? project_host_.modified() : bus_.revision() != saved_revision_,
                           over_http};
            app.defer = [this, &id]() { return defer_reply(id); };
            const std::uint64_t before = bus_.revision();
            const AppReply reply = call_app_tool(tool_name, args, app);
            if (reply.deferred) {
                return {}; // answered through a ToolFinisher
            }
            if (tool_name == "autosave_recover" && !reply.is_error && !project_host_.modified &&
                bus_.revision() != before) {
                saved_file_.clear(); // recovered work is not saved anywhere yet
            }
            return make_jsonrpc_result(id, make_tool_response(reply.content, reply.is_error)).dump();
        }

        if (is_help_tool(tool_name)) { // Help → Search commands (mcp_help.cpp)
            const HelpReply reply =
                call_help_tool(tool_name, args, command_source_ ? command_source_() : core::builtin_commands());
            return make_jsonrpc_result(id, make_tool_response(reply.content, reply.is_error)).dump();
        }

        if (is_layout_tool(tool_name)) { // named layouts of the panels (mcp_layouts.cpp)
            const LayoutReply reply = call_layout_tool(tool_name, args, layout_host_, over_http);
            return make_jsonrpc_result(id, make_tool_response(reply.content, reply.is_error)).dump();
        }

        if (is_activity_tool(tool_name)) { // background jobs (mcp_activity.cpp)
            const ActivityReply reply = call_activity_tool(tool_name, args);
            return make_jsonrpc_result(id, make_tool_response(reply.content, reply.is_error)).dump();
        }

        if (is_listen_tool(tool_name)) { // measuring, waveforms, mixdown (mcp_listen.cpp)
            ListenContext lc{bus_, engine_};
            lc.defer = [this, &id]() { return defer_reply(id); };
            lc.background = background_;
            lc.after_frame = after_frame_;
            const ListenReply reply = call_listen_tool(tool_name, args, lc);
            if (reply.deferred) {
                return {}; // answered through a ToolFinisher
            }
            return make_jsonrpc_result(id, make_tool_response(reply.content, reply.is_error)).dump();
        }

        if (is_tune_tool(tool_name)) { // Baccan Tune (mcp_tune.cpp)
            TuneContext tc{bus_, tune_service(), tune_editor_opener_, tune_renderer_};
            const TuneReply reply = call_tune_tool(tool_name, args, tc);
            return make_jsonrpc_result(id, make_tool_response(reply.payload, reply.error)).dump();
        }

        // Shared by automation_set_lane and the MIDI learn tools: turns the target arguments
        // (target, slot_role / slot_index, param_id / param_name, send_index) into an identity.
        const auto resolve_param_target = [&](const json& a, const std::string& target_str,
                                              core::AutomationTargetKind& target_kind, int& slot_index,
                                              std::uint32_t& param_id) -> std::optional<std::string> {
            target_kind = core::AutomationTargetKind::StripGain;
            slot_index = -1;
            param_id = 0U;
            if (target_str == "pan") {
                target_kind = core::AutomationTargetKind::StripPan;
            } else if (target_str == "send_gain") {
                target_kind = core::AutomationTargetKind::SendGain;
                slot_index = std::max(0, a.value("send_index", 0));
            } else if (target_str == "device_param") {
                target_kind = core::AutomationTargetKind::DeviceParam;
                slot_index = a.value("slot_index", -1);
                if (a.contains("slot_role") && a["slot_role"].is_string()) {
                    const std::string role = a["slot_role"].get<std::string>();
                    if (role == "instrument") {
                        slot_index = -1;
                    } else if (slot_index < 0) {
                        slot_index = 0;
                    }
                }
                if (a.contains("param_id") && a["param_id"].is_number_unsigned()) {
                    param_id = a["param_id"].get<std::uint32_t>();
                } else if (a.contains("param_name") && a["param_name"].is_string()) {
                    auto slot_opt = resolve_device_slot(bus_.model(), engine_.graph(), a);
                    if (slot_opt.has_value()) {
                        if (const audio::AudioDevice* dev_ptr = ensure_slot_device(*slot_opt); dev_ptr != nullptr) {
                            if (const auto pid = resolve_param_id_by_name(*dev_ptr, a["param_name"].get<std::string>());
                                pid.has_value()) {
                                param_id = *pid;
                            } else {
                                return std::string("Unknown device param_name");
                            }
                        }
                    }
                }
            }
            return std::nullopt;
        };

        if (is_sampler_tool(tool_name)) { // Baccan Sampler (mcp_sampler.cpp)
            SamplerContext sc{
                bus_, sampler_recorder(),
                [this] {
                    return (recordings_dir_ ? recordings_dir_() : core::config_dir() / "recordings") / "Sampler";
                },
                static_cast<std::uint32_t>(std::max(8000.0, engine_.transport().sample_rate())),
                sampler_editor_opener_};
            const SamplerToolResult reply = call_sampler_tool(tool_name, args, sc);
            return make_jsonrpc_result(id, make_tool_response(reply.content, reply.is_error)).dump();
        }
        if (is_player_tool(tool_name)) { // the preset player (mcp_player.cpp)
            PlayerContext pc{bus_, player_service(), sound_folders_, sound_setup(), player_editor_opener_};
            const PlayerToolResult reply = call_player_tool(tool_name, args, pc);
            return make_jsonrpc_result(id, make_tool_response(reply.content, reply.is_error)).dump();
        }
        if (is_presets_tool(tool_name)) { // the preset library and the instrument catalogue (mcp_presets.cpp)
            PresetsContext pc{bus_, engine_, *catalog_, native_editor_opener_, pending_captures()};
            const PresetsToolResult reply = call_presets_tool(tool_name, args, pc);
            return make_jsonrpc_result(id, make_tool_response(reply.content, reply.is_error)).dump();
        }
        if (auto drum = handle_drum_tool(tool_name, args, bus_); drum.has_value()) {
            return make_jsonrpc_result(id, make_tool_response(drum->content, drum->is_error)).dump();
        }
        if (tool_name == "transport_set_state") {
            json clamped = json::array();
            if (args.contains("bpm") && args["bpm"].is_number()) {
                const double bpm = std::clamp(args["bpm"].get<double>(), 20.0, 999.0);
                if (bpm != args["bpm"].get<double>()) {
                    clamped.push_back("bpm");
                }
                (void)bus_.set_transport_bpm(bpm, false); // tempo reaches the engine through the plan
            }
            if (args.contains("position_beats") && args["position_beats"].is_number()) {
                const double pos_beats = std::max(0.0, args["position_beats"].get<double>());
                const auto samples = engine_.transport().start_sample(pos_beats);
                engine_.transport().set_sample_position(samples);
                engine_.submit_command(audio::EngineCommand::make_seek_samples(samples));
            }
            if (args.contains("metronome") && args["metronome"].is_boolean()) {
                const bool click = args["metronome"].get<bool>();
                engine_.transport().set_metronome_enabled(click);
                engine_.submit_command(audio::EngineCommand::make_metronome(click));
            }
            if (args.contains("playing") && args["playing"].is_boolean()) {
                const bool play = args["playing"].get<bool>();
                engine_.transport().set_playing(play);
                engine_.submit_command(audio::EngineCommand::make_play(play));
            }
            json reply = {{"ok", true},
                          {"bpm", bus_.model().transport.bpm},
                          {"playing", engine_.transport().is_playing()},
                          {"metronome", engine_.transport().metronome_enabled()}};
            if (!clamped.empty()) {
                reply["clamped"] = std::move(clamped);
            }
            return make_jsonrpc_result(id, make_tool_response(reply)).dump();
        }

        if (tool_name == "transport_audition") {
            const auto note = args.find("note");
            const auto on = args.find("on");
            const std::uint32_t track_id = args.value("track_id", 0U);
            const core::TrackModel* t = bus_.model().find_track(track_id);
            if (t == nullptr || t->kind != core::TrackCategory::Instrument || note == args.end() ||
                !note->is_number_integer() || note->get<std::int64_t>() < 0 || note->get<std::int64_t>() > 127 ||
                on == args.end() || !on->is_boolean()) {
                return make_jsonrpc_result(id, make_tool_response({
                    {"ok", false}, {"error", "give track_id of an instrument track, note 0..127 and on true or false"}},
                    true)).dump();
            }
            const auto key = static_cast<std::uint8_t>(note->get<std::int64_t>());
            const float velocity = static_cast<float>(std::clamp(args.value("velocity", 100), 1, 127)) / 127.0F;
            const bool sent = engine_.submit_command(
                on->get<bool>() ? audio::EngineCommand::make_note_on(track_id, key, velocity)
                                : audio::EngineCommand::make_note_off(track_id, key));
            return make_jsonrpc_result(id, make_tool_response({{"ok", sent}, {"note", key}}, !sent)).dump();
        }

        if (tool_name == "automation_clear_all") {
            const std::uint32_t track_id = args.value("track_id", 0U);
            const std::size_t before = bus_.undo_count();
            (void)bus_.remove_all_automation(track_id);
            const bool changed = bus_.undo_count() != before;
            if (track_id != 0 && bus_.model().find_track(track_id) == nullptr) {
                return make_jsonrpc_result(id, make_tool_response({{"ok", false}}, true)).dump();
            }
            return make_jsonrpc_result(id, make_tool_response({{"ok", true}, {"changed", changed}})).dump();
        }

        if (tool_name == "track_create") {
            const std::string name = args.value("name", std::string{"Track"});
            const std::string kind_str = args.value("kind", std::string{"instrument"});
            const auto cat_opt = parse_track_category(kind_str);
            if (!cat_opt.has_value()) {
                return make_jsonrpc_result(
                    id, make_tool_response({{"error", "Invalid track kind"}}, true)).dump();
            }
            const std::uint32_t color = args.value("color", 0xE0A030FFU);
            const std::uint32_t tid   = bus_.create_track(*cat_opt, name, color);
            return make_jsonrpc_result(id, make_tool_response({
                {"ok", tid != 0U},
                {"track_id", tid},
                {"name", name},
                {"kind", track_category_label(*cat_opt)},
            }, tid == 0U)).dump();
        }

        if (tool_name == "clip_create_midi") {
            const std::uint32_t track_id = args.value("track_id", 0U);
            const double start_beat      = args.value("start_beat", 0.0);
            const double length_beats    = args.value("length_beats", 4.0);
            const std::string name       = args.value("name", std::string{"AI Clip"});

            std::string note_error;
            json clamped = json::array();
            if (const std::string other =
                    unknown_field(args, {"track_id", "name", "start_beat", "length_beats", "notes_array"});
                !other.empty()) {
                note_error = "unknown argument " + other + ": the notes go in notes_array";
            }
            auto notes = note_error.empty() ? read_midi_notes(args, clamped, note_error) : std::nullopt;
            if (!notes.has_value()) {
                return make_jsonrpc_result(
                    id, make_tool_response({{"ok", false}, {"error", note_error}}, true)).dump();
            }
            const std::size_t note_count = notes->size();
            const std::uint32_t clip_id =
                bus_.create_midi_clip(track_id, name, start_beat, length_beats, std::move(*notes));
            json reply = {{"ok", clip_id != 0U}, {"clip_id", clip_id}, {"track_id", track_id}};
            if (clip_id == 0U) {
                const core::TrackModel* t = bus_.model().find_track(track_id);
                reply["error"] = t == nullptr ? "there is no track " + std::to_string(track_id)
                                 : t->kind != core::TrackCategory::Instrument
                                     ? "MIDI clips go on instrument tracks"
                                 : t->frozen ? "the track is frozen: unfreeze it first"
                                             : "the project refused the clip (check start_beat and length_beats)";
            } else {
                reply["note_count"] = note_count;
            }
            if (!clamped.empty()) {
                reply["clamped"] = std::move(clamped);
            }
            return make_jsonrpc_result(id, make_tool_response(reply, clip_id == 0U)).dump();
        }

        if (tool_name == "clip_create_audio") {
            const std::uint32_t track_id = args.value("track_id", 0U);
            const std::string audio_path = args.value("audio_path", std::string{});
            const double start_beat      = std::max(0.0, args.value("start_beat", 0.0));
            const double offset_beats    = std::max(0.0, args.value("source_offset_beats", 0.0));
            std::shared_ptr<core::AudioClipBuffer> buf =
                audio_path.empty() ? nullptr : core::load_audio_file(audio_path);
            if (buf == nullptr || buf->frame_count() == 0) {
                return make_jsonrpc_result(id, make_tool_response(
                    {{"error", "Cannot read the audio file (WAV, FLAC, MP3, Ogg...): " + audio_path}}, true)).dump();
            }
            const core::TempoMap tempo = bus_.model().transport.tempo_map();
            const double file_seconds = static_cast<double>(buf->frame_count()) /
                                        static_cast<double>(buf->sample_rate);
            // beats the file spans from the clip start (follows the tempo map, D-017)
            const double file_beats =
                tempo.beat_at_seconds(tempo.seconds_at(start_beat) + file_seconds) - start_beat;
            const bool follow = args.value("follow_tempo", false); // D-022
            const double rate = follow ? 1.0 : std::clamp(args.value("playback_rate", 1.0), 0.25, 4.0);
            const double offset_seconds = offset_beats * 60.0 / tempo.base_bpm();
            core::SourceTempo made_at;
            if (const auto it = args.find("source_bpm"); it != args.end() && it->is_number() &&
                                                         it->get<double>() > 0.0) {
                made_at.bpm = std::clamp(it->get<double>(), core::kMinTempoBpm, core::kMaxTempoBpm);
            }
            double clip_offset = offset_beats; // in the unit the clip stores
            double default_length = tempo.beat_at_seconds(tempo.seconds_at(start_beat) +
                                                          std::max(0.0, file_seconds - offset_seconds) / rate) -
                                    start_beat;
            if (follow) {
                const double zero_s = tempo.seconds_at(start_beat) - offset_seconds;
                if (!made_at.known()) {
                    made_at = core::source_tempo_from_project(tempo, zero_s, file_seconds);
                    clip_offset = std::max(0.0, start_beat - tempo.beat_at_seconds(zero_s));
                } else {
                    clip_offset = made_at.map().beat_at_seconds(offset_seconds);
                    default_length = made_at.map().beat_at_seconds(file_seconds) - clip_offset;
                }
            }
            const double length_beats = args.contains("length_beats") && args["length_beats"].is_number()
                                            ? args["length_beats"].get<double>()
                                            : std::max(0.25, default_length);
            const std::string name = args.value(
                "name", std::filesystem::path(audio_path).stem().string());
            const std::uint32_t clip_id = bus_.create_audio_clip(
                track_id, name, start_beat, length_beats, audio_path, std::move(buf), clip_offset,
                rate, args.value("preserve_pitch", true), std::move(made_at), follow);
            return make_jsonrpc_result(id, make_tool_response({
                {"ok", clip_id != 0U},
                {"clip_id", clip_id},
                {"track_id", track_id},
                {"length_beats", length_beats},
                {"file_length_beats", file_beats},
            }, clip_id == 0U)).dump();
        }

        if (tool_name == "track_arm") {
            const bool ok = bus_.set_track_armed(args.value("track_id", 0U),
                                                 args.value("armed", true));
            return make_jsonrpc_result(id, make_tool_response({{"ok", ok}}, !ok)).dump();
        }

        if (tool_name == "track_set_input") {
            const std::uint32_t tid = args.value("track_id", 0U);
            const core::TrackModel* t = bus_.model().find_track(tid);
            if (t == nullptr || t->kind != core::TrackCategory::Audio) {
                return make_jsonrpc_result(id, make_tool_response(
                    {{"error", "track_id must be an Audio track"}}, true)).dump();
            }
            const int first = args.contains("first_input")
                                  ? std::clamp(args.value("first_input", 1), 1, 8) - 1
                                  : t->input.first_channel;
            (void)bus_.set_track_input(tid, first, args.value("stereo", t->input.stereo),
                                       args.value("monitor", t->input.monitor));
            const core::TrackInputModel& in = bus_.model().find_track(tid)->input;
            return make_jsonrpc_result(id, make_tool_response({
                {"ok", true}, {"first_input", in.first_channel + 1}, {"stereo", in.stereo},
                {"monitor", in.monitor},
            })).dump();
        }

        if (tool_name == "transport_record") {
            const std::string action = args.value("action", std::string{"start"});
            if (action == "start") {
                const std::size_t n = audio::start_recording(
                    engine_, bus_, *recording_session_,
                    audio::RecordOptions{args.value("count_in", false), args.value("punch", false)});
                return make_jsonrpc_result(id, make_tool_response(
                    {{"ok", n > 0U}, {"recording_tracks", n}}, n == 0U)).dump();
            }
            const std::filesystem::path dir =
                recordings_dir_ ? recordings_dir_() : core::config_dir() / "recordings";
            const std::size_t clips =
                audio::stop_recording_and_commit(engine_, bus_, *recording_session_, dir);
            return make_jsonrpc_result(id, make_tool_response(
                {{"ok", true}, {"clips_created", clips}, {"directory", dir.string()},
                 {"dropped_frames", recording_session_->dropped_frames}})).dump();
        }

        if (tool_name == "transport_set_loop") {
            const auto& tp = bus_.model().transport;
            const bool en = args.value("enabled", tp.loop_enabled);
            const double s = std::max(0.0, args.value("start_beat", tp.loop_start_beats));
            const double wanted_end = args.value("end_beat", tp.loop_end_beats);
            const double e = std::max(s + 0.25, wanted_end);
            const bool ok = bus_.set_transport_loop(en, s, e);
            engine_.submit_command(audio::EngineCommand::make_loop(en, static_cast<float>(s),
                                                                   static_cast<float>(e)));
            json reply = {{"ok", ok}, {"enabled", en}, {"start_beat", s}, {"end_beat", e}};
            if (e != wanted_end) {
                reply["clamped"] = json::array({"end_beat"}); // a loop spans at least a quarter beat
            }
            return make_jsonrpc_result(id, make_tool_response(reply, !ok)).dump();
        }

        if (tool_name == "marker_add") {
            const std::uint32_t mid = bus_.add_marker(
                args.value("beat", 0.0), args.value("name", std::string{}),
                args.value("color", 0xE0A030FFU));
            return make_jsonrpc_result(id, make_tool_response(
                {{"ok", mid != 0U}, {"marker_id", mid}}, mid == 0U)).dump();
        }

        if (tool_name == "marker_update") {
            const std::uint32_t mid = args.value("marker_id", 0U);
            const core::MarkerModel* m = bus_.model().find_marker(mid);
            if (m == nullptr) {
                return make_jsonrpc_result(id, make_tool_response(
                    {{"error", "Unknown marker_id"}}, true)).dump();
            }
            if (!args.contains("beat") && !args.contains("name") && !args.contains("color")) {
                return make_jsonrpc_result(id, make_tool_response(
                    {{"ok", false}, {"error", "give what to change: beat, name or color"}}, true)).dump();
            }
            const bool ok = bus_.update_marker(mid, args.value("beat", m->beat),
                                               args.value("name", m->name),
                                               args.value("color", m->color_rgba));
            return make_jsonrpc_result(id, make_tool_response({{"ok", ok}}, !ok)).dump();
        }

        if (tool_name == "marker_delete") {
            const bool ok = bus_.delete_marker(args.value("marker_id", 0U));
            return make_jsonrpc_result(id, make_tool_response({{"ok", ok}}, !ok)).dump();
        }

        if (tool_name == "video_set") {
            const auto refuse = [&](const std::string& why) {
                return make_jsonrpc_result(id, make_tool_response({{"ok", false}, {"error", why}}, true)).dump();
            };
            const auto& current = bus_.model().video;
            if (!current.has_value() && !args.contains("path")) {
                return refuse("the project has no video yet: give path");
            }
            if (!args.contains("path") && !args.contains("start_beat") && !args.contains("offset_seconds") &&
                !args.contains("opacity")) {
                return refuse("give what to change: path, start_beat, offset_seconds or opacity");
            }
            core::VideoModel v = current.value_or(core::VideoModel{});
            for (const char* key : {"start_beat", "offset_seconds", "opacity"}) {
                if (args.contains(key) && (!args[key].is_number() || args[key].get<double>() < 0.0 ||
                                           !std::isfinite(args[key].get<double>()))) {
                    return refuse(std::string(key) + " must be a number of 0 or more");
                }
            }
            if (args.contains("opacity") && args["opacity"].get<double>() > 1.0) {
                return refuse("opacity goes from 0 to 1");
            }
            if (args.contains("path")) {
                if (!args["path"].is_string() || args["path"].get<std::string>().empty()) {
                    return refuse("path must name a video file");
                }
                const std::string path = args["path"].get<std::string>();
                if (!current.has_value() || current->path != path) {
                    std::string why;
                    if (core::VideoDecoder::open(core::resolve_video_path(bus_.model(), path), &why) == nullptr) {
                        return refuse("cannot play that file: " + why);
                    }
                    v.offset_seconds = 0.0;
                }
                v.path = path;
            }
            v.start_beat = args.value("start_beat", v.start_beat);
            v.offset_seconds = args.value("offset_seconds", v.offset_seconds);
            v.opacity = static_cast<float>(args.value("opacity", static_cast<double>(v.opacity)));
            if (current.has_value() && *current == v) {
                return make_jsonrpc_result(id, make_tool_response({{"ok", true}, {"changed", false}}, false)).dump();
            }
            if (!bus_.set_video(v)) {
                return refuse("the video could not be set");
            }
            return make_jsonrpc_result(id, make_tool_response({{"ok", true}, {"changed", true}}, false)).dump();
        }

        if (tool_name == "video_clear") {
            if (!bus_.clear_video()) {
                return make_jsonrpc_result(id, make_tool_response(
                    {{"ok", false}, {"error", "the project has no video"}}, true)).dump();
            }
            return make_jsonrpc_result(id, make_tool_response({{"ok", true}}, false)).dump();
        }

        if (tool_name == "video_import_sound") {
            std::string why;
            const auto made = core::import_video_sound(bus_, &why);
            if (made.clip_id == 0U) {
                return make_jsonrpc_result(id, make_tool_response({{"ok", false}, {"error", why}}, true)).dump();
            }
            return make_jsonrpc_result(id, make_tool_response(
                {{"ok", true}, {"track_id", made.track_id}, {"clip_id", made.clip_id}}, false)).dump();
        }

        if (tool_name.starts_with("lyrics_")) {
            const auto refuse = [&](const std::string& why) {
                return make_jsonrpc_result(id, make_tool_response({{"ok", false}, {"error", why}}, true)).dump();
            };
            const auto done = [&](json result) {
                result["ok"] = true;
                return make_jsonrpc_result(id, make_tool_response(std::move(result), false)).dump();
            };
            const auto bad_number = [&](const char* key, bool positive) {
                if (!args.contains(key)) {
                    return false;
                }
                const json& v = args[key];
                return !v.is_number() || !std::isfinite(v.get<double>()) || v.get<double>() < 0.0 ||
                       (positive && v.get<double>() <= 0.0);
            };
            if (bad_number("start_beat", false)) {
                return refuse("start_beat must be a number of 0 or more");
            }
            if (bad_number("line_beats", true) || bad_number("length_beats", true)) {
                return refuse("the length must be a number above 0 (beats)");
            }
            if (args.contains("text") && !args["text"].is_string()) {
                return refuse("text must be a string");
            }
            if (tool_name == "lyrics_set_text") {
                if (!args.contains("text")) {
                    return refuse("give text: the song's lyrics, one line per line");
                }
                const bool changed = bus_.set_lyrics_text(args["text"].get<std::string>(),
                                                          args.value("start_beat", 0.0), args.value("line_beats", 4.0));
                return done({{"changed", changed}, {"lines", bus_.model().lyrics.size()}});
            }
            if (tool_name == "lyrics_line_add") {
                if (!args.contains("start_beat")) {
                    return refuse("give start_beat");
                }
                const std::uint32_t line = bus_.add_lyric_line(args["start_beat"].get<double>(),
                                                               args.value("length_beats", 4.0),
                                                               args.value("text", std::string{}));
                if (line == 0U) {
                    return refuse("give the line's text");
                }
                return done({{"line_id", line}});
            }
            if (tool_name == "lyrics_clear") {
                if (!bus_.clear_lyrics()) {
                    return refuse("the song has no lyrics");
                }
                return done(json::object());
            }
            const std::uint32_t line_id = args.value("line_id", 0U);
            const core::LyricLineModel* line = bus_.model().find_lyric_line(line_id);
            if (line == nullptr) {
                return refuse("there is no lyrics line " + std::to_string(line_id) +
                              " (`lyrics` in baccan://project/summary lists them)");
            }
            if (tool_name == "lyrics_line_update") {
                const bool changed = bus_.update_lyric_line(line_id, args.value("start_beat", line->start_beat),
                                                            args.value("length_beats", line->length_beats),
                                                            args.value("text", std::string{}));
                return done({{"changed", changed}});
            }
            if (tool_name == "lyrics_line_delete") {
                (void)bus_.delete_lyric_line(line_id);
                return done(json::object());
            }
        }

        if (tool_name == "settings_set") {
            // Settings include the folders plugins are loaded from: whoever can change them can run
            // code. Over HTTP any local user can connect, so it is refused there.
            if (over_http) {
                return make_jsonrpc_result(id, make_tool_response(
                    {{"error", "Settings cannot be changed over HTTP: use the app, the local socket or stdio"}},
                    true)).dump();
            }
            if (!settings_setter_) {
                return make_jsonrpc_result(id, make_tool_response(
                    {{"error", "Settings are not available in this mode (headless)"}}, true)).dump();
            }
            json patch = json::object();
            if (args.contains("patch") && args["patch"].is_object()) {
                patch = args["patch"];
            } else if (args.contains("path") && args["path"].is_string() &&
                       args.contains("value")) {
                // "a.b.c" → {"a":{"b":{"c":value}}}
                const std::string path = args["path"].get<std::string>();
                json* node = &patch;
                std::size_t start = 0;
                while (true) {
                    const std::size_t dot = path.find('.', start);
                    const std::string key = path.substr(start, dot - start);
                    if (dot == std::string::npos) {
                        (*node)[key] = args["value"];
                        break;
                    }
                    node = &(*node)[key];
                    start = dot + 1;
                }
            } else {
                return make_jsonrpc_result(id, make_tool_response(
                    {{"error", "Provide `patch` or `path` + `value`"}}, true)).dump();
            }
            if (patch.is_object() && patch.contains("window")) {
                return make_jsonrpc_result(id, make_tool_response(
                    {{"ok", false},
                     {"error", "window is the main window's size and state as the application last saw it: it "
                               "writes it itself and restores it at the next start (read it in baccan://window). "
                               "Layouts are saved and loaded with the layout_* tools"}},
                    true)).dump();
            }
            json clamped = json::array();
            if (settings_getter_) {
                const json current = json::parse(settings_getter_(), nullptr, false);
                std::string why = unknown_setting(current, patch, {});
                // A getter that shows nothing (no settings to compare with) leaves the checks to the setter.
                if (why.empty() && current.is_object() && !current.empty()) {
                    why = mistyped_setting(current, patch, {});
                    if (why.empty()) {
                        const auto next = core::apply_settings_patch(core::settings_from_json(current.dump()),
                                                                     patch.dump());
                        if (next.has_value()) {
                            why = unkept_setting(json::parse(core::to_json(*next), nullptr, false), patch, {},
                                                 clamped);
                        }
                    }
                }
                if (!why.empty()) {
                    return make_jsonrpc_result(id, make_tool_response({{"ok", false}, {"error", why}}, true)).dump();
                }
            }
            std::string err;
            const bool ok = settings_setter_(patch.dump(), err);
            json out{{"ok", ok}};
            if (ok && !clamped.empty()) {
                out["clamped"] = std::move(clamped);
            }
            if (!ok) {
                out["error"] = err;
            } else if (settings_getter_) {
                json cur = json::parse(settings_getter_(), nullptr, false);
                if (!cur.is_discarded()) {
                    out["settings"] = std::move(cur);
                }
            }
            return make_jsonrpc_result(id, make_tool_response(out, !ok)).dump();
        }

        if (tool_name == "project_import_flp") {
            const std::string path = args.value("path", std::string{});
            core::FlpImportOptions opts;
            if (args.contains("sample_dirs") && args["sample_dirs"].is_array()) {
                for (const auto& d : args["sample_dirs"]) {
                    if (d.is_string()) {
                        opts.sample_search_dirs.emplace_back(d.get<std::string>());
                    }
                }
            }
            core::FlpImportReport report;
            std::string err;
            auto imported = core::import_flp_file(path, opts, &report, &err);
            if (!imported.has_value()) {
                return make_jsonrpc_result(id, make_tool_response({{"error", err}}, true)).dump();
            }
            const bool ok = bus_.execute(
                "Import FL Studio Project '" + std::filesystem::path(path).filename().string() + "'",
                [&imported](core::ProjectModel& proj) {
                    proj = std::move(*imported);
                    return true;
                });
            return make_jsonrpc_result(id, make_tool_response({
                {"ok", ok},
                {"fl_version", report.fl_version},
                {"bpm", report.bpm},
                {"instrument_tracks", report.instrument_tracks},
                {"audio_tracks", report.audio_tracks},
                {"midi_clips", report.midi_clips},
                {"audio_clips", report.audio_clips},
                {"notes", report.notes},
                {"mappings", report.mappings},
                {"missing_samples", report.missing_samples},
                {"warnings", report.warnings},
                {"report", core::format_flp_import_report(report)},
            }, !ok)).dump();
        }

        if (tool_name == "clip_delete") {
            const bool ok = bus_.delete_clip(args.value("track_id", 0U), args.value("clip_id", 0U));
            return make_jsonrpc_result(id, make_tool_response({{"ok", ok}}, !ok)).dump();
        }

        // ---- M22 editing tools ---------------------------------------------------------------
        if (tool_name == "clip_set_tempo") { // D-022
            const auto fail_tempo = [&](const std::string& why) {
                return make_jsonrpc_result(id, make_tool_response({{"ok", false}, {"error", why}}, true)).dump();
            };
            const auto integer_of = [](const json& j, const char* key) -> std::uint32_t {
                const auto it = j.find(key);
                return it != j.end() && it->is_number_unsigned() ? it->get<std::uint32_t>() : 0U;
            };
            std::vector<core::CommandBus::ClipRef> refs;
            if (const auto it = args.find("clips"); it != args.end() && it->is_array()) {
                for (const json& r : *it) {
                    if (!r.is_object()) {
                        return fail_tempo("clips must be a list of {track_id, clip_id}");
                    }
                    refs.push_back({integer_of(r, "track_id"), integer_of(r, "clip_id"), 0.0});
                }
            } else if (args.contains("clip_id")) {
                refs.push_back({integer_of(args, "track_id"), integer_of(args, "clip_id"), 0.0});
            }
            if (refs.empty()) {
                return fail_tempo("Give track_id and clip_id, or clips");
            }
            for (const auto& r : refs) {
                const core::TrackModel* track = bus_.model().find_track(r.track_id);
                const core::ClipModel* clip = bus_.model().find_clip(r.track_id, r.clip_id);
                if (track == nullptr || clip == nullptr || clip->kind != core::ClipKind::Audio) {
                    return fail_tempo("No audio clip " + std::to_string(r.clip_id) + " on track " +
                                      std::to_string(r.track_id));
                }
                if (track->frozen) {
                    return fail_tempo("Track " + std::to_string(r.track_id) + " is frozen: unfreeze it first");
                }
            }
            core::ClipTempoChange change;
            for (const char* key : {"follow_tempo", "preserve_pitch"}) {
                if (const auto it = args.find(key); it != args.end()) {
                    if (!it->is_boolean()) {
                        return fail_tempo(std::string(key) + " must be true or false");
                    }
                    (std::string_view(key) == "follow_tempo" ? change.follow_tempo : change.preserve_pitch) =
                        it->get<bool>();
                }
            }
            if (const auto it = args.find("source_bpm"); it != args.end()) {
                if (!it->is_number() || !(it->get<double>() >= core::kMinTempoBpm) ||
                    !(it->get<double>() <= core::kMaxTempoBpm)) {
                    return fail_tempo("source_bpm must be a number between 20 and 999");
                }
                change.source_bpm = it->get<double>();
            }
            if (change.empty()) {
                return fail_tempo("Give follow_tempo, preserve_pitch or source_bpm");
            }
            const int changed = bus_.set_clips_tempo(refs, change);
            json list = json::array();
            for (const auto& r : refs) {
                if (const core::ClipModel* clip = bus_.model().find_clip(r.track_id, r.clip_id)) {
                    json c{{"track_id", r.track_id}, {"clip_id", r.clip_id},
                           {"preserve_pitch", clip->preserve_pitch},
                           {"source_offset_beats", clip->source_offset_beats},
                           {"length_beats", clip->length_beats}};
                    add_clip_tempo(c, *clip, r.track_id, engine_.graph().stretch_service());
                    list.push_back(std::move(c));
                }
            }
            return make_jsonrpc_result(id, make_tool_response(
                {{"ok", true}, {"changed", changed}, {"clips", std::move(list)}})).dump();
        }

        if (tool_name == "clip_split") {
            const auto beat = args.find("at_beat");
            if (beat == args.end() || !beat->is_number()) {
                return make_jsonrpc_result(id, make_tool_response({
                    {"ok", false}, {"new_clip_id", 0},
                    {"error", "at_beat is required: the beat of the timeline to cut at"}}, true)).dump();
            }
            const std::uint32_t split_track = args.value("track_id", 0U);
            const std::uint32_t split_id = args.value("clip_id", 0U);
            const std::uint32_t right = bus_.split_clip(split_track, split_id, beat->get<double>());
            json reply = {{"ok", right != 0U}, {"new_clip_id", right}};
            if (right == 0U) {
                reply["error"] = split_refusal(bus_.model(), split_track, split_id, beat->get<double>());
            }
            return make_jsonrpc_result(id, make_tool_response(reply, right == 0U)).dump();
        }
        if (tool_name == "clip_save_sample") {
            const auto fail_sample = [&](const std::string& why) {
                return make_jsonrpc_result(id, make_tool_response({{"ok", false}, {"error", why}}, true)).dump();
            };
            const core::ClipModel* clip =
                bus_.model().find_clip(args.value("track_id", 0U), args.value("clip_id", 0U));
            if (clip == nullptr) {
                return fail_sample("No such clip");
            }
            // Save what the clip plays, pitch edits included.
            const auto heard = audio::tuned_clip(*clip, bus_.model().transport.tempo_map());
            if (!heard.has_value()) {
                return fail_sample("Cannot render the pitch edits of the clip");
            }
            const auto sample = core::render_clip_sample(*heard, bus_.model().transport);
            if (sample == nullptr) {
                return fail_sample("The clip has no audio to save (MIDI clips: bounce the track first)");
            }
            std::string name = args.value("name", std::string{});
            if (name.empty()) {
                name = clip->name;
            }
            std::string error;
            const auto file = core::save_sample(
                *sample, sample_dir_ ? sample_dir_() : core::default_sample_dir(), name, &error);
            if (file.empty()) {
                return fail_sample(error);
            }
            if (sample_saved_) {
                sample_saved_();
            }
            return make_jsonrpc_result(id, make_tool_response({{"ok", true}, {"path", file.string()}})).dump();
        }
        if (tool_name == "clip_merge") {
            std::vector<std::uint32_t> ids;
            if (args.contains("clip_ids") && args["clip_ids"].is_array()) {
                for (const auto& v : args["clip_ids"]) {
                    ids.push_back(v.get<std::uint32_t>());
                }
            }
            const std::uint32_t merged = bus_.merge_clips(args.value("track_id", 0U), ids);
            return make_jsonrpc_result(id, make_tool_response({{"ok", merged != 0U}, {"clip_id", merged}},
                                                              merged == 0U)).dump();
        }
        if (tool_name == "track_merge_clips") {
            const int removed = bus_.merge_track_clips(args.value("track_id", 0U));
            return make_jsonrpc_result(id, make_tool_response({{"ok", removed > 0}, {"merged_away", removed}},
                                                              removed == 0)).dump();
        }
        if (tool_name == "clip_duplicate" || tool_name == "clip_paste") {
            std::vector<core::CommandBus::ClipRef> refs;
            if (args.contains("clips") && args["clips"].is_array()) {
                for (const auto& c : args["clips"]) {
                    if (c.is_object()) {
                        refs.push_back({c.value("track_id", 0U), c.value("clip_id", 0U), 0.0});
                    }
                }
            }
            // Every clip asked for, or none: a missing one, or one that does not fit the destination, is not
            // skipped in silence.
            const std::uint32_t destination = tool_name == "clip_paste" ? args.value("target_track_id", 0U) : 0U;
            for (const auto& r : refs) {
                const core::ClipModel* src = bus_.model().find_clip(r.track_id, r.clip_id);
                const core::TrackModel* into =
                    bus_.model().find_track(destination != 0U ? destination : r.track_id);
                std::string why;
                if (src == nullptr || into == nullptr) {
                    why = explain_refusal(tool_name, args, bus_);
                } else if (into->frozen) {
                    why = "track " + std::to_string(into->track_id) + " is frozen: unfreeze it first (track_unfreeze)";
                } else if (into->kind != (src->kind == core::ClipKind::Midi ? core::TrackCategory::Instrument
                                                                             : core::TrackCategory::Audio)) {
                    why = "clip " + std::to_string(r.clip_id) + " cannot go to track " +
                          std::to_string(into->track_id) +
                          ": MIDI clips go on instrument tracks, audio clips on audio tracks";
                }
                if (!why.empty()) {
                    return make_jsonrpc_result(id, make_tool_response({{"ok", false}, {"error", why}}, true)).dump();
                }
            }
            std::vector<core::CommandBus::ClipRef> made;
            if (tool_name == "clip_duplicate") {
                made = bus_.duplicate_clips(refs, args.value("offset_beats", 0.0));
            } else {
                std::vector<core::CommandBus::PasteItem> items;
                for (const auto& r : refs) {
                    if (const core::ClipModel* src = bus_.model().find_clip(r.track_id, r.clip_id)) {
                        items.push_back({r.track_id, *src});
                    }
                }
                made = bus_.paste_clips(items, args.value("at_beat", 0.0), args.value("target_track_id", 0U));
            }
            json out = json::array();
            for (const auto& m : made) {
                out.push_back({{"track_id", m.track_id}, {"clip_id", m.clip_id}, {"start_beat", m.start_beat}});
            }
            return make_jsonrpc_result(id, make_tool_response({{"ok", !made.empty()}, {"clips", out}}, made.empty())).dump();
        }
        if (tool_name == "clip_set_muted") {
            std::vector<core::CommandBus::ClipRef> refs;
            const auto list = args.find("clips");
            const auto flag = args.find("muted");
            bool valid = list != args.end() && list->is_array() && !list->empty() && flag != args.end() &&
                         flag->is_boolean();
            if (valid) {
                for (const json& r : *list) {
                    const std::uint32_t track = r.is_object() ? r.value("track_id", 0U) : 0U;
                    const std::uint32_t clip = r.is_object() ? r.value("clip_id", 0U) : 0U;
                    valid = valid && bus_.model().find_clip(track, clip) != nullptr;
                    refs.push_back({track, clip, 0.0});
                }
            }
            if (!valid) {
                return make_jsonrpc_result(id, make_tool_response(
                    {{"ok", false}, {"error", "Give clips (existing {track_id, clip_id}) and muted (true or false)"}},
                    true)).dump();
            }
            for (const auto& r : refs) {
                if (bus_.model().find_track(r.track_id)->frozen) {
                    return make_jsonrpc_result(id, make_tool_response(
                        {{"ok", false},
                         {"error", "track " + std::to_string(r.track_id) +
                                       " is frozen: unfreeze it first (track_unfreeze)"}},
                        true)).dump();
                }
            }
            const std::size_t changed = bus_.set_clips_muted(refs, flag->get<bool>());
            return make_jsonrpc_result(id, make_tool_response({{"ok", true}, {"changed", changed}})).dump();
        }
        if (tool_name == "clip_rename") {
            const bool ok = bus_.rename_clip(args.value("track_id", 0U), args.value("clip_id", 0U),
                                             args.value("name", std::string{}));
            return make_jsonrpc_result(id, make_tool_response({{"ok", ok}}, !ok)).dump();
        }
        if (tool_name == "clip_trim_start") {
            const auto refuse = [&](const std::string& why) {
                return make_jsonrpc_result(id, make_tool_response({{"ok", false}, {"error", why}}, true)).dump();
            };
            const std::uint32_t track_id = args.value("track_id", 0U);
            const std::uint32_t clip_id = args.value("clip_id", 0U);
            const double wanted = args.value("new_start_beat", 0.0);
            const core::ClipModel* c = bus_.model().find_clip(track_id, clip_id);
            if (wanted < 0.0) {
                return refuse("new_start_beat must be 0 or more");
            }
            if (c != nullptr && wanted >= c->start_beat + c->length_beats - 0.0625) {
                return refuse("new_start_beat is at or past the clip's end (beat " +
                              json(c->start_beat + c->length_beats).dump() + "): nothing would be left of it");
            }
            const bool earlier = c != nullptr && wanted < c->start_beat - 1e-9;
            const bool frozen = c != nullptr && bus_.model().find_track(track_id)->frozen;
            const bool ok = bus_.trim_clip_start(track_id, clip_id, wanted);
            if (!ok && earlier && !frozen) {
                return refuse("the clip cannot start earlier: its audio begins where the clip does now");
            }
            json reply{{"ok", ok}};
            if (const core::ClipModel* now = bus_.model().find_clip(track_id, clip_id); ok && now != nullptr) {
                reply["start_beat"] = now->start_beat;
                if (std::fabs(now->start_beat - wanted) > 1e-9) { // the audio does not reach further back
                    reply["clamped"] = json::array(
                        {{{"argument", "new_start_beat"}, {"requested", wanted}, {"applied", now->start_beat}}});
                }
            }
            return make_jsonrpc_result(id, make_tool_response(std::move(reply), !ok)).dump();
        }

        if (tool_name == "clip_set_audio_params") {
            const core::ClipModel* c = bus_.model().find_clip(args.value("track_id", 0U), args.value("clip_id", 0U));
            const bool ok = c != nullptr &&
                bus_.set_clip_audio_params(args.value("track_id", 0U), args.value("clip_id", 0U),
                                           args.value("gain_db", c->gain_db),
                                           args.value("fade_in_beats", c->fade_in_beats),
                                           args.value("fade_out_beats", c->fade_out_beats));
            return make_jsonrpc_result(id, make_tool_response({{"ok", ok}}, !ok)).dump();
        }
        if (tool_name == "midi_quantize") {
            const auto refuse = [&](const std::string& why) {
                return make_jsonrpc_result(id, make_tool_response({{"ok", false}, {"error", why}}, true)).dump();
            };
            const std::uint32_t q_track = args.value("track_id", 0U);
            const std::uint32_t q_clip = args.value("clip_id", 0U);
            const core::ClipModel* q = bus_.model().find_clip(q_track, q_clip);
            if (q == nullptr) {
                return refuse(explain_refusal(tool_name, args, bus_));
            }
            if (q->kind != core::ClipKind::Midi) {
                return refuse("clip " + std::to_string(q_clip) + " is audio: only MIDI notes can be quantized");
            }
            if (bus_.model().find_track(q_track)->frozen) {
                return refuse("track " + std::to_string(q_track) + " is frozen: unfreeze it first (track_unfreeze)");
            }
            const double grid = args.value("grid_beats", 0.25);
            const double strength = args.value("strength", 1.0);
            if (!(grid > 1e-6)) {
                return refuse("grid_beats must be above 0");
            }
            if (strength < 0.0 || strength > 1.0) {
                return refuse("strength must be from 0 to 1");
            }
            std::vector<std::uint32_t> note_ids;
            if (const auto list = args.find("note_ids"); list != args.end()) {
                if (!list->is_array() || list->empty()) {
                    return refuse("note_ids is a list of note ids (omit it to quantize every note)");
                }
                for (const auto& n : *list) {
                    if (!n.is_number_unsigned() || std::ranges::none_of(q->notes, [&](const core::MidiNote& note) {
                            return note.note_id == n.get<std::uint32_t>();
                        })) {
                        return refuse("the clip has no note " + n.dump() + " (baccan://tracks/{id} lists the notes)");
                    }
                    note_ids.push_back(n.get<std::uint32_t>());
                }
            }
            // "changed" is false when every note was already on the grid.
            const bool changed =
                bus_.quantize_notes(q_track, q_clip, note_ids, grid, static_cast<float>(strength));
            return make_jsonrpc_result(id, make_tool_response({{"ok", true}, {"changed", changed}})).dump();
        }

        if (tool_name == "midi_set_controller") {
            std::vector<std::pair<double, float>> pts;
            if (args.contains("points") && args["points"].is_array()) {
                for (const auto& item : args["points"]) {
                    if (item.is_object() && item.contains("beat") && item.contains("value")) {
                        pts.emplace_back(item["beat"].get<double>(), item["value"].get<float>());
                    }
                }
            }
            const std::string ctl_kind = args.value("kind", std::string{"cc"});
            const bool ok = bus_.set_controller_lane(
                args.value("track_id", 0U), args.value("clip_id", 0U),
                ctl_kind == "pitch_bend"         ? core::ControllerKind::PitchBend
                : ctl_kind == "channel_pressure" ? core::ControllerKind::ChannelPressure
                                                 : core::ControllerKind::CC,
                static_cast<std::uint8_t>(std::clamp(args.value("number", 1), 0, 127)), pts);
            return make_jsonrpc_result(id, make_tool_response({{"ok", ok}, {"points", pts.size()}}, !ok)).dump();
        }
        if (tool_name == "midi_set_glide") {
            const std::uint32_t g_track = args.value("track_id", 0U);
            const std::uint32_t g_clip = args.value("clip_id", 0U);
            std::vector<core::MidiNote> updated;
            if (const core::ClipModel* gc = bus_.model().find_clip(g_track, g_clip);
                gc != nullptr && gc->kind == core::ClipKind::Midi && args.contains("note_ids") &&
                args["note_ids"].is_array()) {
                for (const auto& v : args["note_ids"]) {
                    const auto nid = v.get<std::uint32_t>();
                    for (const core::MidiNote& n : gc->notes) {
                        if (n.note_id == nid) {
                            core::MidiNote u = n;
                            u.bend_start = args.value("bend_start", n.bend_start);
                            u.bend_end = args.value("bend_end", n.bend_end);
                            updated.push_back(u);
                        }
                    }
                }
            }
            const bool ok = !updated.empty() &&
                            bus_.update_midi_notes(g_track, g_clip, updated, false, "Glide Notes");
            return make_jsonrpc_result(id, make_tool_response({{"ok", ok}, {"notes", updated.size()}}, !ok)).dump();
        }
        if (tool_name == "automation_record_mode") {
            if (automation_recorder_ == nullptr) {
                return make_jsonrpc_result(id, make_tool_response({{"error", "Automation recording is not available"}}, true)).dump();
            }
            const std::string mode = args.value("mode", std::string{"off"});
            automation_recorder_->set_mode(mode == "write"   ? audio::AutomationRecordMode::Write
                                           : mode == "touch" ? audio::AutomationRecordMode::Touch
                                                             : audio::AutomationRecordMode::Off);
            return make_jsonrpc_result(id, make_tool_response({{"ok", true}, {"mode", mode}})).dump();
        }
        if (tool_name == "midi_learn_set" || tool_name == "midi_learn_start") {
            core::AutomationTargetKind kind = core::AutomationTargetKind::StripGain;
            int slot = -1;
            std::uint32_t param = 0U;
            if (const auto err = resolve_param_target(args, args.value("target", std::string{"gain_db"}), kind, slot, param);
                err.has_value()) {
                return make_jsonrpc_result(id, make_tool_response({{"error", *err}}, true)).dump();
            }
            const std::uint32_t tid = args.value("track_id", 0U);
            if (tool_name == "midi_learn_start") {
                if (midi_learn_ == nullptr) {
                    return make_jsonrpc_result(id, make_tool_response({{"error", "MIDI learn is not available"}}, true)).dump();
                }
                midi_learn_->start_learning({kind, tid, slot, param});
                return make_jsonrpc_result(id, make_tool_response({{"ok", true}, {"learning", true}})).dump();
            }
            const std::uint32_t mid = bus_.add_midi_mapping(
                static_cast<std::uint8_t>(std::clamp(args.value("cc", 0), 0, 127)), std::clamp(args.value("channel", -1), -1, 15),
                kind, tid, slot, param);
            return make_jsonrpc_result(id, make_tool_response({{"ok", mid != 0U}, {"mapping_id", mid}}, mid == 0U)).dump();
        }
        if (tool_name == "midi_learn_cancel") {
            if (midi_learn_ != nullptr) {
                midi_learn_->cancel_learning();
            }
            return make_jsonrpc_result(id, make_tool_response({{"ok", true}})).dump();
        }
        if (tool_name == "midi_learn_remove") {
            const bool ok = args.contains("mapping_id") ? bus_.remove_midi_mapping(args.value("mapping_id", 0U))
                                                        : bus_.clear_midi_mappings();
            return make_jsonrpc_result(id, make_tool_response({{"ok", ok}}, !ok)).dump();
        }
        if (tool_name == "midi_inject_cc") {
            if (midi_learn_ == nullptr) {
                return make_jsonrpc_result(id, make_tool_response({{"error", "MIDI learn is not available"}}, true)).dump();
            }
            midi_learn_->inject_cc(static_cast<std::uint8_t>(std::clamp(args.value("channel", 0), 0, 15)),
                                   static_cast<std::uint8_t>(std::clamp(args.value("cc", 0), 0, 127)),
                                   static_cast<std::uint8_t>(std::clamp(args.value("value", 0), 0, 127)));
            return make_jsonrpc_result(id, make_tool_response({{"ok", true}})).dump();
        }
        if (tool_name == "midi_import") {
            const std::string path = args.value("path", std::string{});
            std::ifstream in(path, std::ios::binary);
            if (!in) {
                return make_jsonrpc_result(id, make_tool_response({{"error", "Cannot open " + path}}, true)).dump();
            }
            const std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            std::string error;
            const auto file = core::parse_midi_file(bytes, &error);
            if (!file.has_value()) {
                return make_jsonrpc_result(id, make_tool_response({{"error", error}}, true)).dump();
            }
            const auto tracks = bus_.import_midi(core::midi_file_to_import(*file), args.value("replace_tempo", true));
            return make_jsonrpc_result(id, make_tool_response({{"ok", !tracks.empty()}, {"track_ids", tracks}},
                                                              tracks.empty())).dump();
        }
        if (tool_name == "midi_export") {
            const std::string path = args.value("path", std::string{});
            // Only MIDI files: the tool must not be a way to overwrite any file (track names end up
            // in it).
            std::string extension = std::filesystem::path(path).extension().string();
            std::ranges::transform(extension, extension.begin(),
                                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (extension != ".mid" && extension != ".midi") {
                return make_jsonrpc_result(id, make_tool_response(
                    {{"ok", false}, {"error", "path must end in .mid or .midi"}}, true)).dump();
            }
            const auto bytes = core::write_midi_file(core::project_to_midi_file(bus_.model()));
            std::ofstream out(path, std::ios::binary);
            const bool ok = out.good() &&
                            out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())).good();
            return make_jsonrpc_result(id, make_tool_response({{"ok", ok}, {"path", path}, {"bytes", bytes.size()}}, !ok)).dump();
        }
        if (tool_name == "tempo_set_point") {
            const bool ok = bus_.set_tempo_point(args.value("beat", 0.0), args.value("bpm", 120.0),
                                                 args.value("ramp", false));
            return make_jsonrpc_result(id, make_tool_response({{"ok", ok}}, !ok)).dump();
        }
        if (tool_name == "tempo_delete_point") {
            const bool ok = bus_.delete_tempo_point(args.value("beat", 0.0));
            return make_jsonrpc_result(id, make_tool_response({{"ok", ok}}, !ok)).dump();
        }
        if (tool_name == "tempo_move_point") {
            const bool ok = bus_.move_tempo_point(args.value("from_beat", 0.0), args.value("to_beat", 0.0));
            return make_jsonrpc_result(id, make_tool_response({{"ok", ok}}, !ok)).dump();
        }
        if (tool_name == "signature_set") {
            const bool ok = bus_.set_signature_point(
                args.value("beat", 0.0), static_cast<std::uint8_t>(std::clamp(args.value("numerator", 4), 1, 255)),
                static_cast<std::uint8_t>(std::clamp(args.value("denominator", 4), 1, 255)));
            return make_jsonrpc_result(id, make_tool_response({{"ok", ok}}, !ok)).dump();
        }
        if (tool_name == "signature_delete") {
            const bool ok = bus_.delete_signature_point(args.value("beat", 0.0));
            return make_jsonrpc_result(id, make_tool_response({{"ok", ok}}, !ok)).dump();
        }
        if (tool_name == "loudness_reset") {
            engine_.master_analysis().reset_loudness();
            return make_jsonrpc_result(id, make_tool_response({{"ok", true}})).dump();
        }
        if (tool_name == "track_freeze" || tool_name == "track_bounce") {
            const std::filesystem::path dir =
                recordings_dir_ ? recordings_dir_() : core::config_dir() / "recordings";
            const auto sr = static_cast<std::uint32_t>(std::max(8000.0, engine_.transport().sample_rate()));
            const std::uint32_t tid = args.value("track_id", 0U);
            const double tail = std::max(0.0, args.value("tail_beats", 4.0));
            if (tool_name == "track_freeze") {
                const bool ok = audio::freeze_track(bus_, tid, dir, sr, tail);
                return make_jsonrpc_result(id, make_tool_response({{"ok", ok}, {"track_id", tid}}, !ok)).dump();
            }
            std::vector<std::uint32_t> clip_ids;
            if (const auto it = args.find("clip_ids"); it != args.end()) {
                const auto valid = [](const json& v) { return v.is_number_unsigned(); };
                if (!it->is_array() || it->empty() || !std::all_of(it->begin(), it->end(), valid)) {
                    return make_jsonrpc_result(id, make_tool_response(
                        {{"ok", false}, {"error", "clip_ids must be a non-empty list of clip ids"}}, true)).dump();
                }
                for (const json& v : *it) {
                    clip_ids.push_back(v.get<std::uint32_t>());
                }
            }
            const std::uint32_t copy = audio::bounce_track(bus_, tid, dir, sr, tail, clip_ids);
            return make_jsonrpc_result(id, make_tool_response({{"ok", copy != 0U}, {"new_track_id", copy}},
                                                              copy == 0U)).dump();
        }
        if (tool_name == "track_unfreeze") {
            const bool ok = bus_.unfreeze_track(args.value("track_id", 0U));
            return make_jsonrpc_result(id, make_tool_response({{"ok", ok}}, !ok)).dump();
        }
        if (tool_name == "export_stems") {
            audio::StemOptions opt;
            opt.sample_rate = args.value("sample_rate", 48000U);
            const std::string fmt = args.value("format", std::string{"wav24"});
            if (fmt == "wav16") { opt.format = core::AudioExportFormat::Wav16; }
            else if (fmt == "wav24") { opt.format = core::AudioExportFormat::Wav24; }
            else if (fmt == "float32") { opt.format = core::AudioExportFormat::WavFloat32; }
            else if (fmt == "flac") { opt.format = core::AudioExportFormat::Flac; }
            else if (fmt == "ogg") { opt.format = core::AudioExportFormat::OggVorbis; }
            else if (fmt == "opus") { opt.format = core::AudioExportFormat::Opus; }
            else if (fmt == "mp3") { opt.format = core::AudioExportFormat::Mp3; }
            else if (fmt == "aac") { opt.format = core::AudioExportFormat::Aac; }
            else {
                return make_jsonrpc_result(id, make_tool_response({{"error", "Unknown format: " + fmt}}, true)).dump();
            }
            opt.include_master = args.value("include_master", true);
            opt.include_groups = args.value("include_groups", true);
            opt.include_aux = args.value("include_aux", true);
            const std::filesystem::path dir = args.contains("directory") && args["directory"].is_string()
                ? std::filesystem::path(args["directory"].get<std::string>())
                : (recordings_dir_ ? recordings_dir_() : core::config_dir() / "recordings") / "Stems";
            auto project = std::make_shared<const core::ProjectModel>(bus_.model());
            auto write_stems = [project, dir, opt]() {
                const auto files = audio::export_stems(*project, dir, opt);
                json names = json::array();
                for (const auto& f : files) {
                    names.push_back(f.string());
                }
                json reply{{"ok", !files.empty()}, {"directory", dir.string()}, {"files", std::move(names)}};
                if (files.empty()) {
                    reply["error"] = "the folder cannot be created or written, or the format is not available";
                }
                return std::pair{reply, files.empty()};
            };
            // Off the UI thread when only Baccan's own devices play (docs/ACTIVITY.md).
            if (hand_off_tool_work([this, &id]() { return defer_reply(id); }, background_, after_frame_,
                                   audio::renders_off_main_thread(*project),
                                   {"export_stems", "Exporting stems", dir.filename().string()}, write_stems)) {
                return {}; // answered through a ToolFinisher
            }
            const auto [reply, failed] = write_stems();
            return make_jsonrpc_result(id, make_tool_response(reply, failed)).dump();
        }
        if (tool_name == "track_set_output") {
            const std::uint32_t tid = args.value("track_id", 0U);
            const std::uint32_t out = args.value("output_track_id", 0U);
            const bool ok = bus_.set_track_output(tid, out);
            return make_jsonrpc_result(id, make_tool_response({{"ok", ok}, {"track_id", tid},
                                                               {"output_track_id", out}}, !ok)).dump();
        }
        if (tool_name == "track_group") {
            std::vector<std::uint32_t> ids;
            if (args.contains("track_ids") && args["track_ids"].is_array()) {
                for (const auto& v : args["track_ids"]) {
                    if (v.is_number_unsigned()) {
                        ids.push_back(v.get<std::uint32_t>());
                    }
                }
            }
            const std::uint32_t gid = bus_.group_tracks(ids, args.value("name", std::string{"Group"}));
            return make_jsonrpc_result(id, make_tool_response({{"ok", gid != 0U}, {"group_track_id", gid}},
                                                              gid == 0U)).dump();
        }
        if (tool_name == "track_move") {
            const auto to = args.find("to_index");
            if (to == args.end() || !to->is_number_unsigned()) {
                return make_jsonrpc_result(id, make_tool_response({
                    {"ok", false},
                    {"error", "to_index is required: a whole number, 0 = the first place among the track's kind "
                              "(source or aux)"}}, true)).dump();
            }
            const std::uint32_t moved = args.value("track_id", 0U);
            const auto wanted = to->get<std::size_t>();
            const bool ok = bus_.move_track(moved, wanted);
            const auto place = list_place(bus_.model(), moved);
            json reply = {{"ok", ok}};
            if (!ok || !place.has_value()) {
                reply["error"] = move_refusal(bus_.model(), moved, wanted);
            } else {
                reply["track_id"] = moved;
                reply["index"] = place->index;
                if (wanted != place->index) {
                    reply["clamped"] = json::array({{{"argument", "to_index"},
                                                     {"requested", wanted},
                                                     {"applied", place->index},
                                                     {"min", 0},
                                                     {"max", place->count - 1}}});
                }
            }
            return make_jsonrpc_result(id, make_tool_response(reply, !ok)).dump();
        }
        if (tool_name == "track_duplicate") {
            const std::uint32_t track_to_copy = args.value("track_id", 0U);
            const std::uint32_t copy = bus_.duplicate_track(track_to_copy, engine_.graph().capture_track_plugin_states(track_to_copy));
            return make_jsonrpc_result(id, make_tool_response({{"ok", copy != 0U}, {"new_track_id", copy}}, copy == 0U)).dump();
        }
        if (tool_name == "track_set_color") {
            std::string color_error;
            const auto color = read_track_color(args, color_error);
            if (!color.has_value()) {
                return make_jsonrpc_result(
                    id, make_tool_response({{"ok", false}, {"error", color_error}}, true)).dump();
            }
            const std::uint32_t colored = args.value("track_id", 0U);
            const core::TrackModel* t = bus_.model().find_track(colored);
            // Setting the colour a track already has is not a failure.
            const bool ok = t != nullptr && (t->color_rgba == *color || bus_.set_track_color(colored, *color));
            json reply = {{"ok", ok}};
            if (ok) {
                reply["color_rgba"] = *color;
            } else {
                reply["error"] = "there is no track " + std::to_string(colored);
            }
            return make_jsonrpc_result(id, make_tool_response(reply, !ok)).dump();
        }

        if (tool_name == "track_rename") {
            const bool ok = bus_.rename_track(args.value("track_id", 0U),
                                              args.value("name", std::string{}));
            return make_jsonrpc_result(id, make_tool_response({{"ok", ok}}, !ok)).dump();
        }

        if (tool_name == "project_set_title") {
            const std::string title = args.value("title", std::string{});
            if (title.empty()) {
                return make_jsonrpc_result(id, make_tool_response({{"ok", false}, {"error", "title is empty"}},
                                                                  true)).dump();
            }
            const bool changed = bus_.set_project_title(title);
            return make_jsonrpc_result(id, make_tool_response({
                {"ok", true}, {"changed", changed}, {"title", bus_.model().title}})).dump();
        }

        if (tool_name == "project_save") {
            std::filesystem::path requested;
            if (args.contains("path") && args["path"].is_string()) {
                requested = args["path"].get<std::string>();
            }
            if (async_project_saver_) { // the application writes the file in the background
                if (ToolFinisher finish = defer_reply(id)) {
                    async_project_saver_(requested, [this, finish](bool done, const std::filesystem::path& file,
                                                                   const std::string& why) {
                        if (!done) {
                            finish({{"ok", false}, {"error", why}}, true);
                            return;
                        }
                        finish({{"ok", true}, {"path", file.string()}, {"title", bus_.model().title}}, false);
                    });
                    return {}; // answered through `finish`
                }
            }
            std::filesystem::path saved;
            std::string err;
            bool ok = false;
            if (project_saver_) {
                ok = project_saver_(requested, saved, err);
            } else if (requested.empty()) {
                err = "no current project file: pass `path`";
            } else {
                saved = std::filesystem::absolute(core::with_project_extension(requested));
                core::ProjectModel snapshot = bus_.model();
                engine_.graph().capture_plugin_states(snapshot);
                ok = core::save_project_file(snapshot, saved, &err);
                if (ok) {
                    saved_revision_ = bus_.revision();
                    saved_file_ = saved;
                }
            }
            if (!ok) {
                return make_jsonrpc_result(id, make_tool_response({{"ok", false}, {"error", err}}, true)).dump();
            }
            bus_.break_coalescing(); // a later change is its own undo step: undo comes back to what was saved
            return make_jsonrpc_result(id, make_tool_response({
                {"ok", true}, {"path", saved.string()}, {"title", bus_.model().title}})).dump();
        }

        if (tool_name == "track_remove") {
            const bool ok = bus_.remove_track(args.value("track_id", 0U));
            return make_jsonrpc_result(id, make_tool_response({{"ok", ok}}, !ok)).dump();
        }

        if (tool_name == "plugin_load") {
            const std::uint32_t track_id = args.value("track_id", 0U);
            const std::string slot_role  = args.value("slot_role", std::string{"instrument"});
            if (slot_role != "instrument" && slot_role != "insert_fx") {
                return make_jsonrpc_result(id, make_tool_response({
                    {"ok", false}, {"error", "slot_role must be \"instrument\" or \"insert_fx\""}}, true)).dump();
            }
            const auto refuse_load = [&](const std::string& why) {
                return make_jsonrpc_result(id, make_tool_response({{"ok", false}, {"error", why}}, true)).dump();
            };
            if (!args.contains("plugin_id") || !args["plugin_id"].is_string()) {
                return refuse_load("plugin_id is required (an empty string empties the slot)");
            }
            if (args.contains("replace") && !args["replace"].is_boolean()) {
                return refuse_load("replace must be true or false");
            }
            const bool replace = args.value("replace", false);
            const std::string plugin_id = args["plugin_id"].get<std::string>();
            // Checked here, not in the CommandBus: a project or an import must still open with
            // plugins that are not installed.
            if (!plugin_id.empty() && !is_known_plugin_id(plugin_id)) {
                const json ids = builtin_plugin_ids(slot_role == "instrument");
                std::string listed;
                for (const json& known : ids) {
                    listed += (listed.empty() ? "" : ", ") + known.get<std::string>();
                }
                return make_jsonrpc_result(id, make_tool_response({
                    {"ok", false},
                    {"error", "Unknown plugin_id " + shown(plugin_id) + ". Built-in ids for this slot: " + listed +
                                  " (installed CLAP / VST3 plugins: baccan://plugins/catalog)"},
                    {"valid_plugin_ids", ids}},
                    true)).dump();
            }

            const core::TrackModel* kind_of = bus_.model().find_track(track_id);
            const bool no_instrument_slot = // said by the load below, which knows the track
                slot_role == "instrument" &&
                (kind_of == nullptr || kind_of->kind != core::TrackCategory::Instrument);
            if (!plugin_id.empty() && !no_instrument_slot) {
                const bool instrument = slot_role == "instrument";
                const auto lists = [&plugin_id](const json& ids) {
                    return std::ranges::any_of(ids, [&](const json& known) { return known == plugin_id; });
                };
                const auto found = plugins::PluginScanner::global().find_descriptor(plugin_id);
                const bool fits = lists(builtin_plugin_ids(instrument)) ||
                                  (found.has_value() ? (instrument ? found->is_instrument : found->is_effect)
                                                     : !lists(builtin_plugin_ids(!instrument)));
                if (!fits) {
                    const json ids = builtin_plugin_ids(instrument);
                    std::string listed;
                    for (const json& known : ids) {
                        listed += (listed.empty() ? "" : ", ") + known.get<std::string>();
                    }
                    return make_jsonrpc_result(id, make_tool_response({
                        {"ok", false},
                        {"error", plugin_id + (instrument ? " is not an instrument" : " is not an effect") +
                                      ": it cannot go into this slot. Built-in ids for it: " + listed},
                        {"valid_plugin_ids", ids}},
                        true)).dump();
                }
            }

            // The effect slot: never one that holds something, unless the caller asks for that.
            int slot_index = -1;
            if (slot_role == "insert_fx") {
                constexpr auto kSlots = static_cast<std::int64_t>(core::TrackModel::kMaxInserts);
                if (const auto given = args.find("slot_index"); given != args.end()) {
                    if (!given->is_number_integer() || given->get<std::int64_t>() < 0 ||
                        given->get<std::int64_t>() >= kSlots) {
                        return refuse_load("slot_index must be a whole number, 0.." + std::to_string(kSlots - 1) +
                                           " (leave it out to use the first free slot)");
                    }
                    slot_index = given->get<int>();
                } else if (plugin_id.empty()) {
                    return refuse_load("slot_index is required to empty an effect slot");
                } else {
                    const std::vector<int> free = free_inserts(bus_.model(), track_id);
                    const bool exists = device_slot(bus_.model(), track_id, 0) != nullptr;
                    if (free.empty() && exists) {
                        return refuse_load(full_refusal(bus_.model(), track_id));
                    }
                    slot_index = free.empty() ? 0 : free.front(); // no such track: the load below says so
                }
            }
            std::optional<core::DeviceInstanceModel> held;
            if (const auto* slot = device_slot(bus_.model(), track_id, slot_index); slot != nullptr) {
                held = *slot;
            }
            const core::TrackModel* target = bus_.model().find_track(track_id);
            const bool frozen = target != nullptr && target->frozen;
            // A track holds one instrument, so loading one swaps it; effects are never swapped unasked.
            if (slot_role == "insert_fx" && held.has_value() && !plugin_id.empty() && !replace && !frozen) {
                return refuse_load(occupied_refusal(bus_.model(), track_id, slot_index, *held));
            }

            const bool ok = bus_.load_device(track_id, slot_index, plugin_id);
            std::uint32_t instance_id = 0U;
            if (ok) {
                if (const auto* slot = device_slot(bus_.model(), track_id, slot_index);
                    slot != nullptr && slot->has_value()) {
                    instance_id = (*slot)->instance_id;
                }
            }
            json reply = {
                {"ok", ok},
                {"track_id", track_id},
                {"slot_index", slot_index},
                {"plugin_id", plugin_id},
                {"instance_id", instance_id},
            };
            if (!ok) {
                reply["error"] = load_refusal(bus_.model(), track_id, slot_index);
            } else if (held.has_value()) {
                reply["replaced"] = {{"plugin_id", held->plugin_id}, {"instance_id", held->instance_id}};
            }
            return make_jsonrpc_result(id, make_tool_response(reply, !ok)).dump();
        }

        if (tool_name == "plugin_set_param") {
            std::string value_error;
            const bool by_text = args.contains("value_text");
            if (by_text == args.contains("normalized_value")) {
                return make_jsonrpc_result(id, make_tool_response({
                    {"ok", false},
                    {"error", "give normalized_value (0..1) or value_text (as the parameter shows it), one of them"}},
                    true)).dump();
            }
            float norm_val = 0.0F;
            json clamped = json::array();
            if (!by_text) {
                const auto checked =
                    normalized_value(args["normalized_value"], "normalized_value", kParamUnits, value_error);
                if (!checked.has_value()) {
                    return make_jsonrpc_result(
                        id, make_tool_response({{"ok", false}, {"error", value_error}}, true)).dump();
                }
                norm_val = *checked;
            }

            auto slot_opt = resolve_device_slot(bus_.model(), engine_.graph(), args);
            if (!slot_opt.has_value()) {
                return make_jsonrpc_result(
                    id, make_tool_response({{"error", "Plugin instance or track slot not found"}}, true)).dump();
            }

            const audio::AudioDevice* dev_ptr = ensure_slot_device(*slot_opt);
            std::optional<std::uint32_t> resolved_param_id;
            if (args.contains("param_id") && args["param_id"].is_number_unsigned()) {
                resolved_param_id = args["param_id"].get<std::uint32_t>();
            } else if (args.contains("param_name") && args["param_name"].is_string() &&
                       dev_ptr != nullptr) {
                resolved_param_id = resolve_param_id_by_name(
                    *dev_ptr, args["param_name"].get<std::string>());
            } else if (args.contains("param_id") && args["param_id"].is_string() &&
                       dev_ptr != nullptr) {
                resolved_param_id = resolve_param_id_by_name(
                    *dev_ptr, args["param_id"].get<std::string>());
            }

            if (!resolved_param_id.has_value()) {
                return make_jsonrpc_result(
                    id, make_tool_response({{"error", "Unknown param_id or param_name"}}, true)).dump();
            }
            const std::uint32_t param_id = *resolved_param_id;
            if (by_text) {
                const json& text = args["value_text"];
                std::optional<float> wanted;
                if (dev_ptr == nullptr || !text.is_string()) {
                    value_error = "value_text must be a string, for a plugin that is loaded";
                } else {
                    wanted = value_from_text(*dev_ptr, param_id, text.get<std::string>(), value_error, clamped);
                }
                if (!wanted.has_value()) {
                    return make_jsonrpc_result(
                        id, make_tool_response({{"ok", false}, {"error", value_error}}, true)).dump();
                }
                norm_val = *wanted;
            }

            const bool ok = bus_.set_device_param(
                slot_opt->track_id, slot_opt->slot_index, param_id, norm_val,
                args.value("merge", true)); // a run of changes to one parameter is one undo step
            std::string display_val;
            std::string param_name_str;
            if (ok) {
                if (slot_opt->device != nullptr) {
                    slot_opt->device->set_param_normalized(param_id, norm_val);
                }
                if (dev_ptr != nullptr && param_id < dev_ptr->param_count()) {
                    const auto pinfo = dev_ptr->param_info(param_id);
                    param_name_str = pinfo.name;
                    std::array<char, 64> fbuf{};
                    dev_ptr->format_param(param_id, norm_val, fbuf.data(), fbuf.size());
                    display_val = fbuf.data();
                }
                engine_.submit_command(audio::EngineCommand::make_device_param(
                    slot_opt->track_id,
                    static_cast<std::int8_t>(slot_opt->slot_index),
                    param_id,
                    norm_val));
            }
            json reply{
                {"ok", ok},
                {"instance_id", slot_opt->instance_id},
                {"track_id", slot_opt->track_id},
                {"slot_index", slot_opt->slot_index},
                {"param_id", param_id},
                {"param_name", param_name_str},
                {"normalized_value", norm_val},
                {"display", display_val},
            };
            if (!clamped.empty()) {
                reply["clamped"] = std::move(clamped);
            }
            return make_jsonrpc_result(id, make_tool_response(std::move(reply), !ok)).dump();
        }

        if (tool_name == "plugin_set_params_batch") {
            auto slot_opt = resolve_device_slot(bus_.model(), engine_.graph(), args);
            if (!slot_opt.has_value()) {
                return make_jsonrpc_result(
                    id, make_tool_response({{"error", "Plugin instance or track slot not found"}}, true)).dump();
            }
            const audio::AudioDevice* dev_ptr = ensure_slot_device(*slot_opt);
            if (dev_ptr == nullptr || !args.contains("params")) {
                return make_jsonrpc_result(
                    id, make_tool_response({{"error", "Missing params or device"}}, true)).dump();
            }

            std::vector<std::pair<std::uint32_t, float>> batch;
            std::string value_error;
            json clamped = json::array();
            const json& pjson = args["params"];
            const auto add = [&](const std::optional<std::uint32_t>& pid, const std::string& named, const json& value) {
                if (!pid.has_value() || *pid >= dev_ptr->param_count()) {
                    value_error = "unknown parameter " + named +
                                  " (baccan://plugins/{instance_id}/parameters lists them)";
                    return;
                }
                if (value.is_string()) { // as the parameter shows it
                    if (const auto v =
                            value_from_text(*dev_ptr, *pid, value.get<std::string>(), value_error, clamped)) {
                        batch.emplace_back(*pid, *v);
                    }
                    return;
                }
                if (const auto v = normalized_value(value, named, kParamUnits, value_error)) {
                    batch.emplace_back(*pid, *v);
                }
            };
            if (pjson.is_object()) {
                for (auto it = pjson.begin(); it != pjson.end() && value_error.empty(); ++it) {
                    auto pid = parse_u32(it.key());
                    if (!pid.has_value()) {
                        pid = resolve_param_id_by_name(*dev_ptr, it.key());
                    }
                    add(pid, it.key(), it.value());
                }
            } else if (pjson.is_array()) {
                for (const auto& item : pjson) {
                    if (!value_error.empty()) {
                        break;
                    }
                    const bool by_text = item.is_object() && item.contains("value_text");
                    if (!item.is_object() || (!by_text && !item.contains("normalized_value"))) {
                        value_error = "every entry needs param_id or param_name, and normalized_value or value_text";
                        break;
                    }
                    std::optional<std::uint32_t> pid;
                    std::string named = "(none)";
                    if (item.contains("param_id") && item["param_id"].is_number_unsigned()) {
                        pid = item["param_id"].get<std::uint32_t>();
                        named = std::to_string(*pid);
                    } else if (item.contains("param_name") && item["param_name"].is_string()) {
                        named = item["param_name"].get<std::string>();
                        pid = resolve_param_id_by_name(*dev_ptr, named);
                    }
                    add(pid, named, by_text ? item["value_text"] : item["normalized_value"]);
                }
            }

            if (!value_error.empty()) { // all or nothing
                return make_jsonrpc_result(
                    id, make_tool_response({{"ok", false}, {"error", value_error}}, true)).dump();
            }
            if (batch.empty()) {
                return make_jsonrpc_result(
                    id, make_tool_response({{"error", "No valid parameters in batch"}}, true)).dump();
            }

            const bool ok = bus_.set_device_params_batch(
                slot_opt->track_id, slot_opt->slot_index, batch, "MCP Batch Change Device Parameters");
            if (ok) {
                for (const auto& [pid, val] : batch) {
                    if (slot_opt->device != nullptr) {
                        slot_opt->device->set_param_normalized(pid, val);
                    }
                    engine_.submit_command(audio::EngineCommand::make_device_param(
                        slot_opt->track_id,
                        static_cast<std::int8_t>(slot_opt->slot_index),
                        pid,
                        val));
                }
            }
            json reply{
                {"ok", ok},
                {"instance_id", slot_opt->instance_id},
                {"track_id", slot_opt->track_id},
                {"slot_index", slot_opt->slot_index},
                {"updated_count", batch.size()},
            };
            if (!clamped.empty()) {
                reply["clamped"] = std::move(clamped);
            }
            return make_jsonrpc_result(id, make_tool_response(std::move(reply), !ok)).dump();
        }

        if (tool_name == "plugin_list_presets" || tool_name == "plugin_save_preset" ||
            tool_name == "plugin_delete_preset") {
            auto slot_opt = resolve_device_slot(bus_.model(), engine_.graph(), args);
            if (!slot_opt.has_value()) {
                return make_jsonrpc_result(
                    id, make_tool_response({{"error", "Plugin instance or track slot not found"}}, true)).dump();
            }
            const std::string name = args.value("name", std::string{});
            if (tool_name == "plugin_list_presets") {
                json factory = json::array();
                // The running device when there is one: a second instance of a Windows plugin costs seconds.
                std::unique_ptr<audio::AudioDevice> proto;
                const audio::AudioDevice* lister = slot_opt->device;
                if (lister == nullptr) {
                    proto = plugins::PluginScanner::global().create_device(slot_opt->plugin_id, false);
                    lister = proto.get();
                }
                if (lister != nullptr) {
                    for (std::uint32_t i = 0; i < lister->preset_count(); ++i) {
                        factory.push_back({{"index", i}, {"name", lister->preset_name(i)}});
                    }
                }
                json user = json::array();
                for (const auto& info : core::list_user_presets(slot_opt->plugin_id)) {
                    const core::PresetLibraryEntry header = core::read_preset_header(info.path);
                    user.push_back({{"name", info.name}, {"preset_id", header.id},
                                    {"info", core::preset_meta_to_json(header.meta)}});
                }
                const core::AppSettings prefs =
                    settings_getter_ ? core::settings_from_json(settings_getter_()) : core::AppSettings{};
                const auto starred = [&](json& list) {
                    for (json& entry : list) {
                        const std::string key = slot_opt->plugin_id + "/" + entry.value("name", std::string{});
                        entry["favorite"] = std::ranges::find(prefs.favorite_presets, key) != prefs.favorite_presets.end();
                    }
                };
                starred(factory);
                starred(user);
                json current = nullptr;
                if (const audio::AudioDevice* dev = ensure_slot_device(*slot_opt); dev != nullptr) {
                    const auto choices = audio::preset_choices(*dev, slot_opt->plugin_id);
                    if (const int at = audio::current_preset(*dev, slot_opt->plugin_id, choices); at >= 0) {
                        current = choices[static_cast<std::size_t>(at)].name;
                    }
                }
                return make_jsonrpc_result(id, make_tool_response({
                    {"ok", true}, {"plugin_id", slot_opt->plugin_id}, {"factory", factory}, {"user", user},
                    {"current", current}})).dump();
            }
            if (tool_name == "plugin_save_preset") {
                std::string err;
                core::PresetMeta meta;
                if (name.empty()) {
                    err = "name is required: the preset's name";
                } else if (!parse_preset_info(args, meta, err)) {
                    // err says what is wrong with info
                } else if (slot_opt->device == nullptr &&
                           engine_.graph().is_slot_loading(slot_opt->track_id, slot_opt->slot_index)) {
                    // A stand-in instance would save the plugin's defaults, not what the person hears.
                    err = "the plugin is still loading; ask again in a moment";
                }
                audio::AudioDevice* dev = err.empty() ? ensure_slot_device(*slot_opt) : nullptr;
                std::filesystem::path file;
                if (dev != nullptr) {
                    core::UserPresetData data = audio::capture_user_preset(
                        *dev, slot_opt->plugin_id, name,
                        bus_.device_params(slot_opt->track_id, slot_opt->slot_index));
                    if (meta.plugin_name.empty()) {
                        if (const auto d = plugins::PluginScanner::global().find_descriptor(slot_opt->plugin_id)) {
                            meta.plugin_name = d->name;
                        }
                    }
                    data.meta = std::move(meta);
                    file = core::save_user_preset(data, &err);
                } else if (err.empty()) {
                    err = "the plugin could not be created";
                }
                const bool ok = !file.empty();
                json reply{{"ok", ok}, {"name", name}, {"path", file.string()}, {"error", err}};
                if (ok) {
                    reply["preset_id"] = core::read_preset_header(file).id;
                    reply.erase("error");
                }
                return make_jsonrpc_result(id, make_tool_response(std::move(reply), !ok)).dump();
            }
            const auto file = core::find_user_preset(slot_opt->plugin_id, name);
            const bool ok = !file.empty() && core::delete_user_preset(file);
            return make_jsonrpc_result(id, make_tool_response({{"ok", ok}, {"name", name}}, !ok)).dump();
        }

        if (tool_name == "plugin_open_editor") {
            auto slot_opt = resolve_device_slot(bus_.model(), engine_.graph(), args);
            const audio::AudioDevice* dev = slot_opt.has_value() ? ensure_slot_device(*slot_opt) : nullptr;
            const bool open = args.value("open", true);
            std::string error;
            // A first-party device draws its editor in Baccan; a CLAP / VST3 plugin (Windows ones through
            // yabridge included) opens its own window, as the Inspector's editor button does.
            const bool native = dev != nullptr && !dev->has_imgui_editor() && dev->has_gui();
            const PluginEditorOpener& opener = native ? native_editor_opener_ : plugin_editor_opener_;
            if (!slot_opt.has_value()) {
                error = "Plugin instance or track slot not found";
            } else if (dev == nullptr && engine_.graph().is_slot_loading(slot_opt->track_id, slot_opt->slot_index)) {
                error = "The plugin is still loading; ask again in a moment";
            } else if (dev == nullptr || (!dev->has_imgui_editor() && !dev->has_gui())) {
                error = "This plugin has no editor window";
            } else if (!opener) {
                error = "No application window in this session";
            } else if (!opener(slot_opt->track_id, slot_opt->slot_index, open)) {
                error = "The editor could not be opened (the plugin may still be loading)";
            }
            if (!error.empty()) {
                return make_jsonrpc_result(id, make_tool_response({{"error", error}}, true)).dump();
            }
            // instrument_load left this slot for a person to fill, but the plugin was still loading: what
            // it holds when its window first opens is the state to compare a capture with.
            auto& captures = pending_captures();
            if (const auto pending = captures.find({slot_opt->track_id, slot_opt->slot_index});
                open && pending != captures.end() && pending->second == 0 && dev != nullptr &&
                dev->has_state_stream()) {
                pending->second = audio::save_device_state(*dev).size();
            }
            return make_jsonrpc_result(id, make_tool_response({
                {"ok", true}, {"track_id", slot_opt->track_id}, {"slot_index", slot_opt->slot_index},
                {"plugin_id", slot_opt->plugin_id}, {"open", open},
                {"window", native ? "plugin" : "baccan"}})).dump();
        }

        if (tool_name == "plugin_set_sidechain") {
            const auto slot_opt = resolve_device_slot(bus_.model(), engine_.graph(), args);
            const std::uint32_t key = args.value("key_track_id", 0U);
            if (!slot_opt.has_value() || slot_opt->slot_index < 0) {
                return make_jsonrpc_result(
                    id, make_tool_response({{"error", "FX insert not found"}}, true)).dump();
            }
            const audio::AudioDevice* dev = engine_.graph().find_strip(slot_opt->track_id) != nullptr
                ? engine_.graph().find_strip(slot_opt->track_id)->device_at_slot(slot_opt->slot_index)
                : nullptr;
            if (key != 0U && dev != nullptr && !dev->supports_sidechain()) {
                return make_jsonrpc_result(
                    id, make_tool_response({{"error", "This plugin has no sidechain input"}}, true)).dump();
            }
            const bool ok = bus_.set_sidechain(slot_opt->track_id, slot_opt->slot_index, key);
            return make_jsonrpc_result(id, make_tool_response({
                {"ok", ok}, {"track_id", slot_opt->track_id}, {"slot_index", slot_opt->slot_index},
                {"key_track_id", key}}, !ok)).dump();
        }
        if (tool_name == "plugin_set_bypass" || tool_name == "plugin_compare" || tool_name == "plugin_randomize") {
            const auto refuse = [&](const std::string& why) {
                return make_jsonrpc_result(id, make_tool_response({{"error", why}}, true)).dump();
            };
            auto slot_opt = resolve_device_slot(bus_.model(), engine_.graph(), args);
            if (!slot_opt.has_value()) {
                return refuse("Plugin instance or track slot not found: give instance_id, or track_id and slot_index "
                              "(-1 = instrument, 0..3 = effect inserts)");
            }
            const core::DeviceInstanceModel* model = model_device(bus_.model(), slot_opt->track_id, slot_opt->slot_index);
            const bool frozen = track_frozen(bus_.model(), slot_opt->track_id);
            json reply{{"track_id", slot_opt->track_id}, {"slot_index", slot_opt->slot_index},
                       {"instance_id", slot_opt->instance_id}, {"plugin_id", slot_opt->plugin_id}};
            if (tool_name == "plugin_set_bypass") {
                if (!args.contains("bypassed") || !args["bypassed"].is_boolean()) {
                    return refuse("bypassed is required: true to bypass the effect, false to turn it back on");
                }
                if (slot_opt->slot_index < 0) {
                    return refuse("an instrument cannot be bypassed (it has no input to pass through): mute its track "
                                  "with mixer_set_strip instead");
                }
                const bool want = args["bypassed"].get<bool>();
                reply["bypassed"] = want;
                if (model != nullptr && model->bypassed == want) {
                    reply["ok"] = true;
                    reply["changed"] = false;
                    reply["note"] = want ? "the effect was already bypassed" : "the effect was already on";
                    return make_jsonrpc_result(id, make_tool_response(reply)).dump();
                }
                if (frozen) {
                    return refuse("the track is frozen: its effects stay as they are until it is unfrozen");
                }
                if (!bus_.set_device_bypass(slot_opt->track_id, slot_opt->slot_index, want)) {
                    return refuse("the slot refused the change");
                }
                reply["ok"] = true;
                reply["changed"] = true;
                return make_jsonrpc_result(id, make_tool_response(reply)).dump();
            }
            audio::AudioDevice* dev = ensure_slot_device(*slot_opt);
            if (dev == nullptr) {
                return refuse(engine_.graph().is_slot_loading(slot_opt->track_id, slot_opt->slot_index)
                                  ? "The plugin is still loading; ask again in a moment"
                                  : "The plugin in that slot cannot be created (is it installed?)");
            }
            if (tool_name == "plugin_compare") {
                const std::string action = args.value("action", std::string{});
                if (action != "switch" && action != "copy" && action != "status") {
                    return refuse("action is switch (make the other setting current), copy (current over the other) "
                                  "or status");
                }
                if (action != "status" && frozen) {
                    return refuse("the track is frozen: its devices keep their settings until it is unfrozen");
                }
                if (action == "switch" && !audio::compare_switch(*dev, slot_opt->track_id, slot_opt->slot_index, bus_,
                                                                 engine_)) {
                    return refuse("the slot refused the switch");
                }
                if (action == "copy" && !audio::compare_copy(*dev, slot_opt->track_id, slot_opt->slot_index, bus_)) {
                    return refuse("nothing to copy: the other setting already equals this one");
                }
                const core::DeviceInstanceModel* now = model_device(bus_.model(), slot_opt->track_id, slot_opt->slot_index);
                reply["ok"] = true;
                reply["current"] = std::string(1, now != nullptr ? now->compare_slot : 'A');
                reply["other_stored"] = now != nullptr && !now->compare_params.empty();
                return make_jsonrpc_result(id, make_tool_response(reply)).dump();
            }
            // plugin_randomize
            const core::AppSettings prefs =
                settings_getter_ ? core::settings_from_json(settings_getter_()) : core::AppSettings{};
            float amount = prefs.randomize_amount;
            if (args.contains("amount")) {
                if (!args["amount"].is_number()) {
                    return refuse("amount is a number from 0.05 to 1");
                }
                amount = args["amount"].get<float>();
                if (!(amount >= 0.05F && amount <= 1.0F)) {
                    return refuse("amount is a number from 0.05 to 1 (how far each parameter may move)");
                }
            }
            std::uint32_t seed = 0;
            if (args.contains("seed")) {
                if (!args["seed"].is_number_unsigned()) {
                    return refuse("seed is a whole number of 0 or more");
                }
                seed = static_cast<std::uint32_t>(args["seed"].get<std::uint64_t>());
            } else {
                seed = static_cast<std::uint32_t>(
                    std::chrono::steady_clock::now().time_since_epoch().count() & 0xFFFFFFFFU);
            }
            if (frozen) {
                return refuse("the track is frozen: its devices keep their settings until it is unfrozen");
            }
            const auto values = audio::random_params(*dev, amount, seed);
            if (values.empty()) {
                return refuse("this plugin has no parameter randomise may change");
            }
            if (!audio::randomize_device(*dev, slot_opt->track_id, slot_opt->slot_index, amount, seed, bus_, engine_)) {
                return refuse("the slot refused the change");
            }
            reply["ok"] = true;
            reply["seed"] = seed;
            reply["amount"] = amount;
            reply["parameters_changed"] = values.size();
            return make_jsonrpc_result(id, make_tool_response(reply)).dump();
        }

        if (tool_name == "plugin_load_preset") {
            auto slot_opt = resolve_device_slot(bus_.model(), engine_.graph(), args);
            if (!slot_opt.has_value()) {
                return make_jsonrpc_result(
                    id, make_tool_response({{"error", "Plugin instance or track slot not found"}}, true)).dump();
            }
            if (args.contains("step")) {
                const auto refuse = [&](const std::string& why) {
                    return make_jsonrpc_result(id, make_tool_response({{"error", why}}, true)).dump();
                };
                if (!args["step"].is_number_integer() || args["step"].get<int>() == 0) {
                    return refuse("step is 1 (next preset) or -1 (previous)");
                }
                if (track_frozen(bus_.model(), slot_opt->track_id)) {
                    return refuse("the track is frozen: its devices keep their settings until it is unfrozen");
                }
                audio::AudioDevice* dev = ensure_slot_device(*slot_opt);
                if (dev == nullptr) {
                    return refuse("The plugin in that slot is not running yet; ask again in a moment");
                }
                const auto choices = audio::preset_choices(*dev, slot_opt->plugin_id);
                const int was = audio::current_preset(*dev, slot_opt->plugin_id, choices);
                const int next = audio::stepped_preset(was, args["step"].get<int>() > 0 ? 1 : -1, choices.size());
                if (next < 0) {
                    return refuse("this plugin has no factory or user presets to step through");
                }
                const audio::PresetChoice& choice = choices[static_cast<std::size_t>(next)];
                std::string why;
                if (!audio::load_preset_choice(*dev, slot_opt->track_id, slot_opt->slot_index, slot_opt->plugin_id,
                                               choice, bus_, engine_, &why)) {
                    return refuse(why);
                }
                return make_jsonrpc_result(id, make_tool_response({
                    {"ok", true}, {"instance_id", slot_opt->instance_id}, {"track_id", slot_opt->track_id},
                    {"slot_index", slot_opt->slot_index}, {"plugin_id", slot_opt->plugin_id},
                    {"preset_name", choice.name}, {"user_preset", choice.user}, {"list_index", next},
                    {"list_size", choices.size()},
                    {"previous", was >= 0 ? json(choices[static_cast<std::size_t>(was)].name) : json(nullptr)}})).dump();
            }
            // M22: a user preset with that name wins over (and works without) factory presets.
            if (args.contains("preset_name") && args["preset_name"].is_string()) {
                const std::string wanted = args["preset_name"].get<std::string>();
                if (const auto file = core::find_user_preset(slot_opt->plugin_id, wanted); !file.empty()) {
                    core::UserPresetData data;
                    audio::AudioDevice* dev = ensure_slot_device(*slot_opt);
                    const bool ok = dev != nullptr && core::load_user_preset(file, data) &&
                                    audio::apply_user_preset(*dev, slot_opt->track_id, slot_opt->slot_index,
                                                             data, bus_, engine_);
                    return make_jsonrpc_result(id, make_tool_response({
                        {"ok", ok}, {"user_preset", true}, {"preset_name", data.name},
                        {"track_id", slot_opt->track_id}, {"slot_index", slot_opt->slot_index},
                        {"plugin_id", slot_opt->plugin_id}}, !ok)).dump();
                }
            }
            auto proto = plugins::PluginScanner::global().create_device(slot_opt->plugin_id, false);
            if (proto == nullptr || proto->preset_count() == 0U) {
                return make_jsonrpc_result(
                    id, make_tool_response({{"error", "Plugin does not expose factory presets"}}, true)).dump();
            }

            std::optional<std::uint32_t> resolved_preset;
            if (args.contains("preset_index") && args["preset_index"].is_number_unsigned()) {
                const auto idx = args["preset_index"].get<std::uint32_t>();
                if (idx < proto->preset_count()) {
                    resolved_preset = idx;
                }
            } else if (args.contains("preset_name") && args["preset_name"].is_string()) {
                // A renamed factory preset is still found by its old name.
                const std::string query = core::current_preset_name(proto->id(), args["preset_name"].get<std::string>());
                for (std::uint32_t i = 0; i < proto->preset_count(); ++i) {
                    const char* pname = proto->preset_name(i);
                    if (equals_case_insensitive(pname, query) ||
                        core::param_slug(pname) == core::param_slug(query) ||
                        contains_case_insensitive(pname, query)) {
                        resolved_preset = i;
                        break;
                    }
                }
            }

            if (!resolved_preset.has_value() || !proto->load_preset(*resolved_preset)) {
                return make_jsonrpc_result(
                    id, make_tool_response({{"error", "Preset index or name not found"}}, true)).dump();
            }

            const std::uint32_t preset_idx = *resolved_preset;
            const std::string preset_title = proto->preset_name(preset_idx);
            std::vector<std::pair<std::uint32_t, float>> batch;
            batch.reserve(proto->param_count());
            for (std::uint32_t i = 0; i < proto->param_count(); ++i) {
                const auto pinfo = proto->param_info(i);
                if (pinfo.sample_slot >= 0) {
                    continue; // a factory preset leaves the pad sample settings alone
                }
                batch.emplace_back(pinfo.id, proto->get_param_normalized(pinfo.id));
            }

            const bool ok = bus_.set_device_params_batch(
                slot_opt->track_id, slot_opt->slot_index, batch,
                "Load Preset: " + preset_title);
            if (ok) {
                if (slot_opt->device != nullptr) {
                    (void)slot_opt->device->load_preset(preset_idx);
                }
                for (const auto& [pid, val] : batch) {
                    engine_.submit_command(audio::EngineCommand::make_device_param(
                        slot_opt->track_id,
                        static_cast<std::int8_t>(slot_opt->slot_index),
                        pid,
                        val));
                }
            }
            return make_jsonrpc_result(id, make_tool_response({
                {"ok", ok},
                {"instance_id", slot_opt->instance_id},
                {"track_id", slot_opt->track_id},
                {"slot_index", slot_opt->slot_index},
                {"plugin_id", slot_opt->plugin_id},
                {"preset_index", preset_idx},
                {"preset_name", preset_title},
                {"parameter_count", batch.size()},
            }, !ok)).dump();
        }

        if (tool_name == "mixer_set_strip") {
            const std::uint32_t track_id = args.value("track_id", 0U);
            const bool has_gain = args.contains("gain_db") && args["gain_db"].is_number();
            const bool has_pan  = args.contains("pan") && args["pan"].is_number();
            const bool has_mute = args.contains("mute") && args["mute"].is_boolean();
            const bool has_solo = args.contains("solo") && args["solo"].is_boolean();

            json clamped = json::array();
            const float gain_db =
                has_gain ? limited(args["gain_db"].get<float>(), -60.0F, 6.0F, "gain_db", clamped) : 0.0F;
            const float pan = has_pan ? limited(args["pan"].get<float>(), -1.0F, 1.0F, "pan", clamped) : 0.0F;
            const bool mute     = has_mute ? args["mute"].get<bool>() : false;
            const bool solo     = has_solo ? args["solo"].get<bool>() : false;

            const bool ok = bus_.execute(
                "MCP Mixer Set Strip",
                [=](core::ProjectModel& proj) {
                    core::StripModel* st = nullptr;
                    if (track_id == 0U) {
                        st = &proj.master.strip;
                    } else if (core::TrackModel* tm = proj.find_track(track_id); tm != nullptr) {
                        st = &tm->strip;
                    }
                    if (st == nullptr) {
                        return false;
                    }
                    bool changed = false;
                    if (has_gain) {
                        st->gain_db = gain_db;
                        changed     = true;
                    }
                    if (has_pan) {
                        st->pan = pan;
                        changed = true;
                    }
                    if (has_mute) {
                        st->mute = mute;
                        changed  = true;
                    }
                    if (has_solo && track_id != 0U) {
                        st->solo = solo;
                        changed  = true;
                    }
                    return changed;
                });
            if (ok && track_id != 0U) { // M25: lets automation recording see tool edits too
                if (has_gain) {
                    bus_.notify_edit(core::AutomationTargetKind::StripGain, track_id, -1, 0,
                                     core::gain_db_to_automation_norm(gain_db));
                }
                if (has_pan) {
                    bus_.notify_edit(core::AutomationTargetKind::StripPan, track_id, -1, 0,
                                     core::pan_to_automation_norm(pan));
                }
            }
            json reply = {{"ok", ok}, {"track_id", track_id}};
            if (has_gain) {
                reply["gain_db"] = gain_db;
            }
            if (has_pan) {
                reply["pan"] = pan;
            }
            if (!clamped.empty()) {
                reply["clamped"] = std::move(clamped);
            }
            return make_jsonrpc_result(id, make_tool_response(reply, !ok)).dump();
        }

        if (tool_name == "send_set_routing") {
            const std::uint32_t src_id = args.value("source_track_id", 0U);
            const std::uint32_t aux_id = args.value("aux_track_id", 0U);
            const auto send_idx        = static_cast<std::size_t>(
                std::clamp(args.value("send_index", 0), 0, 7));
            const bool enabled         = args.value("enabled", true);
            json clamped = json::array();
            const float gain_db =
                limited(args.value("gain_db", -6.0F), -60.0F, 6.0F, "gain_db", clamped);
            const bool pre_fader       = args.value("pre_fader", false);

            const bool ok =
                bus_.configure_send(src_id, send_idx, aux_id, gain_db, pre_fader, enabled, false);
            json reply = {
                {"ok", ok},
                {"source_track_id", src_id},
                {"aux_track_id", aux_id},
                {"send_index", send_idx},
                {"enabled", enabled},
                {"gain_db", gain_db},
                {"pre_fader", pre_fader},
            };
            if (!clamped.empty()) {
                reply["clamped"] = std::move(clamped);
            }
            return make_jsonrpc_result(id, make_tool_response(reply, !ok)).dump();
        }

        if (tool_name == "automation_set_lane") {
            const std::uint32_t track_id = args.value("track_id", 0U);
            const std::string target_str = args.value("target", std::string{"gain_db"});
            const bool enabled = args.value("enabled", true);
            const auto refuse = [&](const std::string& why) { // all or nothing: the lane stays as it was
                return make_jsonrpc_result(id, make_tool_response({{"ok", false}, {"error", why}}, true)).dump();
            };
            if (const std::string other = unknown_field(args, {"track_id", "instance_id", "target", "points", "enabled",
                                                               "send_index", "slot_role", "slot_index", "param_id",
                                                               "param_name"});
                !other.empty()) {
                return refuse("unknown argument " + other + ": the curve goes in points, an array of {beat, value}");
            }
            if (target_str != "gain_db" && target_str != "pan" && target_str != "send_gain" &&
                target_str != "device_param") {
                return refuse("target must be gain_db, pan, send_gain or device_param");
            }
            if (!args.contains("points") || !args["points"].is_array()) {
                return refuse("points is required, an array of {beat, value} (automation_clear_lane removes a lane)");
            }

            core::AutomationTargetKind target_kind = core::AutomationTargetKind::StripGain;
            int slot_index = -1;
            std::uint32_t param_id = 0U;
            if (const auto err = resolve_param_target(args, target_str, target_kind, slot_index, param_id);
                err.has_value()) {
                return make_jsonrpc_result(id, make_tool_response({{"error", *err}}, true)).dump();
            }

            if (const core::TrackModel* owner = bus_.model().find_track(track_id);
                target_kind == core::AutomationTargetKind::DeviceParam && owner != nullptr && owner->frozen) {
                return refuse("track " + std::to_string(track_id) +
                              " is frozen: its devices are rendered into the frozen audio, so unfreeze it first "
                              "(track_unfreeze)");
            }

            std::vector<std::pair<double, float>> pts;
            for (const auto& item : args["points"]) {
                const std::string where = "points[" + std::to_string(pts.size()) + "]";
                if (!item.is_object() || !unknown_field(item, {"beat", "value", "point_id"}).empty() ||
                    !item.contains("beat") || !item["beat"].is_number() || item["beat"].get<double>() < 0.0) {
                    return refuse(where + " " + shown(item) + " is not a point {beat (0 or more), value (0..1)}");
                }
                std::string value_error;
                const auto val = normalized_value(item.contains("value") ? item["value"] : json(), where + ".value",
                                                  kAutomationUnits, value_error);
                if (!val.has_value()) {
                    return refuse(value_error);
                }
                pts.emplace_back(item["beat"].get<double>(), *val);
            }

            const std::uint32_t lane_id = bus_.set_automation_lane_points(
                track_id, target_kind, slot_index, param_id, pts, enabled);
            json reply = {
                {"ok", lane_id != 0U},
                {"track_id", track_id},
                {"lane_id", lane_id},
                {"target", target_str},
                {"slot_index", slot_index},
                {"param_id", param_id},
                {"point_count", pts.size()},
            };
            if (lane_id == 0U) {
                reply["error"] = bus_.model().find_track(track_id) == nullptr
                                     ? "there is no track " + std::to_string(track_id)
                                     : std::string("the project refused the lane (a frozen track, or a target the "
                                                   "track does not have)");
            }
            return make_jsonrpc_result(id, make_tool_response(reply, lane_id == 0U)).dump();
        }

        if (tool_name == "automation_clear_lane") {
            const std::uint32_t track_id = args.value("track_id", 0U);
            const std::uint32_t lane_id  = args.value("lane_id", 0U);
            const bool ok = bus_.remove_automation_lane(track_id, lane_id);
            return make_jsonrpc_result(id, make_tool_response({
                {"ok", ok},
                {"track_id", track_id},
                {"lane_id", lane_id},
            }, !ok)).dump();
        }

        if (tool_name == "ai_audio_to_midi") {
            const std::uint32_t track_id = args.value("track_id", 0U);
            const std::uint32_t req_clip_id = args.value("clip_id", 0U);
            std::uint32_t target_track_id = args.value("target_track_id", 0U);

            const core::TrackModel* src_track = bus_.model().find_track(track_id);
            const core::ClipModel* src_clip = nullptr;
            if (src_track != nullptr) {
                for (const auto& c : src_track->clips) {
                    if (c.kind != core::ClipKind::Audio) {
                        continue;
                    }
                    if (req_clip_id == 0U || c.clip_id == req_clip_id) {
                        src_clip = &c;
                        break;
                    }
                }
            }
            if (src_clip == nullptr) {
                return make_jsonrpc_result(id, make_tool_response({
                    {"ok", false},
                    {"error", "Source track not found or has no audio clips"},
                }, true)).dump();
            }

            std::shared_ptr<const core::AudioClipBuffer> buf = src_clip->audio_buffer;
            if (buf == nullptr && !src_clip->audio_path.empty()) {
                buf = core::load_audio_file(src_clip->audio_path);
            }
            if (audio::clip_needs_tune_render(*src_clip)) { // what the clip plays, pitch edits included
                buf = audio::render_tuned_audio(*src_clip, bus_.model().transport.tempo_map());
            }
            if (buf == nullptr || buf->frame_count() == 0U) {
                return make_jsonrpc_result(id, make_tool_response({
                    {"ok", false},
                    {"error", "Audio clip buffer is empty or unreadable"},
                }, true)).dump();
            }

            const std::string clip_name = src_clip->name;
            const double start_beat = src_clip->start_beat;
            const double dur_beats = std::max(1.0, src_clip->length_beats);
            const double bpm = bus_.model().transport.bpm;
            auto notes = AiDspWorkerPool::analyze_audio_to_midi(*buf, bpm);
            if (core::clip_follows_tempo(*src_clip)) { // D-022: place the notes on the beats they sound on
                const core::TempoMap made_at = src_clip->source_tempo.map();
                const double offset = src_clip->source_offset_beats;
                const double length = src_clip->length_beats;
                std::vector<core::MidiNote> placed;
                for (core::MidiNote n : notes) {
                    const double from = made_at.beat_at_seconds(n.start_beat * 60.0 / bpm) - offset;
                    const double to = made_at.beat_at_seconds((n.start_beat + n.length_beats) * 60.0 / bpm) - offset;
                    if (to > 0.0 && from < length) {
                        n.start_beat = std::max(0.0, from);
                        n.length_beats = std::min(to, length) - n.start_beat;
                        placed.push_back(n);
                    }
                }
                notes = std::move(placed);
            }

            if (target_track_id == 0U || bus_.model().find_track(target_track_id) == nullptr) {
                target_track_id = bus_.create_track(core::TrackCategory::Instrument,
                                                    clip_name + " MIDI", 0x5A9BD4FFU,
                                                    "baccan.synth");
            }

            const std::uint32_t midi_clip_id = bus_.create_midi_clip(
                target_track_id, clip_name + " Transcribed", start_beat, dur_beats, notes);

            json notes_arr = json::array();
            for (const auto& n : notes) {
                notes_arr.push_back({
                    {"start_beat", n.start_beat},
                    {"length_beats", n.length_beats},
                    {"pitch", n.pitch},
                    {"velocity", n.velocity},
                });
            }

            return make_jsonrpc_result(id, make_tool_response({
                {"ok", midi_clip_id != 0U},
                {"source_track_id", track_id},
                {"target_track_id", target_track_id},
                {"clip_id", midi_clip_id},
                {"note_count", notes.size()},
                {"notes", std::move(notes_arr)},
            }, midi_clip_id == 0U)).dump();
        }

        if (tool_name == "ai_separate_stems") {
            const std::uint32_t track_id = args.value("track_id", 0U);
            const std::uint32_t req_clip_id = args.value("clip_id", 0U);
            const std::string out_dir_str = args.value("output_dir", std::string{});

            const core::TrackModel* src_track = bus_.model().find_track(track_id);
            const core::ClipModel* src_clip = nullptr;
            if (src_track != nullptr) {
                for (const auto& c : src_track->clips) {
                    if (c.kind != core::ClipKind::Audio) {
                        continue;
                    }
                    if (req_clip_id == 0U || c.clip_id == req_clip_id) {
                        src_clip = &c;
                        break;
                    }
                }
            }
            if (src_clip == nullptr) {
                return make_jsonrpc_result(id, make_tool_response({
                    {"ok", false},
                    {"error", "Source track not found or has no audio clips"},
                }, true)).dump();
            }

            std::shared_ptr<const core::AudioClipBuffer> buf = src_clip->audio_buffer;
            if (buf == nullptr && !src_clip->audio_path.empty()) {
                buf = core::load_audio_file(src_clip->audio_path);
            }
            if (audio::clip_needs_tune_render(*src_clip)) { // what the clip plays, pitch edits included
                buf = audio::render_tuned_audio(*src_clip, bus_.model().transport.tempo_map());
            }
            if (buf == nullptr || buf->frame_count() == 0U) {
                return make_jsonrpc_result(id, make_tool_response({
                    {"ok", false},
                    {"error", "Audio clip buffer is empty or unreadable"},
                }, true)).dump();
            }

            const std::string base_name = src_clip->name;
            const double start_beat = src_clip->start_beat;
            const double dur_beats = std::max(0.25, src_clip->length_beats);
            // D-022: the stems of a clip that follows the tempo are placed on the same part of the audio
            // and follow it too (copied now: adding tracks moves the clip).
            const bool followed = core::clip_follows_tempo(*src_clip);
            const double source_offset = followed ? src_clip->source_offset_beats : 0.0;
            const bool keep_pitch = !followed || src_clip->preserve_pitch;
            const core::SourceTempo made_at = followed ? src_clip->source_tempo : core::SourceTempo{};
            const StemSeparationResult separated = AiDspWorkerPool::separate_audio_stems(*buf);

            // Default: next to the project's recordings, so the project owns the audio (D-014);
            // never in a hidden config folder. An explicit output_dir still wins.
            const std::filesystem::path stems_dir =
                out_dir_str.empty() ? (recordings_dir_ ? recordings_dir_() : core::config_dir() / "recordings") / "Stems"
                                    : std::filesystem::path(out_dir_str);
            std::error_code ec;
            std::filesystem::create_directories(stems_dir, ec);

            struct StemSpec {
                const char* suffix;
                std::uint32_t color;
                std::shared_ptr<core::AudioClipBuffer> buffer;
            };
            const std::array<StemSpec, 3> specs{{
                {"Bass", 0xD4783DFFU, separated.bass},
                {"Mid", 0x5A9BD4FFU, separated.mid_harmonic},
                {"High", 0x62C370FFU, separated.high_percussive},
            }};

            json stems_arr = json::array();
            for (const auto& spec : specs) {
                if (spec.buffer == nullptr) {
                    continue;
                }
                const std::string stem_title = base_name + " [" + spec.suffix + "]";
                const std::filesystem::path wav_path =
                    stems_dir / (std::string("stem_") + spec.suffix + ".wav");
                (void)core::write_wav_file(wav_path, spec.buffer->samples_l.data(),
                                           spec.buffer->samples_r.data(),
                                           spec.buffer->frame_count(), spec.buffer->sample_rate);
                const std::uint32_t stem_tid =
                    bus_.create_track(core::TrackCategory::Audio, stem_title, spec.color);
                const std::uint32_t stem_cid = bus_.create_audio_clip(
                    stem_tid, stem_title, start_beat, dur_beats, wav_path.string(), spec.buffer, source_offset, 1.0,
                    keep_pitch, made_at, followed);
                stems_arr.push_back({
                    {"stem", spec.suffix},
                    {"track_id", stem_tid},
                    {"clip_id", stem_cid},
                    {"wav_path", wav_path.string()},
                });
            }

            const bool is_empty = stems_arr.empty();
            return make_jsonrpc_result(id, make_tool_response({
                {"ok", !is_empty},
                {"method", "band_split"},
                {"note", "Frequency bands (<250 Hz, middle, >3.5 kHz), not separated instruments."},
                {"source_track_id", track_id},
                {"stems", std::move(stems_arr)},
            }, is_empty)).dump();
        }

        if (tool_name == "ai_auto_mix") {
            const float target_lufs = args.value("target_lufs", -14.0F);
            const bool apply_eq = args.value("apply_eq", true);

            const AutoMixPlan plan =
                AiDspWorkerPool::compute_auto_mix_plan(bus_.model(), engine_.graph(),
                                                       target_lufs, apply_eq);

            json adj_arr = json::array();
            for (const auto& adj : plan.adjustments) {
                (void)bus_.set_strip_gain_db(adj.track_id, adj.new_gain_db);

                bool eq_applied = false;
                if (apply_eq && adj.apply_eq) {
                    const core::TrackModel* trk = bus_.model().find_track(adj.track_id);
                    if (trk != nullptr) {
                        int eq_slot = -1;
                        for (int s = 0; s < 4; ++s) {
                            const auto& slot = trk->inserts[static_cast<std::size_t>(s)];
                            if (slot.has_value() && slot->plugin_id == "baccan.eq3") {
                                eq_slot = s;
                                break;
                            }
                        }
                        if (eq_slot < 0) {
                            for (int s = 0; s < 4; ++s) {
                                if (!trk->inserts[static_cast<std::size_t>(s)].has_value()) {
                                    eq_slot = s;
                                    break;
                                }
                            }
                            if (eq_slot >= 0) {
                                (void)bus_.load_device(adj.track_id, eq_slot, "baccan.eq3");
                            }
                        }
                        // The bands by name, and their values through the equalizer's own scale,
                        // so that neither depends on parameter positions (AUDIT_2: the low value
                        // went to the high-pass filter, the high one to the mid frequency).
                        std::vector<std::pair<std::uint32_t, float>> eq_params;
                        if (const auto eq = audio::create_builtin_device("baccan.eq3", false); eq_slot >= 0 && eq) {
                            const auto add = [&](std::string_view slug, const std::optional<float>& db) {
                                if (!db.has_value()) {
                                    return;
                                }
                                for (std::uint32_t i = 0; i < eq->param_count(); ++i) {
                                    const audio::ParamInfo info = eq->param_info(i);
                                    if (core::param_slug(info.name) != slug) {
                                        continue;
                                    }
                                    const core::ParamFormatFn format = [&](float v, char* buf, std::size_t size) {
                                        eq->format_param(info.id, v, buf, size);
                                    };
                                    char text[32];
                                    std::snprintf(text, sizeof text, "%+.1f dB", static_cast<double>(*db));
                                    if (float norm = 0.0F; core::parse_param_text(format, text, norm)) {
                                        eq_params.emplace_back(info.id, norm);
                                    }
                                    return;
                                }
                            };
                            add("low_gain", adj.eq_low_db);
                            add("high_gain", adj.eq_high_db);
                        }
                        if (!eq_params.empty() &&
                            bus_.set_device_params_batch(adj.track_id, eq_slot, eq_params, "Auto Mix EQ")) {
                            for (const auto& [pid, val] : eq_params) {
                                engine_.submit_command(audio::EngineCommand::make_device_param(
                                    adj.track_id, static_cast<std::int8_t>(eq_slot), pid, val));
                            }
                            eq_applied = true;
                        }
                    }
                }

                adj_arr.push_back({
                    {"track_id", adj.track_id},
                    {"name", adj.track_name},
                    {"measured_lufs", adj.measured_lufs},
                    {"old_gain_db", adj.old_gain_db},
                    {"new_gain_db", adj.new_gain_db},
                    {"eq_applied", eq_applied},
                });
            }

            return make_jsonrpc_result(id, make_tool_response({
                {"ok", true},
                {"target_lufs", plan.target_lufs},
                {"adjusted_tracks", adj_arr.size()},
                {"adjustments", std::move(adj_arr)},
            })).dump();
        }

        if (tool_name == "command_undo") {
            const std::string step(bus_.undo_description());
            const bool ok = bus_.undo();
            return make_jsonrpc_result(id, make_tool_response({
                {"ok", ok},
                {"undone", ok ? json(step) : json(nullptr)},
                {"undo_count", bus_.undo_count()},
                {"redo_count", bus_.redo_count()},
            }, !ok)).dump();
        }

        if (tool_name == "command_redo") {
            const std::string step(bus_.redo_description());
            const bool ok = bus_.redo();
            return make_jsonrpc_result(id, make_tool_response({
                {"ok", ok},
                {"redone", ok ? json(step) : json(nullptr)},
                {"undo_count", bus_.undo_count()},
                {"redo_count", bus_.redo_count()},
            }, !ok)).dump();
        }

        return make_jsonrpc_error(id, -32601, "Unknown tool name").dump();
    }

    return make_jsonrpc_error(id, -32601, "Method not found").dump();
}

bool McpServer::start_unix_socket_server(const std::filesystem::path& socket_path) {
    stop();

    std::error_code ec;
    if (socket_path.has_parent_path()) {
        std::filesystem::create_directories(socket_path.parent_path(), ec);
    }
    const std::string path_str = socket_path.string();
    if (path_str.empty() || path_str.size() >= sizeof(sockaddr_un::sun_path)) {
        return false;
    }

    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, path_str.c_str(), path_str.size() + 1);

    // Never steal the socket of another live instance: probe it first and only remove the
    // file when nobody is listening (stale socket left by a crashed process).
    struct stat existing {};
    if (::lstat(path_str.c_str(), &existing) == 0) {
        if (!S_ISSOCK(existing.st_mode)) {
            return false;
        }
        const int probe = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (probe >= 0) {
            const bool alive =
                ::connect(probe, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == 0;
            ::close(probe);
            if (alive) {
                return false;
            }
        }
        (void)::unlink(path_str.c_str());
    }

    // Close-on-exec: plugin scanners and Wine helpers must not inherit the socket.
    listen_fd_ = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (listen_fd_ < 0) {
        return false;
    }

    // Owner only, whatever the umask says; set before anyone can connect.
    if (::bind(listen_fd_, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0 ||
        ::chmod(path_str.c_str(), S_IRUSR | S_IWUSR) != 0 || ::listen(listen_fd_, 4) != 0) {
        ::close(listen_fd_);
        listen_fd_ = -1;
        return false;
    }

    struct stat own {};
    if (::lstat(path_str.c_str(), &own) == 0) {
        socket_dev_ = static_cast<std::uint64_t>(own.st_dev);
        socket_ino_ = static_cast<std::uint64_t>(own.st_ino);
    }
    socket_path_ = socket_path;

    running_.store(true, std::memory_order_release);
    service_thread_ = std::thread(&McpServer::service_thread_loop, this);
    return true;
}

void McpServer::stop() {
    running_.store(false, std::memory_order_release);
    if (listen_fd_ >= 0) {
        (void)::shutdown(listen_fd_, SHUT_RDWR);
    }
    if (service_thread_.joinable()) {
        service_thread_.join();
    }
    if (listen_fd_ >= 0) { // closed only once no thread reads the descriptor
        ::close(listen_fd_);
        listen_fd_ = -1;
    }
    {
        const std::scoped_lock lock(pending_mutex_);
        for (auto& req : pending_) {
            req->response.set_value(
                make_jsonrpc_error(nullptr, -32000, "MCP server stopped").dump());
        }
        pending_.clear();
    }
    if (!socket_path_.empty()) {
        // Only remove the socket file if it is still ours (another instance may own it now).
        struct stat st {};
        if (::lstat(socket_path_.c_str(), &st) == 0 &&
            static_cast<std::uint64_t>(st.st_dev) == socket_dev_ &&
            static_cast<std::uint64_t>(st.st_ino) == socket_ino_) {
            (void)::unlink(socket_path_.c_str());
        }
        socket_path_.clear();
        socket_dev_ = 0;
        socket_ino_ = 0;
    }
}

std::size_t McpServer::pump_main_thread_requests(std::size_t max_requests) {
    std::size_t processed = 0;
    while (processed < max_requests) {
        // While a project is being opened, tool calls wait (they would change the project about to
        // be replaced); resources stay readable so a client can follow baccan://activity.
        const bool hold = hold_tool_calls_ && hold_tool_calls_();
        std::shared_ptr<PendingRequest> req;
        {
            const std::scoped_lock lock(pending_mutex_);
            const auto it = std::ranges::find_if(pending_, [hold](const auto& r) { return !hold || r->method != "tools/call"; });
            if (it == pending_.end()) {
                break;
            }
            req = std::move(*it);
            pending_.erase(it);
        }
        run_pending_request(req);
        ++processed;
    }
    return processed;
}

void McpServer::run_pending_request(const std::shared_ptr<PendingRequest>& req) {
    const core::FrameProfiler::ScopedSection timed(describe_mcp_request(req->request)); // slow-frame logger
    const auto run = [this, req]() {
        current_request_ = req;
        std::string reply = handle_jsonrpc_message(req->request, req->over_http);
        current_request_.reset();
        if (!req->deferred) {
            req->response.set_value(std::move(reply));
        }
    };
    // Slow work that must stay on the UI thread runs once the window shows that it is happening.
    if (after_frame_) {
        if (SlowRequest slow = slow_ui_request(req->request); !slow.kind.empty()) {
            auto job = std::make_shared<core::JobRegistry::Job>(
                core::JobRegistry::global().start(slow.kind, slow.label, slow.detail));
            job->set_on_ui_thread(true);
            after_frame_([run, job]() {
                const core::FrameProfiler::ScopedSection timed_later(job->active() ? "mcp (after the frame)" : "mcp");
                run();
                job->finish();
            });
            return; // dropped unrun (quitting): the client gets an error, see dispatch_socket_request
        }
    }
    run();
}

std::string McpServer::dispatch_socket_request(std::string request_json,
                                               const std::atomic<bool>& transport_alive,
                                               bool over_http) {
    if (!main_thread_dispatch_.load(std::memory_order_acquire)) {
        return handle_jsonrpc_message(request_json, over_http);
    }
    auto req = std::make_shared<PendingRequest>();
    req->method = mcp_request_method(request_json);
    req->request = std::move(request_json);
    req->over_http = over_http;
    std::future<std::string> fut = req->response.get_future();
    // Only the queue and whoever runs the request own it: if the work is dropped unanswered, the
    // promise breaks and this thread answers with an error instead of waiting forever.
    const PendingRequest* const queued = req.get();
    {
        const std::scoped_lock lock(pending_mutex_);
        pending_.push_back(std::move(req));
    }
    if (wake_) {
        wake_();
    }
    while (fut.wait_for(std::chrono::milliseconds(50)) != std::future_status::ready) {
        if (!transport_alive.load(std::memory_order_acquire)) {
            const std::scoped_lock lock(pending_mutex_);
            const auto it = std::ranges::find_if(pending_, [queued](const auto& r) { return r.get() == queued; });
            if (it != pending_.end()) {
                pending_.erase(it);
                return make_jsonrpc_error(nullptr, -32000, "MCP server stopped").dump();
            }
            // Already taken by the main thread: wait for its answer.
        }
    }
    try {
        return fut.get();
    } catch (const std::future_error&) { // the work was dropped unanswered (the application closes)
        return make_jsonrpc_error(nullptr, -32000, "the request was abandoned: the application is closing").dump();
    }
}

void McpServer::run_stdio_loop(std::istream& in, std::ostream& out) {
    std::string line;
    while (std::getline(in, line)) {
        (void)engine_.graveyard().drain_owner();
        if (line.empty()) {
            continue;
        }
        const std::string resp = handle_jsonrpc_message(line);
        out << resp << '\n';
        out.flush();
    }
}

void McpServer::service_thread_loop() {
    while (running_.load(std::memory_order_acquire)) {
        pollfd pfd{};
        pfd.fd     = listen_fd_;
        pfd.events = POLLIN;
        if (::poll(&pfd, 1, 50) <= 0) {
            continue;
        }
        const int client_fd = ::accept4(listen_fd_, nullptr, nullptr, SOCK_CLOEXEC);
        if (client_fd < 0) {
            continue;
        }
        // A client that stops reading must not keep this thread (and so quitting) waiting forever.
        const timeval send_limit{5, 0};
        (void)::setsockopt(client_fd, SOL_SOCKET, SO_SNDTIMEO, &send_limit, sizeof(send_limit));
        bool client_alive = true;

        std::string line_buf;
        std::array<char, 1024> read_buf{};
        while (client_alive && running_.load(std::memory_order_acquire)) {
            pollfd cpfd{};
            cpfd.fd     = client_fd;
            cpfd.events = POLLIN;
            const int pr = ::poll(&cpfd, 1, 50);
            if (pr < 0) {
                break;
            }
            if (pr == 0) {
                continue;
            }
            const ssize_t n = ::recv(client_fd, read_buf.data(), read_buf.size(), 0);
            if (n <= 0) {
                break;
            }
            line_buf.append(read_buf.data(), static_cast<std::size_t>(n));
            constexpr std::size_t kMaxRequestBytes = 64U << 20; // far above any real request
            if (line_buf.size() > kMaxRequestBytes) {
                break;
            }

            for (;;) {
                const std::size_t nl = line_buf.find('\n');
                if (nl == std::string::npos) {
                    break;
                }
                std::string req_line = line_buf.substr(0, nl);
                line_buf.erase(0, nl + 1);
                if (!req_line.empty() && req_line.back() == '\r') {
                    req_line.pop_back();
                }
                if (req_line.empty()) {
                    continue;
                }
                std::string resp = dispatch_socket_request(std::move(req_line), running_);
                resp.push_back('\n');
                for (std::size_t sent = 0; sent < resp.size();) {
                    const ssize_t w = ::send(client_fd, resp.data() + sent, resp.size() - sent, MSG_NOSIGNAL);
                    if (w <= 0) {
                        client_alive = false;
                        break;
                    }
                    sent += static_cast<std::size_t>(w);
                }
                if (!client_alive) {
                    break;
                }
            }
        }
        ::close(client_fd);
    }
}

} // namespace baccan::ai
