// Help → Search commands: find any command by name or by what it does, see its shortcut and where
// it lives, and run it (docs/HELP_AND_DOCS.md). Also the menu items and global shortcuts that are
// read from the command catalogue, so the menus, the shortcuts, the search and docs/COMMANDS.md
// cannot disagree.
#pragma once

#include "core/command_catalog.hpp"

#include <imgui.h>

#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace baccan::ui {

/// "Ctrl+Shift+S" → ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_S; 0 when a key is unknown.
[[nodiscard]] ImGuiKeyChord parse_key_chord(std::string_view text);
/// Every chord of a shortcut ("Ctrl+Y / Ctrl+Shift+Z" → two); unknown parts are left out.
[[nodiscard]] std::vector<ImGuiKeyChord> parse_shortcut(std::string_view text);

/// A menu item drawn from the catalogue: its title (or `label`), its shortcut, greyed when it cannot
/// run now. Runs the command when clicked; returns true then.
bool command_menu_item(const core::CommandRegistry& commands, std::string_view id, const char* label = nullptr);

/// Runs the Global shortcuts of the catalogue (RouteGlobal). `allow` filters which may run now
/// (empty: all). Returns the id of the command run, empty if none.
std::string dispatch_global_shortcuts(const core::CommandRegistry& commands,
                                      const std::function<bool(const core::CommandInfo&)>& allow = {});

/// What the palette asks of the application for a command that does not run from here.
struct PaletteHost {
    /// Show a panel and bring it to the front (PanelHost::show).
    std::function<void(const std::string& panel_id)> show_panel;
    /// Open the user guide at an anchor.
    std::function<void(const std::string& anchor)> open_guide;
    /// Say something in the menu bar (where to find a command).
    std::function<void(const std::string& message)> notify;
};

/// Says where a command lives, for the status banner: "Split clips at the playhead: Ctrl+B in the
/// Timeline (Timeline: right-click a clip → Split at playhead / Split here)".
[[nodiscard]] std::string where_message(const core::CommandInfo& info);

/// Runs a command, or (when it is not run from here) shows its panel and says where it is.
void activate_command(const core::CommandRegistry& commands, const core::CommandRegistry::Entry& entry,
                      const PaletteHost& host);

class CommandPalette {
public:
    /// Opens the palette, optionally with a query already typed.
    void open(std::string query = {});
    [[nodiscard]] bool is_open() const { return open_ || open_requested_; }
    /// Draws it when open. Call once per frame, outside any other window.
    void draw(const core::CommandRegistry& commands, const PaletteHost& host);

    /// The search field at the top of the Help menu: returns true when it ran a command (the menu
    /// should close).
    bool draw_menu_search(const core::CommandRegistry& commands, const PaletteHost& host);

    [[nodiscard]] const std::string& query() const { return query_; }

private:
    bool open_ = false;
    bool open_requested_ = false;
    bool focus_input_ = false;
    std::string query_;
    std::string menu_query_;
    int selected_ = 0;
    bool scroll_to_selected_ = false;
};

} // namespace baccan::ui
