#include "ai/mcp_server.hpp"

#include "audio/channel_strip.hpp"
#include "audio/engine_command.hpp"

#include <nlohmann/json.hpp>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstring>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace baccan::ai {

namespace {

using json = nlohmann::json;

const char* track_category_label(core::TrackCategory kind) noexcept {
    switch (kind) {
    case core::TrackCategory::Instrument:
        return "instrument";
    case core::TrackCategory::Audio:
        return "audio";
    case core::TrackCategory::Aux:
        return "aux";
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
    std::uint32_t       track_id{0};
    int                 slot_index{-1};
    audio::AudioDevice* device{nullptr};
};

std::optional<DeviceSlotRef> find_device_by_instance_id(
    const core::ProjectModel& project,
    const audio::AudioGraph&  graph,
    std::uint32_t             instance_id) {
    for (const auto& tm : project.tracks) {
        const audio::ChannelStrip* strip = graph.find_strip(tm.track_id);
        if (strip == nullptr) {
            continue;
        }
        if (const auto& inst_opt = tm.instrument;
            inst_opt.has_value() && inst_opt->instance_id == instance_id) {
            return DeviceSlotRef{tm.track_id, -1, strip->instrument()};
        }
        for (std::size_t idx = 0; idx < tm.inserts.size(); ++idx) {
            if (const auto& ins_opt = tm.inserts[idx];
                ins_opt.has_value() && ins_opt->instance_id == instance_id) {
                return DeviceSlotRef{tm.track_id, static_cast<int>(idx), strip->insert(idx)};
            }
        }
    }
    if (const audio::ChannelStrip* master = graph.master_strip(); master != nullptr) {
        for (std::size_t idx = 0; idx < project.master.inserts.size(); ++idx) {
            if (const auto& ins_opt = project.master.inserts[idx];
                ins_opt.has_value() && ins_opt->instance_id == instance_id) {
                return DeviceSlotRef{0U, static_cast<int>(idx), master->insert(idx)};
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
        {"time_sig_num", project.transport.time_sig_num},
        {"time_sig_den", project.transport.time_sig_den},
        {"loop_enabled", project.transport.loop_enabled},
        {"loop_start_beats", project.transport.loop_start_beats},
        {"loop_end_beats", project.transport.loop_end_beats},
        {"length_beats", max_beat},
        {"playing", tp.is_playing()},
        {"metronome_enabled", tp.metronome_enabled()},
        {"position_samples", tp.sample_position()},
        {"position_beats", tp.beat_position()},
        {"tracks", std::move(tracks_arr)},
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
        }
        clips_arr.push_back({
            {"clip_id", clip.clip_id},
            {"name", clip.name},
            {"kind", clip.kind == core::ClipKind::Midi ? "midi" : "audio"},
            {"start_beat", clip.start_beat},
            {"length_beats", clip.length_beats},
            {"notes", std::move(notes_arr)},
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
            slot_opt = DeviceSlotRef{instance_id, -1, s->instrument()};
        }
    }
    if (!slot_opt.has_value() || slot_opt->device == nullptr) {
        return std::nullopt;
    }

    const audio::AudioDevice& dev = *slot_opt->device;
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
            {"unit", info.unit},
            {"normalized_value", norm},
            {"default_normalized", info.default_normalized},
            {"display", std::string(info.name) + ": " + formatted.data()},
        });
    }

    return json{
        {"instance_id", instance_id},
        {"track_id", slot_opt->track_id},
        {"slot_index", slot_opt->slot_index},
        {"plugin_id", dev.id()},
        {"name", dev.name()},
        {"parameters", std::move(params_arr)},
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

json build_tools_list() {
    return json{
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
                {"description", "Creates a new Source (instrument/audio) or Aux Return track."},
                {"inputSchema", {
                    {"type", "object"},
                    {"required", json::array({"name", "kind"})},
                    {"properties", {
                        {"name", {{"type", "string"}}},
                        {"kind", {{"type", "string"}, {"enum", json::array({"instrument", "audio", "aux"})}}},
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
                        {"notes_array", {{"type", "array"}}},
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
                {"description", "Sets a normalized parameter [0.0, 1.0] on a plugin instance."},
                {"inputSchema", {
                    {"type", "object"},
                    {"required", json::array({"instance_id", "param_id", "normalized_value"})},
                    {"properties", {
                        {"instance_id", {{"type", "integer"}}},
                        {"param_id", {{"type", "integer"}}},
                        {"normalized_value", {{"type", "number"}}},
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
}

} // namespace

McpServer::McpServer(core::CommandBus& command_bus, audio::AudioEngine& audio_engine)
    : bus_(command_bus)
    , engine_(audio_engine) {
}

McpServer::~McpServer() {
    stop();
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
                {"version", "0.1.0-alpha"},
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
                    {"uri", "baccan://plugins/{instance_id}/parameters"},
                    {"name", "Plugin Parameters"},
                    {"mimeType", "application/json"},
                },
                {
                    {"uri", "baccan://mixer/routing"},
                    {"name", "Mixer Routing & Meters"},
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

        if (tool_name == "transport_set_state") {
            if (args.contains("bpm") && args["bpm"].is_number()) {
                const double bpm = std::clamp(args["bpm"].get<double>(), 20.0, 999.0);
                (void)bus_.set_transport_bpm(bpm, false);
                engine_.transport().set_bpm(bpm);
                engine_.submit_command(
                    audio::EngineCommand::make_bpm(static_cast<float>(bpm)));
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
            const std::uint32_t instance_id = args.value("instance_id", 0U);
            const std::uint32_t param_id    = args.value("param_id", 0U);
            const float norm_val            = std::clamp(
                args.value("normalized_value", 0.0F), 0.0F, 1.0F);

            auto slot_opt = find_device_by_instance_id(bus_.model(), engine_.graph(), instance_id);
            if (!slot_opt.has_value() && args.contains("track_id")) {
                const std::uint32_t tid = args.value("track_id", 1U);
                const int sidx          = args.value("slot_index", -1);
                slot_opt                = DeviceSlotRef{tid, sidx, nullptr};
            }
            if (!slot_opt.has_value()) {
                return make_jsonrpc_result(
                    id, make_tool_response({{"error", "Plugin instance_id not found"}}, true)).dump();
            }

            const bool ok = bus_.set_device_param(
                slot_opt->track_id, slot_opt->slot_index, param_id, norm_val, false);
            if (ok) {
                engine_.submit_command(audio::EngineCommand::make_device_param(
                    slot_opt->track_id,
                    static_cast<std::int8_t>(slot_opt->slot_index),
                    param_id,
                    norm_val));
            }
            return make_jsonrpc_result(id, make_tool_response({
                {"ok", ok},
                {"instance_id", instance_id},
                {"param_id", param_id},
                {"normalized_value", norm_val},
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

    socket_path_ = socket_path;
    std::error_code ec;
    if (socket_path_.has_parent_path()) {
        std::filesystem::create_directories(socket_path_.parent_path(), ec);
    }
    const std::string path_str = socket_path_.string();
    if (path_str.empty() || path_str.size() >= sizeof(sockaddr_un::sun_path)) {
        return false;
    }

    (void)::unlink(path_str.c_str());
    listen_fd_ = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (listen_fd_ < 0) {
        return false;
    }

    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, path_str.c_str(), path_str.size() + 1);

    if (::bind(listen_fd_, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0 ||
        ::listen(listen_fd_, 4) != 0) {
        ::close(listen_fd_);
        listen_fd_ = -1;
        (void)::unlink(path_str.c_str());
        return false;
    }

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
    if (!socket_path_.empty()) {
        (void)::unlink(socket_path_.string().c_str());
        socket_path_.clear();
    }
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
                std::string resp = handle_jsonrpc_message(req_line);
                resp.push_back('\n');
                (void)::send(client_fd, resp.data(), resp.size(), MSG_NOSIGNAL);
            }
        }
        ::close(client_fd);
    }
}

} // namespace baccan::ai
