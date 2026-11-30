// MCP tools that let a client hear what it makes without speakers: measurements and spectrum of an
// offline render (what the meters and analyzers show), the waveform of a clip or sampler zone with
// its zero crossings, and the mixdown to a file (docs/AI_LAYER.md). Read only for the project.
#pragma once

#include "audio/audio_engine.hpp"
#include "core/command_bus.hpp"

#include <nlohmann/json.hpp>

#include <string>
#include <string_view>

namespace baccan::ai {

struct ListenContext {
    core::CommandBus& bus;
    audio::AudioEngine& engine; ///< for the live state of plugins
};

struct ListenReply {
    nlohmann::json content;
    bool is_error = false;
};

void append_listen_tools(nlohmann::json& tools);
[[nodiscard]] bool is_listen_tool(std::string_view name) noexcept;
[[nodiscard]] ListenReply call_listen_tool(const std::string& name, const nlohmann::json& args,
                                           ListenContext& context);

} // namespace baccan::ai
