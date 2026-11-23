#include "ai/mcp_server.hpp"
#include "audio/device_presets.hpp"
#include "core/user_presets.hpp"

#include "ai/ai_dsp_worker_pool.hpp"
#include "audio/channel_strip.hpp"
#include "audio/engine_command.hpp"
#include "audio/track_render.hpp"
#include "core/flp_import.hpp"
#include "core/midi_file.hpp"
#include "core/paths.hpp"
#include "core/wav_io.hpp"
#include "plugins/plugin_scanner.hpp"

#include <nlohmann/json.hpp>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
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

std::string make_param_slug(std::string_view name) {
    std::string slug;
    slug.reserve(name.size());
    bool prev_underscore = true;
    for (const char c : name) {
        const auto uc = static_cast<unsigned char>(c);
        if ((uc >= 'a' && uc <= 'z') || (uc >= '0' && uc <= '9')) {
            slug.push_back(c);
            prev_underscore = false;
        } else if (uc >= 'A' && uc <= 'Z') {
            slug.push_back(static_cast<char>(uc - 'A' + 'a'));
            prev_underscore = false;
        } else if (!prev_underscore) {
            slug.push_back('_');
            prev_underscore = true;
        }
    }
    if (!slug.empty() && slug.back() == '_') {
        slug.pop_back();
    }
    return slug;
}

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
    const std::string query_slug = make_param_slug(query);
    const std::uint32_t count = dev.param_count();
    for (std::uint32_t i = 0; i < count; ++i) {
        const audio::ParamInfo info = dev.param_info(i);
        if (equals_case_insensitive(info.name, query) ||
            make_param_slug(info.name) == query_slug) {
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

struct DeviceSlotRef {
    std::uint32_t                                 track_id{0};
    int                                           slot_index{-1};
    std::uint32_t                                 instance_id{0};
    std::string                                   plugin_id;
    audio::AudioDevice*                           device{nullptr};
    std::unique_ptr<audio::AudioDevice>           temp_device;
    std::vector<std::pair<std::uint32_t, float>>  model_params;
};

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
        {"length_beats", max_beat},
        {"markers", [&project]() {
             json arr = json::array();
             for (const core::MarkerModel& m : project.markers) {
                 arr.push_back({{"marker_id", m.marker_id}, {"beat", m.beat}, {"name", m.name},
                                {"color", m.color_rgba}});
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

std::optional<json> build_resource_track_detail(
    const core::ProjectModel& project,
    std::uint32_t             track_id) {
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
            {"notes", std::move(notes_arr)},
            {"controllers", [&] {
                json lanes = json::array();
                for (const auto& lane : clip.controllers) {
                    json pts = json::array();
                    for (const auto& pt : lane.points) {
                        pts.push_back({{"point_id", pt.point_id}, {"beat", pt.beat}, {"value", pt.value}});
                    }
                    lanes.push_back({{"kind", lane.kind == core::ControllerKind::PitchBend ? "pitch_bend" : "cc"},
                                     {"number", lane.number}, {"points", std::move(pts)}});
                }
                return lanes;
            }()},
            {"audio_path", clip.audio_path},
            {"source_offset_beats", clip.source_offset_beats},
            {"playback_rate", clip.playback_rate},
            {"preserve_pitch", clip.preserve_pitch},
        });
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
    const auto all_descs = plugins::PluginScanner::global().descriptors();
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
                    {"slug", make_param_slug(info.name)},
                    {"group", info.group != nullptr ? info.group : "General"},
                    {"unit", info.unit},
                    {"default_normalized", info.default_normalized},
                    {"default_display", formatted.data()},
                });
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
            {"slug", make_param_slug(info.name)},
            {"group", info.group != nullptr ? info.group : "General"},
            {"unit", info.unit},
            {"normalized_value", norm},
            {"default_normalized", info.default_normalized},
            {"display", std::string(info.name) + ": " + formatted.data()},
        });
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

/// Tool definition helper for the M22 editing tools.
json edit_tool(const char* name, const char* description, json properties, json required) {
    return json{
        {"name", name},
        {"description", description},
        {"inputSchema", {{"type", "object"}, {"required", std::move(required)}, {"properties", std::move(properties)}}},
    };
}

