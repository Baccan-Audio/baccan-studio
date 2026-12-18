// The command catalogue: every action a person can look for, where it lives in the window, its
// shortcut, what it does, where the user guide explains it and which MCP tool does the same
// (docs/COMMANDS.md is generated from it; docs/HELP_AND_DOCS.md says how to keep both current).
//
// Built-in entries are plain data (command_catalog.cpp), so the documentation and its checks need
// no window. The application keeps a CommandRegistry: the built-in entries, bound to what they run,
// plus entries added while it runs (one per panel, one per extension action, and whatever a new
// feature registers). Help → Search commands and the `help_search_commands` MCP tool search it.
#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace baccan::core {

/// When a command's shortcut works.
enum class ShortcutScope {
    None,   ///< no shortcut
    Global, ///< anywhere in the main window: the application dispatches it from the catalogue
    Panel,  ///< only while the panel named by `panel` has the keyboard focus (the panel handles it)
};

struct CommandInfo {
    std::string id;          ///< stable, dotted: "file.save", "timeline.split_clips"
    std::string title;       ///< as the menu or button says it: "Save As..."
    std::string category;    ///< group in the palette and in docs/COMMANDS.md: "File", "Timeline"
    std::string where;       ///< how to reach it with the mouse: "File menu", "Timeline: right-click a clip"
    std::string shortcut;    ///< as shown: "Ctrl+Shift+S"; alternatives separated by " / "
    ShortcutScope scope = ShortcutScope::None;
    std::string panel;       ///< the panel it lives in (PanelHost id: "timeline"), empty for menus
    std::string description; ///< one or two sentences, for the palette and the reference
    std::string keywords;    ///< more words people may search with, space separated
    std::string guide;       ///< anchor in docs/USER_GUIDE.md ("2-projects-new-open-save-recover")
    std::string mcp_tool;    ///< the MCP tool that does the same, if one does
    std::string owner = "baccan"; ///< who added it: "baccan", "panel", "extension", a plugin's id
};

/// The built-in commands, in the order the reference lists them.
[[nodiscard]] const std::vector<CommandInfo>& builtin_commands();

/// A search result: the entry and how well it matched (higher is better).
struct CommandMatch {
    std::size_t index = 0;
    int score = 0;
};

/// How well `query` matches a command; 0: it does not. Every word of the query must be found
/// (in the title, the category, where it lives, the shortcut, the keywords or the description);
/// a title that starts with the query ranks first, then word starts, then the rest.
[[nodiscard]] int command_match_score(const CommandInfo& cmd, std::string_view query);

/// The entries that match `query`, best first (ties keep catalogue order); an empty query lists
/// everything in catalogue order. `limit` 0: no limit.
[[nodiscard]] std::vector<CommandMatch> search_commands(const std::vector<CommandInfo>& commands,
                                                        std::string_view query, std::size_t limit = 0);

/// docs/COMMANDS.md for these commands (the file is checked against it by the tests).
[[nodiscard]] std::string commands_markdown(const std::vector<CommandInfo>& commands);

/// The anchor GitHub gives a Markdown heading ("## 3.9 Editing pitch (Baccan Tune)" →
/// "39-editing-pitch-baccan-tune").
[[nodiscard]] std::string markdown_anchor(std::string_view heading);

/// The commands the application knows while it runs: the catalogue, bound to what each one does,
/// and entries registered later. Used from the UI thread only.
class CommandRegistry {
public:
    using Action = std::function<void()>;
    using Enabled = std::function<bool()>;

    struct Entry {
        CommandInfo info;
        Action run;         ///< empty: the command is reached in its panel (the palette goes there)
        Enabled enabled;    ///< empty: always available
    };

    /// Starts with the built-in catalogue, nothing bound yet.
    CommandRegistry();

    /// Adds a command, or replaces the one with the same id. Returns false if `info.id` is empty.
    bool add(CommandInfo info, Action run = {}, Enabled enabled = {});
    /// Gives a catalogue command what it runs. Returns false for an unknown id.
    bool bind(std::string_view id, Action run, Enabled enabled = {});
    /// Removes every command added by `owner` (an extension unloaded, panels rebuilt).
    void remove_owner(std::string_view owner);

    [[nodiscard]] const Entry* find(std::string_view id) const;
    [[nodiscard]] const std::vector<Entry>& entries() const { return entries_; }
    [[nodiscard]] std::vector<CommandInfo> infos() const;

    /// True when the command exists, can run here and is enabled now.
    [[nodiscard]] bool can_run(std::string_view id) const;
    /// Runs the command; false if it has no action or is disabled now.
    bool run(std::string_view id) const;

    /// Search, as search_commands().
    [[nodiscard]] std::vector<const Entry*> search(std::string_view query, std::size_t limit = 0) const;

    /// Grows by one each time the list changes (palettes rebuild their view).
    [[nodiscard]] std::size_t revision() const { return revision_; }

private:
    std::vector<Entry> entries_;
    std::size_t revision_ = 0;
};

} // namespace baccan::core
