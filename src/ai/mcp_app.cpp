#include "ai/mcp_app.hpp"

#include "ai/mcp_refusals.hpp"
#include "baccan_fx/meter.hpp"
#include "core/audio_edit.hpp"
#include "core/clip_channels.hpp"
#include "core/pitch_edit.hpp"
#include "core/project_io.hpp"
#include "core/wav_io.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <system_error>
#include <utility>

namespace baccan::ai {
namespace {

using nlohmann::json;

constexpr std::array<std::string_view, 7> kTools{"transport_panic",  "audio_preview",        "autosave_recover",
                                                 "autosave_discard", "extension_action_run", "plugin_scan",
                                                 "analyzer_read"};

AppReply fail(std::string why) {
    return {json{{"ok", false}, {"error", std::move(why)}}, true};
}

std::optional<std::uint64_t> whole(const json& args, const char* key) {
    const auto it = args.find(key);
    if (it == args.end() || !it->is_number_unsigned()) {
        return std::nullopt;
    }
    return it->get<std::uint64_t>();
}

AppReply panic(const json& args, AppContext& ctx) {
    const core::ProjectModel& project = ctx.bus.model();
    std::vector<std::uint32_t> tracks;
    if (args.contains("track_id")) {
        const auto id = whole(args, "track_id");
        const core::TrackModel* t = id ? project.find_track(static_cast<std::uint32_t>(*id)) : nullptr;
        if (t == nullptr || t->kind != core::TrackCategory::Instrument) {
            return fail("track_id must name an instrument track (omit it for all of them)");
        }
        tracks.push_back(t->track_id);
    } else {
        for (const core::TrackModel& t : project.tracks) {
            if (t.kind == core::TrackCategory::Instrument) {
                tracks.push_back(t.track_id);
            }
        }
    }
    bool sent = true;
    for (const std::uint32_t id : tracks) {
        sent = ctx.engine.submit_command(audio::EngineCommand::make_all_notes_off(id)) && sent;
    }
    ctx.engine.stop_audition();
    if (!sent) {
        return fail("the audio engine's queue is full: try again");
    }
    return {json{{"ok", true}, {"tracks", tracks}, {"preview_stopped", true}}, false};
}

AppReply preview(const json& args, AppContext& ctx) {
    const auto stop = args.find("stop");
    const bool stopping = stop != args.end() && stop->is_boolean() && stop->get<bool>();
    const bool has_path = args.contains("path");
    const bool has_clip = args.contains("clip_id");
    if (static_cast<int>(stopping) + static_cast<int>(has_path) + static_cast<int>(has_clip) != 1) {
        return fail("give one of: path (an audio file), track_id and clip_id (an audio clip), or stop: true");
    }
    if (stopping) {
        const bool was = ctx.engine.is_auditioning();
        ctx.engine.stop_audition();
        return {json{{"ok", true}, {"stopped", was}}, false};
    }
    // Without an audio device nothing reaches a speaker: the reply says so. A running device does not
    // mean someone heard it.
    const bool device = !ctx.engine.is_simulated();
    if (has_path) {
        const auto& path = args["path"];
        if (!path.is_string() || path.get<std::string>().empty()) {
            return fail("path is the audio file to play");
        }
        std::error_code ec;
        const std::filesystem::path file = std::filesystem::absolute(path.get<std::string>(), ec);
        std::shared_ptr<const core::AudioClipBuffer> audio = core::load_audio_file(file);
        if (audio == nullptr || audio->frame_count() == 0) {
            return fail("cannot read audio from " + file.string());
        }
        const double seconds = static_cast<double>(audio->frame_count()) / std::max(1U, audio->sample_rate);
        ctx.engine.start_audition(std::move(audio), 0.85F);
        return {json{{"ok", true}, {"playing", file.string()}, {"seconds", seconds}, {"audio_device", device}}, false};
    }
    const auto track = whole(args, "track_id");
    const auto clip_id = whole(args, "clip_id");
    const core::ClipModel* clip =
        track && clip_id ? ctx.bus.model().find_clip(static_cast<std::uint32_t>(*track),
                                                     static_cast<std::uint32_t>(*clip_id))
                         : nullptr;
    if (clip == nullptr) {
        return fail(explain_refusal("audio_preview", args, ctx.bus));
    }
    if (clip->kind != core::ClipKind::Audio || clip->audio_buffer == nullptr) {
        return fail("only an audio clip with its audio loaded can be previewed (transport_audition plays a note)");
    }
    const auto source = core::clip_source_audio(*clip, ctx.bus.model().source_dir);
    if (source == nullptr || source->frame_count() == 0) {
        return fail("the clip's audio cannot be read");
    }
    const core::TempoMap tempo = ctx.bus.model().transport.tempo_map();
    const core::ClipAudioRegion region = core::clip_audio_region(*clip, tempo, source->frame_count());
    const std::uint64_t length = region.length();
    if ((args.contains("start") && !whole(args, "start")) || (args.contains("end") && !whole(args, "end"))) {
        return fail("start and end are samples of the clip, counted from the first one it plays");
    }
    const std::uint64_t start = whole(args, "start").value_or(0);
    const std::uint64_t end = whole(args, "end").value_or(length);
    if (start >= end || end > length) {
        return fail("give start before end, both within the clip's " + std::to_string(length) + " samples");
    }
    // The way the Pitch Editor's "Hear" reads the clip: through its live render when it has one.
    const core::ClipTuneMap map = core::clip_tune_map(*clip, tempo);
    const core::AudioClipBuffer& buffer = *clip->audio_buffer;
    const auto frame_at = [&](std::uint64_t position) {
        const double source_s = map.offset_s + static_cast<double>(position) / std::max(1U, region.sample_rate);
        const double buffer_s = source_s / map.buffer_scale;
        return static_cast<std::size_t>(
            std::clamp(buffer_s * buffer.sample_rate, 0.0, static_cast<double>(buffer.frame_count())));
    };
    const std::shared_ptr<audio::TuneSlot> slot =
        ctx.renderer != nullptr
            ? ctx.renderer->slot(static_cast<std::uint32_t>(*track), static_cast<std::uint32_t>(*clip_id))
            : nullptr;
    const bool was_playing = ctx.engine.transport().is_playing();
    ctx.engine.submit_command(audio::EngineCommand::make_play(false)); // the clip is heard alone
    ctx.engine.start_clip_audition(clip->audio_buffer, slot, frame_at(start), frame_at(end),
                                   map.rate / map.buffer_scale, std::pow(10.0F, clip->gain_db / 20.0F));
    return {json{{"ok", true},
                 {"playing", clip->name},
                 {"start", start},
                 {"end", end},
                 {"pitch_edits_heard", slot != nullptr},
                 {"stopped_playback", was_playing},
                 {"audio_device", device}},
            false};
}

std::vector<core::AutosaveInfo> autosaves(const AppHost& host) {
    if (!host.config_dir) {
        return {};
    }
    return core::find_recoverable_autosaves(host.config_dir(), core::process_is_alive);
}

std::string listed(const std::vector<core::AutosaveInfo>& found) {
    std::string out;
    for (const core::AutosaveInfo& a : found) {
        out += (out.empty() ? "" : ", ") + std::to_string(a.pid) + " (" +
               core::project_display_name(a.original_path) + ")";
    }
    return out.empty() ? std::string("there are none") : "autosaves: " + out;
}

AppReply recover(const json& args, AppContext& ctx) {
    if (!ctx.host.config_dir) {
        return fail("crash recovery is not available here");
    }
    const std::vector<core::AutosaveInfo> found = autosaves(ctx.host);
    const auto pid = whole(args, "pid");
    const auto it = std::ranges::find_if(
        found, [&](const core::AutosaveInfo& a) { return pid && static_cast<std::uint64_t>(a.pid) == *pid; });
    if (it == found.end()) {
        return fail("give pid, one of baccan://autosaves; " + listed(found));
    }
    const auto discard = args.find("discard_changes");
    if (ctx.modified && (discard == args.end() || !discard->is_boolean() || !discard->get<bool>())) {
        return fail("the open project has unsaved changes: save it first (project_save), or pass discard_changes: "
                    "true to lose them");
    }
    const auto recovered = [](const core::AutosaveInfo& used) {
        return json{{"ok", true},
                    {"recovered", core::project_display_name(used.original_path)},
                    {"file", used.original_path.empty() ? json(nullptr) : json(used.original_path)},
                    {"next", "the recovered work is not saved yet: project_save writes it"}};
    };
    if (ctx.host.recover_async && ctx.defer) { // read in the background, answered once it is open
        if (ToolFinisher finish = ctx.defer()) {
            const AppHost* host = &ctx.host;
            ctx.host.recover_async(*it, [finish, used = *it, host, recovered](bool ok, const std::string& why) {
                if (!ok) {
                    finish(json{{"ok", false}, {"error", "recovery failed: " + why}}, true);
                    return;
                }
                core::remove_autosave(host->config_dir(), used.pid); // the others stay until discarded
                if (host->autosaves_changed) {
                    host->autosaves_changed();
                }
                finish(recovered(used), false);
            });
            return {json::object(), false, true};
        }
    }
    std::string error;
    if (ctx.host.recover) {
        if (!ctx.host.recover(*it, error)) {
            return fail("recovery failed: " + error);
        }
    } else {
        auto loaded = core::load_project_file(it->project_file, &error);
        if (!loaded.has_value()) {
            return fail("recovery failed: " + error);
        }
        ctx.bus.reset_model(std::move(*loaded));
    }
    const core::AutosaveInfo used = *it;
    core::remove_autosave(ctx.host.config_dir(), used.pid); // the others stay until they are discarded
    if (ctx.host.autosaves_changed) {
        ctx.host.autosaves_changed();
    }
    return {recovered(used), false};
}

AppReply discard(const json& args, AppContext& ctx) {
    if (!ctx.host.config_dir) {
        return fail("crash recovery is not available here");
    }
    const std::vector<core::AutosaveInfo> found = autosaves(ctx.host);
    const auto pid = whole(args, "pid");
    const auto all_arg = args.find("all");
    const bool all = all_arg != args.end() && all_arg->is_boolean() && all_arg->get<bool>();
    if (all == args.contains("pid")) {
        return fail("give pid (one of baccan://autosaves) or all: true; " + listed(found));
    }
    std::vector<long> removed;
    for (const core::AutosaveInfo& a : found) {
        if (all || (pid && static_cast<std::uint64_t>(a.pid) == *pid)) {
            core::remove_autosave(ctx.host.config_dir(), a.pid);
            removed.push_back(a.pid);
        }
    }
    if (removed.empty()) {
        return fail("nothing to discard; " + listed(found));
    }
    if (ctx.host.autosaves_changed) {
        ctx.host.autosaves_changed();
    }
    return {json{{"ok", true}, {"discarded", removed}}, false};
}

AppReply run_extension(const json& args, AppContext& ctx) {
    if (ctx.over_http) { // an extension is native code: as settings_set, not for any local user
        return fail("extension actions cannot be run over HTTP: use the app, the local socket or stdio");
    }
    if (!ctx.host.extension_actions || !ctx.host.run_extension_action) {
        return fail("extensions are not available here");
    }
    const auto wanted = args.find("id");
    const std::vector<ExtensionActionInfo> actions = ctx.host.extension_actions();
    std::string ids;
    bool known = false;
    for (const ExtensionActionInfo& a : actions) {
        ids += (ids.empty() ? "" : ", ") + a.id;
        known = known || (wanted != args.end() && wanted->is_string() && wanted->get<std::string>() == a.id);
    }
    if (!known) {
        return fail("give id, an action of baccan://extensions; " +
                    (ids.empty() ? std::string("no extension has registered one") : "actions: " + ids));
    }
    if (!ctx.host.run_extension_action(wanted->get<std::string>())) {
        return fail("the extension did not run the action");
    }
    return {json{{"ok", true}, {"id", *wanted}}, false};
}

AppReply scan(const json& args, AppContext& ctx) {
    if (!ctx.host.start_plugin_scan || !ctx.host.plugin_scan) {
        return fail("rescanning plugins needs the application window");
    }
    const auto action = args.find("action");
    const std::string what = action != args.end() && action->is_string() ? action->get<std::string>() : "status";
    if (what != "start" && what != "status") {
        return fail("action is start or status");
    }
    if (what == "start") {
        if (ctx.host.plugin_scan().running) {
            return fail("a scan is already running (action status follows it)");
        }
        ctx.host.start_plugin_scan();
    }
    const PluginScanState state = ctx.host.plugin_scan();
    return {json{{"ok", true}, {"running", state.running}, {"summary", state.summary}}, false};
}

double rounded_db(float value) {
    return std::round(static_cast<double>(value) * 100.0) / 100.0;
}

AppReply read_analyzer(const json& args, AppContext& ctx) {
    const auto id = whole(args, "instance_id");
    if (!id || !ctx.device) {
        return fail("instance_id is required (project summary and baccan://tracks/{id} give it)");
    }
    const audio::AudioDevice* device = ctx.device(static_cast<std::uint32_t>(*id));
    // No RTTI: the id says which class it is (a CLAP build of the effects ids itself differently).
    const auto* meter = device != nullptr && std::string_view(device->id()) == "baccan.meter"
                            ? static_cast<const fx::BaccanMeter*>(device)
                            : nullptr;
    if (meter == nullptr) {
        return fail("only a running Baccan Meter has readings to report; audio_analyze measures loudness, peaks, "
                    "spectrum and stereo correlation of any track");
    }
    meter->update_analysis();
    const auto channel = [meter](std::size_t c) {
        const fx::MeterAnalyzer::Channel& ch = meter->analyzer().channel(c);
        return json{{"peak_db", rounded_db(ch.peak_db)},
                    {"hold_db", rounded_db(ch.hold_db)},
                    {"rms_db", rounded_db(ch.rms_db)},
                    {"max_peak_db", rounded_db(ch.max_peak_db())},
                    {"max_true_peak_db", rounded_db(ch.max_true_peak_db())},
                    {"overs", ch.overs}};
    };
    return {json{{"ok", true},
                 {"instance_id", *id},
                 {"left", channel(0)},
                 {"right", channel(1)},
                 {"samples_seen", meter->tap().written()},
                 {"missed_samples", meter->analyzer().dropped_frames()},
                 {"since", "the last reset (flip the Reset parameter between A and B)"}},
            false};
}

} // namespace

void append_app_tools(json& tools) {
    const json integer{{"type", "integer"}};
    const json flag{{"type", "boolean"}};
    const json text{{"type", "string"}};
    const auto tool = [&](const char* name, const char* description, json properties, json required) {
        tools.push_back(json{
            {"name", name},
            {"description", description},
            {"inputSchema",
             {{"type", "object"}, {"required", std::move(required)}, {"properties", std::move(properties)}}},
        });
    };
    tool("transport_panic",
         "Panic: releases every note held on an instrument track (omit track_id: on all of them) and stops any "
         "preview. Changes nothing in the project.",
         {{"track_id", integer}}, json::array());
    tool("audio_preview",
         "Plays audio for the person to listen to, without changing the project: an audio file (path), an audio clip "
         "(track_id and clip_id, optionally start / end in its samples; pitch edits are heard once rendered; stops "
         "the transport) or stop: true. The reply's audio_device is false when no audio device is running; true does "
         "not mean someone heard it. transport_audition plays a note of an instrument.",
         {{"path", text}, {"track_id", integer}, {"clip_id", integer}, {"start", integer}, {"end", integer},
          {"stop", flag}},
         json::array());
    tool("autosave_recover",
         "Crash recovery: opens an autosave left by an instance that did not close cleanly (pid, from "
         "baccan://autosaves) as unsaved work. Refused when the open project has unsaved changes unless "
         "discard_changes is true.",
         {{"pid", integer}, {"discard_changes", flag}}, json::array({"pid"}));
    tool("autosave_discard",
         "Crash recovery: deletes an autosave (pid) or every one listed in baccan://autosaves (all: true). The files "
         "cannot be brought back.",
         {{"pid", integer}, {"all", flag}}, json::array());
    tool("extension_action_run", "Runs an action of the Extensions menu (id, from baccan://extensions).",
         {{"id", text}}, json::array({"id"}));
    tool("plugin_scan",
         "Looks for installed CLAP and VST3 plugins again (action start), as Settings > Plugins does, or reports the "
         "scan (action status, the default). Needs the application window.",
         {{"action", {{"type", "string"}, {"enum", json::array({"start", "status"})}}}}, json::array());
    tool("analyzer_read",
         "The readings of a running Baccan Meter (instance_id): peak, hold, RMS, highest sample and true peak and "
         "overs per channel since the last reset. They follow the audio as it plays; audio_analyze measures offline.",
         {{"instance_id", integer}}, json::array({"instance_id"}));
}

bool is_app_tool(std::string_view name) noexcept {
    return std::ranges::find(kTools, name) != kTools.end();
}

AppReply call_app_tool(const std::string& name, const json& arguments, AppContext& ctx) {
    const json args = arguments.is_object() ? arguments : json::object();
    if (name == "transport_panic") {
        return panic(args, ctx);
    }
    if (name == "audio_preview") {
        return preview(args, ctx);
    }
    if (name == "autosave_recover") {
        return recover(args, ctx);
    }
    if (name == "autosave_discard") {
        return discard(args, ctx);
    }
    if (name == "extension_action_run") {
        return run_extension(args, ctx);
    }
    if (name == "plugin_scan") {
        return scan(args, ctx);
    }
    return read_analyzer(args, ctx);
}

json build_resource_autosaves(const AppHost& host) {
    json list = json::array();
    for (const core::AutosaveInfo& a : autosaves(host)) {
        list.push_back({{"pid", a.pid},
                        {"project", core::project_display_name(a.original_path)},
                        {"original_file", a.original_path.empty() ? json(nullptr) : json(a.original_path)},
                        {"saved_at_unix", a.saved_at_unix}});
    }
    return json{{"available", static_cast<bool>(host.config_dir)}, {"autosaves", std::move(list)}};
}

json build_resource_extensions(const AppHost& host) {
    json list = json::array();
    if (host.extension_actions) {
        for (const ExtensionActionInfo& a : host.extension_actions()) {
            list.push_back({{"id", a.id}, {"label", a.label}});
        }
    }
    return json{{"available", static_cast<bool>(host.extension_actions)}, {"actions", std::move(list)}};
}

} // namespace baccan::ai