/// M22: clip and track editing tools (each is one undoable CommandBus step).
void append_edit_tools(json& tools) {
    const json integer{{"type", "integer"}};
    const json number{{"type", "number"}};
    const json clip_ref{{"type", "object"}, {"properties", {{"track_id", integer}, {"clip_id", integer}}}};
    tools.push_back(edit_tool("clip_split",
        "Splits a clip at an absolute timeline beat; returns the id of the new right-hand clip. "
        "MIDI notes crossing the cut continue in the right clip; audio keeps source continuity.",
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
    tools.push_back(edit_tool("clip_duplicate",
        "Duplicates clips on their own tracks, right after the selection (or shifted by offset_beats).",
        {{"clips", {{"type", "array"}, {"items", clip_ref}}}, {"offset_beats", number}},
        json::array({"clips"})));
    tools.push_back(edit_tool("clip_paste",
        "Copies clips to a position: they keep their relative spacing, the earliest one at at_beat; "
        "target_track_id (optional) puts them all on one track (MIDI -> instrument, audio -> audio).",
        {{"clips", {{"type", "array"}, {"items", clip_ref}}}, {"at_beat", number}, {"target_track_id", integer}},
        json::array({"clips", "at_beat"})));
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
        "expression, 64 = sustain) or pitch_bend; `points` are {beat (relative to the clip), value} with "
        "value 0..1 (CC 0..127; pitch bend 0.5 = centre). Replaces the whole lane; an empty list removes "
        "it. The instrument receives the events during playback (the built-in synth uses mod wheel, "
        "sustain and pitch bend; CLAP / VST3 plugins receive them as MIDI). One undo step.",
        {{"track_id", integer}, {"clip_id", integer}, {"kind", {{"type", "string"}, {"enum", json::array({"cc", "pitch_bend"})}}},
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
        "Bounce in place: renders a Source track (after inserts, before fader) into an audio clip on a "
        "new Audio track right after it (same fader, pan, output and sends) and mutes the original. "
        "Returns new_track_id. One undo step.",
        {{"track_id", integer}, {"tail_beats", number}}, json::array({"track_id"})));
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
        "Moves a track to a zero-based index within its group (source tracks stay before aux tracks).",
        {{"track_id", integer}, {"to_index", integer}}, json::array({"track_id", "to_index"})));
    tools.push_back(edit_tool("plugin_list_presets",
        "Lists the factory presets and the user presets of the plugin in a slot (track_id + slot_index "
        "or instance_id).",
        {{"track_id", integer}, {"slot_index", integer}, {"instance_id", integer}}, json::array()));
    tools.push_back(edit_tool("plugin_save_preset",
        "Saves the current settings of a plugin (parameters, plus the plugin state for third-party "
        "plugins) as a user preset named `name`; saving over an existing name replaces it.",
        {{"track_id", integer}, {"slot_index", integer}, {"instance_id", integer}, {"name", {{"type", "string"}}}},
        json::array({"name"})));
    tools.push_back(edit_tool("plugin_delete_preset", "Deletes a user preset of the plugin in a slot.",
        {{"track_id", integer}, {"slot_index", integer}, {"instance_id", integer}, {"name", {{"type", "string"}}}},
        json::array({"name"})));
    tools.push_back(edit_tool("track_duplicate",
        "Duplicates a source track with its instrument, effects (state included), clips, automation and sends.",
        {{"track_id", integer}}, json::array({"track_id"})));
    tools.push_back(edit_tool("track_set_color", "Sets a track colour (0xRRGGBBAA).",
        {{"track_id", integer}, {"color_rgba", integer}}, json::array({"track_id", "color_rgba"})));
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
                    }},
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
                            {"description", "Items: pitch, velocity, start_beat, length_beats and optional "
                                            "bend_start / bend_end (glide, semitones)."}}},
                    }},
                }},
            },
            {
                {"name", "clip_create_audio"},
                {"description",
                 "Imports a WAV file as an Audio Clip on an Audio track. length_beats defaults to the "
                 "file duration at the current tempo; source_offset_beats skips into the file."},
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
                {"description", "Loads a built-in, CLAP, or VST3 plugin into a track's instrument or FX insert slot."},
                {"inputSchema", {
                    {"type", "object"},
                    {"required", json::array({"track_id", "slot_role", "plugin_id"})},
                    {"properties", {
                        {"track_id", {{"type", "integer"}}},
                        {"slot_role", {{"type", "string"}, {"enum", json::array({"instrument", "insert_fx"})}}},
                        {"slot_index", {{"type", "integer"}}},
                        {"plugin_id", {{"type", "string"}}},
                    }},
                }},
            },
            {
                {"name", "plugin_set_param"},
                {"description", "Sets a normalized parameter [0.0, 1.0] on a plugin instance by numeric param_id or human/slug param_name."},
                {"inputSchema", {
                    {"type", "object"},
                    {"required", json::array({"normalized_value"})},
                    {"properties", {
                        {"instance_id", {{"type", "integer"}}},
                        {"track_id", {{"type", "integer"}}},
                        {"slot_role", {{"type", "string"}, {"enum", json::array({"instrument", "insert_fx"})}}},
                        {"slot_index", {{"type", "integer"}}},
                        {"param_id", {{"type", "integer"}}},
                        {"param_name", {{"type", "string"}}},
                        {"normalized_value", {{"type", "number"}}},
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
                        {"params", {{"description", "Object mapping param_name/slug -> normalized_value, or array of {param_id|param_name, normalized_value}"}}},
                    }},
                }},
            },
            {
                {"name", "plugin_load_preset"},
                {"description", "Loads a factory preset (by preset_index or preset_name) on a first-party Baccan plugin instance in a single CommandBus undo step."},
                {"inputSchema", {
                    {"type", "object"},
                    {"properties", {
                        {"instance_id", {{"type", "integer"}}},
                        {"track_id", {{"type", "integer"}}},
                        {"slot_role", {{"type", "string"}, {"enum", json::array({"instrument", "insert_fx"})}}},
                        {"slot_index", {{"type", "integer"}}},
                        {"preset_index", {{"type", "integer"}}},
                        {"preset_name", {{"type", "string"}}},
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
                {"description", "Updates fader gain_db, pan, mute, or solo on a track channel strip."},
                {"inputSchema", {
                    {"type", "object"},
                    {"required", json::array({"track_id"})},
                    {"properties", {
                        {"track_id", {{"type", "integer"}}},
                        {"gain_db", {{"type", "number"}}},
                        {"pan", {{"type", "number"}}},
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
                        {"gain_db", {{"type", "number"}}},
                        {"pre_fader", {{"type", "boolean"}}},
                    }},
                }},
            },
            {
                {"name", "automation_set_lane"},
                {"description", "Creates or replaces a piecewise-linear automation curve for Track Volume (gain_db), Pan (pan), or any plugin parameter (by param_id or param_name/slug) in a single CommandBus undo step."},
                {"inputSchema", {
                    {"type", "object"},
                    {"required", json::array({"track_id", "target", "points"})},
                    {"properties", {
                        {"track_id", {{"type", "integer"}}},
                        {"target", {{"type", "string"}, {"enum", json::array({"gain_db", "pan", "device_param"})}}},
                        {"slot_role", {{"type", "string"}, {"enum", json::array({"instrument", "insert_fx"})}}},
                        {"slot_index", {{"type", "integer"}}},
                        {"param_id", {{"type", "integer"}}},
                        {"param_name", {{"type", "string"}}},
                        {"enabled", {{"type", "boolean"}}},
                        {"points", {{"type", "array"}}},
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
                 "Separates an Audio Clip into 3 stems (Bass, Mid/Harmonic, High/Percussive), exports WAV files, and creates 3 undoable Audio tracks/clips."},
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
    return result;
}

} // namespace

McpServer::McpServer(core::CommandBus& command_bus, audio::AudioEngine& audio_engine)
    : bus_(command_bus)
    , engine_(audio_engine) {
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

std::string McpServer::handle_jsonrpc_message(std::string_view request_json) {
    const std::scoped_lock lock(dispatch_mutex_);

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
            })},
        }).dump();
    }

    if (method == "resources/read") {
        const std::string uri = params.value("uri", std::string{});
        std::optional<json> payload;

        if (uri == "baccan://project/summary") {
            payload = build_resource_project_summary(bus_.model(), engine_);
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
            const auto& m = engine_.master_analysis().loudness();
            const auto num = [](double v) -> json { return std::isinf(v) ? json(nullptr) : json(v); };
            json bands = json::array();
            const auto& sp = engine_.master_analysis().spectrum_db();
            for (std::size_t i = 0; i < sp.size(); ++i) {
                bands.push_back({{"hz", audio::MasterAnalysis::band_frequency(i)}, {"db", sp[i]}});
            }
            payload = json{
                {"momentary_lufs", num(m.momentary())},
                {"short_term_lufs", num(m.short_term())},
                {"integrated_lufs", num(m.integrated())},
                {"loudness_range_lu", m.loudness_range()},
                {"true_peak_dbtp", num(m.true_peak_db())},
                {"sample_peak_dbfs", num(m.sample_peak_db())},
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
        } else if (uri == "baccan://plugins/catalog") {
            payload = build_resource_plugins_catalog();
        } else if (uri.starts_with("baccan://tracks/")) {
            const std::string_view id_part = std::string_view(uri).substr(16);
            if (const auto tid = parse_u32(id_part); tid.has_value()) {
                payload = build_resource_track_detail(bus_.model(), *tid);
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
        return make_jsonrpc_result(id, build_tools_list()).dump();
    }

    if (method == "tools/call") {
        const std::string tool_name = params.value("name", std::string{});
        const json args = params.value("arguments", json::object());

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

        if (tool_name == "transport_set_state") {
            if (args.contains("bpm") && args["bpm"].is_number()) {
                const double bpm = std::clamp(args["bpm"].get<double>(), 20.0, 999.0);
                (void)bus_.set_transport_bpm(bpm, false); // tempo reaches the engine through the plan
            }
            if (args.contains("position_beats") && args["position_beats"].is_number()) {
                const double pos_beats = std::max(0.0, args["position_beats"].get<double>());
                const auto samples = engine_.transport().beats_to_samples(pos_beats);
                engine_.transport().set_sample_position(samples);
                engine_.submit_command(audio::EngineCommand::make_seek_samples(samples));
            }
            if (args.contains("playing") && args["playing"].is_boolean()) {
                const bool play = args["playing"].get<bool>();
                engine_.transport().set_playing(play);
                engine_.submit_command(audio::EngineCommand::make_play(play));
            }
            return make_jsonrpc_result(id, make_tool_response({
                {"ok", true},
                {"bpm", bus_.model().transport.bpm},
                {"playing", engine_.transport().is_playing()},
            })).dump();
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

            std::vector<core::MidiNote> notes;
            if (args.contains("notes_array") && args["notes_array"].is_array()) {
                std::uint32_t next_nid = 1U;
                for (const auto& item : args["notes_array"]) {
                    if (!item.is_object()) {
                        continue;
                    }
                    core::MidiNote n{};
                    n.note_id      = next_nid++;
                    n.pitch        = static_cast<std::uint8_t>(
                        std::clamp(item.value("pitch", 60), 0, 127));
                    n.velocity     = static_cast<std::uint8_t>(
                        std::clamp(item.value("velocity", 100), 1, 127));
                    n.start_beat   = std::max(0.0, item.value("start_beat", 0.0));
                    n.length_beats = std::max(0.05, item.value("length_beats", 1.0));
                    n.bend_start = std::clamp(item.value("bend_start", 0.0F), -core::kMaxGlideSemitones,
                                              core::kMaxGlideSemitones);
                    n.bend_end = std::clamp(item.value("bend_end", 0.0F), -core::kMaxGlideSemitones,
                                            core::kMaxGlideSemitones);
                    notes.push_back(n);
                }
            }
            const std::uint32_t clip_id =
                bus_.create_midi_clip(track_id, name, start_beat, length_beats, std::move(notes));
            return make_jsonrpc_result(id, make_tool_response({
                {"ok", clip_id != 0U},
                {"clip_id", clip_id},
                {"track_id", track_id},
            }, clip_id == 0U)).dump();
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
                    {{"error", "Cannot read WAV file: " + audio_path}}, true)).dump();
            }
            const core::TempoMap tempo = bus_.model().transport.tempo_map();
            const double file_seconds = static_cast<double>(buf->frame_count()) /
                                        static_cast<double>(buf->sample_rate);
            // beats the file spans from the clip start (follows the tempo map, D-017)
            const double file_beats =
                tempo.beat_at_seconds(tempo.seconds_at(start_beat) + file_seconds) - start_beat;
            const double rate = std::clamp(args.value("playback_rate", 1.0), 0.25, 4.0);
            const double offset_seconds = offset_beats * 60.0 / tempo.base_bpm();
            const double length_beats =
                args.contains("length_beats") && args["length_beats"].is_number()
                    ? args["length_beats"].get<double>()
                    : std::max(0.25, tempo.beat_at_seconds(tempo.seconds_at(start_beat) +
                                                           std::max(0.0, file_seconds - offset_seconds) / rate) -
                                         start_beat);
            const std::string name = args.value(
                "name", std::filesystem::path(audio_path).stem().string());
            const std::uint32_t clip_id = bus_.create_audio_clip(
                track_id, name, start_beat, length_beats, audio_path, std::move(buf), offset_beats,
                rate, args.value("preserve_pitch", true));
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
            const double e = std::max(s + 0.25, args.value("end_beat", tp.loop_end_beats));
            const bool ok = bus_.set_transport_loop(en, s, e);
            engine_.submit_command(audio::EngineCommand::make_loop(en, static_cast<float>(s),
                                                                   static_cast<float>(e)));
            return make_jsonrpc_result(id, make_tool_response({
                {"ok", ok}, {"enabled", en}, {"start_beat", s}, {"end_beat", e},
            }, !ok)).dump();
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
            const bool ok = bus_.update_marker(mid, args.value("beat", m->beat),
                                               args.value("name", m->name),
                                               args.value("color", m->color_rgba));
            return make_jsonrpc_result(id, make_tool_response({{"ok", ok}}, !ok)).dump();
        }

        if (tool_name == "marker_delete") {
            const bool ok = bus_.delete_marker(args.value("marker_id", 0U));
            return make_jsonrpc_result(id, make_tool_response({{"ok", ok}}, !ok)).dump();
        }

        if (tool_name == "settings_set") {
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
            std::string err;
            const bool ok = settings_setter_(patch.dump(), err);
            json out{{"ok", ok}};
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
        if (tool_name == "clip_split") {
            const std::uint32_t right = bus_.split_clip(args.value("track_id", 0U), args.value("clip_id", 0U),
                                                         args.value("at_beat", 0.0));
            return make_jsonrpc_result(id, make_tool_response({{"ok", right != 0U}, {"new_clip_id", right}}, right == 0U)).dump();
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
        if (tool_name == "clip_rename") {
            const bool ok = bus_.rename_clip(args.value("track_id", 0U), args.value("clip_id", 0U),
                                             args.value("name", std::string{}));
            return make_jsonrpc_result(id, make_tool_response({{"ok", ok}}, !ok)).dump();
        }
        if (tool_name == "clip_trim_start") {
            const bool ok = bus_.trim_clip_start(args.value("track_id", 0U), args.value("clip_id", 0U),
                                                 args.value("new_start_beat", 0.0));
            return make_jsonrpc_result(id, make_tool_response({{"ok", ok}}, !ok)).dump();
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
            std::vector<std::uint32_t> note_ids;
            if (args.contains("note_ids") && args["note_ids"].is_array()) {
                for (const auto& n : args["note_ids"]) {
                    note_ids.push_back(n.get<std::uint32_t>());
                }
            }
            const std::uint32_t q_track = args.value("track_id", 0U);
            const std::uint32_t q_clip = args.value("clip_id", 0U);
            const core::ClipModel* q = bus_.model().find_clip(q_track, q_clip);
            const bool valid = q != nullptr && q->kind == core::ClipKind::Midi && args.value("grid_beats", 0.25) > 0.0;
            // "ok" means the request was valid; "changed" is false when every note was already on the grid.
            const bool changed = valid && bus_.quantize_notes(q_track, q_clip, note_ids, args.value("grid_beats", 0.25),
                                                              args.value("strength", 1.0F));
            return make_jsonrpc_result(id, make_tool_response({{"ok", valid}, {"changed", changed}}, !valid)).dump();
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
            const bool bend = args.value("kind", std::string{"cc"}) == "pitch_bend";
            const bool ok = bus_.set_controller_lane(
                args.value("track_id", 0U), args.value("clip_id", 0U),
                bend ? core::ControllerKind::PitchBend : core::ControllerKind::CC,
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
            const std::uint32_t copy = audio::bounce_track(bus_, tid, dir, sr, tail);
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
            const auto files = audio::export_stems(bus_.model(), dir, opt);
            json names = json::array();
            for (const auto& f : files) {
                names.push_back(f.string());
            }
            return make_jsonrpc_result(id, make_tool_response({{"ok", !files.empty()}, {"directory", dir.string()},
                                                               {"files", std::move(names)}}, files.empty())).dump();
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
            const bool ok = bus_.move_track(args.value("track_id", 0U), args.value("to_index", 0U));
            return make_jsonrpc_result(id, make_tool_response({{"ok", ok}}, !ok)).dump();
        }
        if (tool_name == "track_duplicate") {
            const std::uint32_t track_to_copy = args.value("track_id", 0U);
            const std::uint32_t copy = bus_.duplicate_track(track_to_copy, engine_.graph().capture_track_plugin_states(track_to_copy));
            return make_jsonrpc_result(id, make_tool_response({{"ok", copy != 0U}, {"new_track_id", copy}}, copy == 0U)).dump();
        }
        if (tool_name == "track_set_color") {
            const bool ok = bus_.set_track_color(args.value("track_id", 0U), args.value("color_rgba", 0U));
            return make_jsonrpc_result(id, make_tool_response({{"ok", ok}}, !ok)).dump();
        }

        if (tool_name == "track_rename") {
            const bool ok = bus_.rename_track(args.value("track_id", 0U),
                                              args.value("name", std::string{}));
            return make_jsonrpc_result(id, make_tool_response({{"ok", ok}}, !ok)).dump();
        }

        if (tool_name == "track_remove") {
            const bool ok = bus_.remove_track(args.value("track_id", 0U));
            return make_jsonrpc_result(id, make_tool_response({{"ok", ok}}, !ok)).dump();
        }

        if (tool_name == "plugin_load") {
            const std::uint32_t track_id = args.value("track_id", 0U);
            const std::string slot_role  = args.value("slot_role", std::string{"instrument"});
            const int slot_index         = (slot_role == "instrument")
                                               ? -1
                                               : args.value("slot_index", 0);
            const std::string plugin_id  = args.value("plugin_id", std::string{});

            const bool ok = bus_.load_device(track_id, slot_index, plugin_id);
            std::uint32_t instance_id = 0U;
            if (ok) {
                if (const core::TrackModel* tm = bus_.model().find_track(track_id); tm != nullptr) {
                    if (slot_index == -1) {
                        if (const auto& inst_opt = tm->instrument; inst_opt.has_value()) {
                            instance_id = inst_opt->instance_id;
                        }
                    } else if (slot_index >= 0 &&
                               static_cast<std::size_t>(slot_index) < tm->inserts.size()) {
                        if (const auto& ins_opt = tm->inserts[static_cast<std::size_t>(slot_index)];
                            ins_opt.has_value()) {
                            instance_id = ins_opt->instance_id;
                        }
                    }
                }
            }
            return make_jsonrpc_result(id, make_tool_response({
                {"ok", ok},
                {"track_id", track_id},
                {"slot_index", slot_index},
                {"plugin_id", plugin_id},
                {"instance_id", instance_id},
            }, !ok)).dump();
        }

        if (tool_name == "plugin_set_param") {
            const float norm_val = std::clamp(
                args.value("normalized_value", 0.0F), 0.0F, 1.0F);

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

            const bool ok = bus_.set_device_param(
                slot_opt->track_id, slot_opt->slot_index, param_id, norm_val, false);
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
            return make_jsonrpc_result(id, make_tool_response({
                {"ok", ok},
                {"instance_id", slot_opt->instance_id},
                {"track_id", slot_opt->track_id},
                {"slot_index", slot_opt->slot_index},
                {"param_id", param_id},
                {"param_name", param_name_str},
                {"normalized_value", norm_val},
                {"display", display_val},
            }, !ok)).dump();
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
            const json& pjson = args["params"];
            if (pjson.is_object()) {
                for (auto it = pjson.begin(); it != pjson.end(); ++it) {
                    if (!it.value().is_number()) {
                        continue;
                    }
                    const float val = std::clamp(it.value().get<float>(), 0.0F, 1.0F);
                    if (auto pid = parse_u32(it.key()); pid.has_value()) {
                        batch.emplace_back(*pid, val);
                    } else if (auto named_id = resolve_param_id_by_name(*dev_ptr, it.key());
                               named_id.has_value()) {
                        batch.emplace_back(*named_id, val);
                    }
                }
            } else if (pjson.is_array()) {
                for (const auto& item : pjson) {
                    if (!item.is_object() || !item.contains("normalized_value")) {
                        continue;
                    }
                    const float val = std::clamp(
                        item.value("normalized_value", 0.0F), 0.0F, 1.0F);
                    if (item.contains("param_id") && item["param_id"].is_number_unsigned()) {
                        batch.emplace_back(item["param_id"].get<std::uint32_t>(), val);
                    } else if (item.contains("param_name") && item["param_name"].is_string()) {
                        if (auto named_id = resolve_param_id_by_name(
                                *dev_ptr, item["param_name"].get<std::string>());
                            named_id.has_value()) {
                            batch.emplace_back(*named_id, val);
                        }
                    }
                }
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
            return make_jsonrpc_result(id, make_tool_response({
                {"ok", ok},
                {"instance_id", slot_opt->instance_id},
                {"track_id", slot_opt->track_id},
                {"slot_index", slot_opt->slot_index},
                {"updated_count", batch.size()},
            }, !ok)).dump();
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
                if (auto proto = plugins::PluginScanner::global().create_device(slot_opt->plugin_id, false)) {
                    for (std::uint32_t i = 0; i < proto->preset_count(); ++i) {
                        factory.push_back({{"index", i}, {"name", proto->preset_name(i)}});
                    }
                }
                json user = json::array();
                for (const auto& info : core::list_user_presets(slot_opt->plugin_id)) {
                    user.push_back({{"name", info.name}});
                }
                return make_jsonrpc_result(id, make_tool_response({
                    {"ok", true}, {"plugin_id", slot_opt->plugin_id}, {"factory", factory}, {"user", user}})).dump();
            }
            if (tool_name == "plugin_save_preset") {
                audio::AudioDevice* dev = ensure_slot_device(*slot_opt);
                std::string err;
                std::filesystem::path file;
                if (dev != nullptr && !name.empty()) {
                    file = core::save_user_preset(audio::capture_user_preset(*dev, slot_opt->plugin_id, name), &err);
                }
                const bool ok = !file.empty();
                return make_jsonrpc_result(id, make_tool_response({
                    {"ok", ok}, {"name", name}, {"path", file.string()}, {"error", err}}, !ok)).dump();
            }
            const auto file = core::find_user_preset(slot_opt->plugin_id, name);
            const bool ok = !file.empty() && core::delete_user_preset(file);
            return make_jsonrpc_result(id, make_tool_response({{"ok", ok}, {"name", name}}, !ok)).dump();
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
        if (tool_name == "plugin_load_preset") {
            auto slot_opt = resolve_device_slot(bus_.model(), engine_.graph(), args);
            if (!slot_opt.has_value()) {
                return make_jsonrpc_result(
                    id, make_tool_response({{"error", "Plugin instance or track slot not found"}}, true)).dump();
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
                const std::string query = args["preset_name"].get<std::string>();
                for (std::uint32_t i = 0; i < proto->preset_count(); ++i) {
                    const char* pname = proto->preset_name(i);
                    if (equals_case_insensitive(pname, query) ||
                        make_param_slug(pname) == make_param_slug(query) ||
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

            const float gain_db = has_gain ? args["gain_db"].get<float>() : 0.0F;
            const float pan     = has_pan ? args["pan"].get<float>() : 0.0F;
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
                        st->gain_db = std::clamp(gain_db, -60.0F, 6.0F);
                        changed     = true;
                    }
                    if (has_pan) {
                        st->pan = std::clamp(pan, -1.0F, 1.0F);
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
                                     core::gain_db_to_automation_norm(std::clamp(gain_db, -60.0F, 6.0F)));
                }
                if (has_pan) {
                    bus_.notify_edit(core::AutomationTargetKind::StripPan, track_id, -1, 0,
                                     core::pan_to_automation_norm(std::clamp(pan, -1.0F, 1.0F)));
                }
            }
            return make_jsonrpc_result(id, make_tool_response({
                {"ok", ok},
                {"track_id", track_id},
            }, !ok)).dump();
        }

        if (tool_name == "send_set_routing") {
            const std::uint32_t src_id = args.value("source_track_id", 0U);
            const std::uint32_t aux_id = args.value("aux_track_id", 0U);
            const auto send_idx        = static_cast<std::size_t>(
                std::clamp(args.value("send_index", 0), 0, 7));
            const bool enabled         = args.value("enabled", true);
            const float gain_db        = args.value("gain_db", -6.0F);
            const bool pre_fader       = args.value("pre_fader", false);

            const bool ok =
                bus_.configure_send(src_id, send_idx, aux_id, gain_db, pre_fader, enabled, false);
            return make_jsonrpc_result(id, make_tool_response({
                {"ok", ok},
                {"source_track_id", src_id},
                {"aux_track_id", aux_id},
                {"send_index", send_idx},
                {"enabled", enabled},
                {"gain_db", gain_db},
                {"pre_fader", pre_fader},
            }, !ok)).dump();
        }

        if (tool_name == "automation_set_lane") {
            const std::uint32_t track_id = args.value("track_id", 0U);
            const std::string target_str = args.value("target", std::string{"gain_db"});
            const bool enabled = args.value("enabled", true);

            core::AutomationTargetKind target_kind = core::AutomationTargetKind::StripGain;
            int slot_index = -1;
            std::uint32_t param_id = 0U;
            if (const auto err = resolve_param_target(args, target_str, target_kind, slot_index, param_id);
                err.has_value()) {
                return make_jsonrpc_result(id, make_tool_response({{"error", *err}}, true)).dump();
            }

            std::vector<std::pair<double, float>> pts;
            if (args.contains("points") && args["points"].is_array()) {
                for (const auto& item : args["points"]) {
                    if (!item.is_object()) {
                        continue;
                    }
                    const double beat = std::max(0.0, item.value("beat", 0.0));
                    const float val = std::clamp(item.value("value", 0.5F), 0.0F, 1.0F);
                    pts.emplace_back(beat, val);
                }
            }

            const std::uint32_t lane_id = bus_.set_automation_lane_points(
                track_id, target_kind, slot_index, param_id, pts, enabled);
            return make_jsonrpc_result(id, make_tool_response({
                {"ok", lane_id != 0U},
                {"track_id", track_id},
                {"lane_id", lane_id},
                {"target", target_str},
                {"slot_index", slot_index},
                {"param_id", param_id},
                {"point_count", pts.size()},
            }, lane_id == 0U)).dump();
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
            if (buf == nullptr || buf->frame_count() == 0U) {
                return make_jsonrpc_result(id, make_tool_response({
                    {"ok", false},
                    {"error", "Audio clip buffer is empty or unreadable"},
                }, true)).dump();
            }

            const std::string base_name = src_clip->name;
            const double start_beat = src_clip->start_beat;
            const double dur_beats = std::max(0.25, src_clip->length_beats);
            const StemSeparationResult separated = AiDspWorkerPool::separate_audio_stems(*buf);

            const std::filesystem::path stems_dir =
                out_dir_str.empty() ? (core::config_dir() / "stems")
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
                    stem_tid, stem_title, start_beat, dur_beats, wav_path.string(), spec.buffer);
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
                        if (eq_slot >= 0) {
                            const std::vector<std::pair<std::uint32_t, float>> eq_params{
                                {0U, adj.eq_low_norm},
                                {1U, adj.eq_mid_norm},
                                {2U, adj.eq_high_norm},
                            };
                            (void)bus_.set_device_params_batch(adj.track_id, eq_slot, eq_params);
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
            const bool ok = bus_.undo();
            return make_jsonrpc_result(id, make_tool_response({
                {"ok", ok},
                {"undo_count", bus_.undo_count()},
                {"redo_count", bus_.redo_count()},
            }, !ok)).dump();
        }

        if (tool_name == "command_redo") {
            const bool ok = bus_.redo();
            return make_jsonrpc_result(id, make_tool_response({
                {"ok", ok},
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
        const int probe = ::socket(AF_UNIX, SOCK_STREAM, 0);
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

    listen_fd_ = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (listen_fd_ < 0) {
        return false;
    }

    if (::bind(listen_fd_, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0 ||
        ::listen(listen_fd_, 4) != 0) {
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
        ::close(listen_fd_);
        listen_fd_ = -1;
    }
    if (service_thread_.joinable()) {
        service_thread_.join();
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
        std::shared_ptr<PendingRequest> req;
        {
            const std::scoped_lock lock(pending_mutex_);
            if (pending_.empty()) {
                break;
            }
            req = std::move(pending_.front());
            pending_.pop_front();
        }
        req->response.set_value(handle_jsonrpc_message(req->request));
        ++processed;
    }
    return processed;
}

std::string McpServer::dispatch_socket_request(std::string request_json,
                                               const std::atomic<bool>& transport_alive) {
    if (!main_thread_dispatch_.load(std::memory_order_acquire)) {
        return handle_jsonrpc_message(request_json);
    }
    auto req = std::make_shared<PendingRequest>();
    req->request = std::move(request_json);
    std::future<std::string> fut = req->response.get_future();
    {
        const std::scoped_lock lock(pending_mutex_);
        pending_.push_back(req);
    }
    if (wake_) {
        wake_();
    }
    while (fut.wait_for(std::chrono::milliseconds(50)) != std::future_status::ready) {
        if (!transport_alive.load(std::memory_order_acquire)) {
            const std::scoped_lock lock(pending_mutex_);
            const auto it = std::ranges::find(pending_, req);
            if (it != pending_.end()) {
                pending_.erase(it);
                return make_jsonrpc_error(nullptr, -32000, "MCP server stopped").dump();
            }
            // Already taken by the main thread: wait for its answer.
        }
    }
    return fut.get();
}

void McpServer::run_stdio_loop(std::istream& in, std::ostream& out) {
    std::string line;
    while (std::getline(in, line)) {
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
        const int client_fd = ::accept(listen_fd_, nullptr, nullptr);
        if (client_fd < 0) {
            continue;
        }

        std::string line_buf;
        std::array<char, 1024> read_buf{};
        while (running_.load(std::memory_order_acquire)) {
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
                (void)::send(client_fd, resp.data(), resp.size(), MSG_NOSIGNAL);
            }
        }
        ::close(client_fd);
    }
}

} // namespace baccan::ai
