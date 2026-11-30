#pragma once

#include "core/command_bus.hpp"

#include <nlohmann/json.hpp>

#include <optional>
#include <string>

namespace baccan::ai {

/// MCP surface of the drum pad samples (ROADMAP M29): the tools
/// `drums_set_pad_sample` / `drums_clear_pad_sample` and the resource `baccan://drums/pads`.

inline constexpr const char* kDrumPadsUri = "baccan://drums/pads";

struct DrumToolResult {
    nlohmann::json content;
    bool is_error = false;
};

/// Appends the tool definitions to the `tools/list` array.
void append_drum_tools(nlohmann::json& tools);

/// Runs a drum tool; nullopt when `tool_name` is not one of them. Mutations go through `bus`.
[[nodiscard]] std::optional<DrumToolResult> handle_drum_tool(const std::string& tool_name,
                                                             const nlohmann::json& args,
                                                             core::CommandBus& bus);

/// Every drum machine in the project with its 16 pads and the samples they hold.
[[nodiscard]] nlohmann::json build_resource_drum_pads(const core::ProjectModel& project);

} // namespace baccan::ai
