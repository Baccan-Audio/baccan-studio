#pragma once

#include "core/app_settings.hpp"
#include "core/layout_store.hpp"

#include <array>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace baccan::ui {

class PanelHost;

/// The [Window] and [Docking][Data] sections of Dear ImGui's settings text (where windows are and
/// the dock tree); tables and anything else are left out.
[[nodiscard]] std::string layout_ini_sections(std::string_view ini);

/// The same settings text with the dock nodes' sizes (SizeRef) multiplied by `sx` and `sy`: Dear
/// ImGui keeps them in pixels, so a layout saved in a large window is scaled to a smaller one.
[[nodiscard]] std::string scale_dock_sizes(std::string_view ini, float sx, float sy);

/// Named layouts (docs/UI_WINDOWING.md, "Layouts"): saving the arrangement of the panels, loading
/// one at the next frame boundary, renaming and deleting, and their menu and dialogs. The menu, the
/// dialogs and the MCP tools all call the operations below, so they behave and refuse alike.
class Layouts {
public:
    Layouts(std::filesystem::path dir, core::AppSettings& settings, PanelHost& panels);

    /// The main window's size (window coordinates), written into a layout for information.
    void set_window_size_provider(std::function<std::pair<int, int>()> provider) { window_size_ = std::move(provider); }
    /// Rebuilds the default arrangement (View → Reset layout).
    void set_reset_handler(std::function<void()> reset) { reset_ = std::move(reset); }
    /// Told what happened ("Layout "Mixing" loaded"), for the status line.
    void set_notifier(std::function<void(const std::string&)> notify) { notify_ = std::move(notify); }

    // ---- Operations ---------------------------------------------------------------------------
    [[nodiscard]] core::LayoutListing list() const { return store_.list(); }
    /// Saves the current arrangement under `name` (needs a Dear ImGui context).
    bool save_current(std::string_view name, bool replace, std::string* why = nullptr, core::SavedLayout* saved = nullptr);
    /// Reads a layout and applies it at the next frame boundary (`apply_pending`).
    bool load(std::string_view name, std::string* why = nullptr, core::SavedLayout* loaded = nullptr);
    bool rename(std::string_view from, std::string_view to, std::string* why = nullptr, core::SavedLayout* renamed = nullptr);
    bool remove(std::string_view name, std::string* why = nullptr);
    /// The default arrangement, as View → Reset layout.
    void reset();

    /// A loaded layout waits to be applied.
    [[nodiscard]] bool pending() const noexcept { return pending_.has_value(); }
    /// Applies a loaded layout. Call between frames: after ImGui::Render(), before ImGui::NewFrame().
    void apply_pending();
    /// The name of the layout loaded or saved last in this session (empty: none).
    [[nodiscard]] const std::string& current_name() const noexcept { return current_; }

    // ---- Interface ----------------------------------------------------------------------------
    /// The items of View → Layouts (call between BeginMenu and EndMenu).
    void draw_menu_items();
    void open_save_dialog();
    void open_manage_dialog();
    /// Scripted screenshots: opens Manage layouts with the first layout's Rename ("rename", with
    /// `text` typed in the field) or Delete ("delete") question shown.
    void preview_manage_question(std::string_view which, std::string_view text);
    /// The Save and Manage dialogs; call once per frame at the top level (not inside a menu).
    void draw_dialogs();

private:
    void notify(const std::string& message) const;
    void refresh();
    void draw_save_dialog();
    void draw_manage_dialog();
    void draw_manage_actions(const core::SavedLayout& layout);

    core::LayoutStore store_;
    core::AppSettings& settings_;
    PanelHost& panels_;
    std::function<std::pair<int, int>()> window_size_;
    std::function<void()> reset_;
    std::function<void(const std::string&)> notify_;
    std::optional<core::SavedLayout> pending_;
    std::string current_;

    // Dialog state
    core::LayoutListing listing_; ///< read when the menu or a dialog opens
    bool want_save_ = false;
    bool want_manage_ = false;
    std::array<char, 320> name_buf_{};   ///< Save dialog
    std::string save_error_;             ///< the store refused (a write error)
    std::string selected_;               ///< Manage dialog: the selected layout's name
    enum class Confirm { None, Rename, Update, Delete };
    Confirm confirm_ = Confirm::None;
    std::array<char, 320> rename_buf_{};
    std::string manage_error_;
    bool focus_field_ = false;
    Confirm preview_confirm_ = Confirm::None;
    std::string preview_text_;
};

} // namespace baccan::ui
