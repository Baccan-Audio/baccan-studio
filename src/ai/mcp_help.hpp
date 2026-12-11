// MCP help: `help_search_commands` finds a command as Help → Search commands does, and says where it
// lives, its shortcut, what it does, where the user guide explains it and which tool does the same
// (docs/HELP_AND_DOCS.md). Read only.
#pragma once

#include "core/command_catalog.hpp"

#include <nlohmann/json.hpp>

#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace baccan::ai {

struct HelpReply {
    nlohmann::json content;
    bool is_error = false;
};

void append_help_tools(nlohmann::json& tools);
[[nodiscard]] bool is_help_tool(std::string_view name) noexcept;
/// `commands`: what the application knows now (the built-in catalogue when there is no window).
[[nodiscard]] HelpReply call_help_tool(const std::string& name, const nlohmann::json& args,
                                       const std::vector<core::CommandInfo>& commands);

} // namespace baccan::ai
