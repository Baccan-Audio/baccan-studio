// MCP tools for writing a song: editing the notes of a clip, moving, lengthening and deleting
// clips, and starting or opening a project (docs/AI_LAYER.md). Every change goes through the
// CommandBus; opening or starting a project never drops unsaved work unasked.
#pragma once

#include "core/command_bus.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>

namespace baccan::ai {

/// How the application opens and starts projects. Without it (tests) the server does it itself.
struct ProjectHost {
    std::function<bool()> modified; ///< the open project has unsaved changes
    std::function<std::filesystem::path()> file; ///< its file; empty for a project never saved
    std::function<bool(const std::filesystem::path& file, std::string& error)> open;
    /// `demo`: empty for a blank project, else the id of a demo song.
    std::function<bool(const std::string& demo, std::string& error)> create;
};

struct ComposeContext {
    core::CommandBus& bus;
    const ProjectHost& host;
    std::uint64_t& saved_revision; ///< the server's own record, used without a host
    std::filesystem::path& saved_file; ///< the same, for the project's file
};

struct ComposeReply {
    nlohmann::json content;
    bool is_error = false;
};

void append_compose_tools(nlohmann::json& tools);
[[nodiscard]] bool is_compose_tool(std::string_view name) noexcept;
[[nodiscard]] ComposeReply call_compose_tool(const std::string& name, const nlohmann::json& args,
                                             ComposeContext& context);

} // namespace baccan::ai
