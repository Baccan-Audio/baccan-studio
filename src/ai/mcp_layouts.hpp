// MCP tools for the named layouts of the panels and a reading of the main window
// (docs/UI_WINDOWING.md, docs/AI_LAYER.md). Layouts are application preferences, not project
// data: they are not undo steps (as settings_set).
#pragma once

#include "core/layout_store.hpp"

#include <nlohmann/json.hpp>

#include <functional>
#include <string>
#include <string_view>

namespace baccan::ai {

/// What the application provides. A function left empty is refused with `unavailable` as the
/// reason; with nothing set at all, every layout tool says layouts are not available here.
struct LayoutHost {
    std::function<core::LayoutListing()> list;
    std::function<bool(const std::string& name, bool replace, std::string& why, core::SavedLayout& saved)> save;
    std::function<bool(const std::string& name, std::string& why, core::SavedLayout& loaded)> load;
    std::function<bool(const std::string& from, const std::string& to, std::string& why, core::SavedLayout& renamed)>
        rename;
    std::function<bool(const std::string& name, std::string& why)> remove;
    std::function<void()> reset;
    /// The name of the layout loaded or saved last in this session (empty: none).
    std::function<std::string()> current;
    /// The main window as it is now (baccan://window); empty: no window.
    std::function<nlohmann::json()> window;
    /// The saved window state (settings.json "window"), also without a window.
    std::function<nlohmann::json()> saved_window;
    /// Why the operations that need the window are refused.
    std::string unavailable = "this needs the application window (a headless --mcp-stdio session has none)";
};

struct LayoutReply {
    nlohmann::json content;
    bool is_error = false;
};

void append_layout_tools(nlohmann::json& tools);
[[nodiscard]] bool is_layout_tool(std::string_view name) noexcept;
[[nodiscard]] LayoutReply call_layout_tool(const std::string& name, const nlohmann::json& args, const LayoutHost& host,
                                           bool over_http);

/// `baccan://layouts`: the saved layouts and the files that could not be read.
[[nodiscard]] nlohmann::json build_resource_layouts(const LayoutHost& host);
/// `baccan://window`: the main window's size and state, and what is saved for the next start.
[[nodiscard]] nlohmann::json build_resource_window(const LayoutHost& host);

} // namespace baccan::ai
