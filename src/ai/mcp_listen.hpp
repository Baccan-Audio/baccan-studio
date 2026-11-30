// MCP tools that let a client hear what it makes without speakers: measurements and spectrum of an
// offline render (what the meters and analyzers show), the waveform of a clip or sampler zone with
// its zero crossings, and the mixdown to a file (docs/AI_LAYER.md). Read only for the project.
#pragma once

#include "ai/mcp_activity.hpp"
#include "audio/audio_engine.hpp"
#include "core/command_bus.hpp"

#include <nlohmann/json.hpp>

#include <string>
#include <string_view>

namespace baccan::ai {

struct ListenContext {
    core::CommandBus& bus;
    audio::AudioEngine& engine; ///< for the live state of plugins
    ToolDeferrer defer{}; ///< answer later (empty: at once)
    BackgroundRunner background{}; ///< off the UI thread (empty: at once)
    BackgroundRunner after_frame{}; ///< on the UI thread, once the window shows the job (empty: at once)
};

struct ListenReply {
    nlohmann::json content;
    bool is_error = false;
    bool deferred = false; ///< answered through a ToolFinisher
};

void append_listen_tools(nlohmann::json& tools);
[[nodiscard]] bool is_listen_tool(std::string_view name) noexcept;
[[nodiscard]] ListenReply call_listen_tool(const std::string& name, const nlohmann::json& args,
                                           ListenContext& context);

} // namespace baccan::ai
