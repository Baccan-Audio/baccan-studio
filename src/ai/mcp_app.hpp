// MCP tools for what the application offers beside editing the project: stopping stuck notes,
// previewing audio, the Extensions menu, crash recovery, the plugin scan and the live readings of
// the Meter (docs/AI_LAYER.md).
#pragma once

#include "ai/mcp_activity.hpp"
#include "audio/audio_engine.hpp"
#include "audio/tune_render.hpp"
#include "core/command_bus.hpp"
#include "core/project_session.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace baccan::ai {

struct ExtensionActionInfo {
    std::string id;
    std::string label;
};

struct PluginScanState {
    bool running = false;
    std::string summary; ///< of the last scan that ended
};

/// What the application provides to these tools. A function left empty means "not available here".
struct AppHost {
    /// The folder that holds `autosave/` (crash recovery).
    std::function<std::filesystem::path()> config_dir;
    /// Opens an autosave as recovered work: unsaved, under the name it had. Without it the server
    /// loads the file itself.
    std::function<bool(const core::AutosaveInfo& info, std::string& error)> recover;
    /// The same, reading the file in the background; `done` runs on the UI thread.
    std::function<void(const core::AutosaveInfo& info, std::function<void(bool ok, const std::string& error)> done)>
        recover_async;
    std::function<void()> autosaves_changed; ///< the list shown to the user is out of date
    std::function<std::vector<ExtensionActionInfo>()> extension_actions;
    std::function<bool(const std::string& id)> run_extension_action;
    std::function<void()> start_plugin_scan;
    std::function<PluginScanState()> plugin_scan;
};

struct AppContext {
    core::CommandBus& bus;
    audio::AudioEngine& engine;
    const AppHost& host;
    const audio::TuneRenderService* renderer = nullptr; ///< so a preview hears pitch edits
    /// The running device of a plugin instance; null when there is none.
    std::function<const audio::AudioDevice*(std::uint32_t instance_id)> device;
    bool modified = false; ///< the open project has unsaved changes
    bool over_http = false;
    ToolDeferrer defer{}; ///< answer later (empty: at once)
};

struct AppReply {
    nlohmann::json content;
    bool is_error = false;
    bool deferred = false; ///< answered through a ToolFinisher
};

void append_app_tools(nlohmann::json& tools);
[[nodiscard]] bool is_app_tool(std::string_view name) noexcept;
[[nodiscard]] AppReply call_app_tool(const std::string& name, const nlohmann::json& args, AppContext& context);

/// What playback plays: `{"scope": "song"}`, or the clip playing alone with its range.
[[nodiscard]] nlohmann::json build_play_scope(const audio::AudioEngine& engine);

/// `baccan://autosaves`: the autosaves left behind by instances that did not close cleanly.
[[nodiscard]] nlohmann::json build_resource_autosaves(const AppHost& host);
/// `baccan://extensions`: the actions of the Extensions menu.
[[nodiscard]] nlohmann::json build_resource_extensions(const AppHost& host);

} // namespace baccan::ai
