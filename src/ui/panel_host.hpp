#pragma once

#include "core/app_settings.hpp"
#include "ui/panel.hpp"

#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace baccan::ui {

/// Owns the panels, draws them as ImGui windows and implements the
/// "Detached (Independent Window)" behaviour (SPEC UI-2).
///
/// A detached panel is undocked and given the `NoAutoMerge` viewport flag, so it always lives in
/// its own native OS window — even when it overlaps the main window — and can be moved to any
/// monitor. Its geometry is persisted in `core::PanelState`. Re-docking returns it to the dock
/// node it last lived in.
class PanelHost {
public:
    explicit PanelHost(core::AppSettings& settings);

    void add(std::unique_ptr<Panel> panel);

    /// Draws every visible panel. `dockspace_id` is the fallback dock target when re-attaching.
    void draw_all(ImGuiID dockspace_id);

    /// Items for the View menu: visibility and detach toggles.
    void draw_view_menu_items();

    /// False on video drivers without ImGui platform viewports (native Wayland).
    [[nodiscard]] static bool supports_os_windows();
    void set_detached(const std::string& panel_id, bool detached);
    /// Makes a panel visible and brings it to the front. A panel that has no place yet is docked as
    /// a tab next to `beside_id` (when that one is docked).
    void show(const std::string& panel_id, const std::string& beside_id = {});
    /// Closes a panel (as its close button does).
    void hide(const std::string& panel_id);
    [[nodiscard]] bool is_visible(const std::string& panel_id) const;
    [[nodiscard]] bool is_detached(const std::string& panel_id) const;

    /// Restores visibility/detach defaults (called by "Reset layout").
    void reset_states();
    /// Takes the panels' states from a saved layout (View → Layouts): which are shown, which are in
    /// their own windows and where. A panel the layout does not name keeps its state. Call between
    /// frames, after the layout's dock tree was loaded.
    void apply_states(const std::map<std::string, core::PanelState>& states);

    /// Every panel as (id, title), in the order they were added (Help → Search commands).
    [[nodiscard]] std::vector<std::pair<std::string, std::string>> list() const;

    /// Window name used by ImGui for a panel: "<title>###<id>".
    [[nodiscard]] static std::string window_name(const Panel& panel);

    /// True if settings changed since the last call (consumed on read).
    bool consume_dirty();
    /// Layout check: prints every visible panel whose toolbar ran past its room; returns how many.
    int report_toolbar_overflow() const;

private:
    struct Entry {
        std::unique_ptr<Panel> panel;
        std::string window_name;
        core::PanelState* state = nullptr; // points into AppSettings::panels (std::map: stable)
        bool pending_detach = false;
        bool pending_attach = false;
        int focus_frames = 0;   ///< bring to the front on the next frame(s)
        std::string dock_beside; ///< first-use dock target (panel id)
        int sync_grace_frames = 0; // frames to wait before syncing state from ImGui
        float toolbar_overflow = 0.0F; ///< px the toolbar reached past its room (layout check)
        float toolbar_height = 0.0F;   ///< height of the toolbar on the last frame
        bool toolbar_measured = false; ///< toolbar_height is known (drawn at least once)
        bool menu_open = false;        ///< the panel menu was open on the last frame
        bool buttons_shown = false;    ///< pop-out and menu are drawn on this frame
    };

    void draw_entry(Entry& entry, ImGuiID dockspace_id);
    void draw_header(Entry& entry);
    void draw_header_buttons(Entry& entry);
    /// Pop-out and menu over the top-right corner of a panel that has no toolbar row.
    void draw_corner_buttons(Entry& entry);
    [[nodiscard]] static bool has_toolbar(const Entry& entry);
    /// Room kept at the right of every panel's first row for the pop-out and menu buttons.
    [[nodiscard]] static float header_buttons_width();
    [[nodiscard]] static bool header_buttons_shown(const Entry& entry);
    void draw_panel_menu_items(Entry& entry);
    Entry* find(const std::string& panel_id);
    [[nodiscard]] const Entry* find(const std::string& panel_id) const;

    core::AppSettings& settings_;
    std::vector<Entry> entries_;
    static constexpr int kStartFrames = 2;
    int frames_drawn_ = 0; ///< up to kStartFrames: the first frames, when every panel appears
    bool dirty_ = false;
};

} // namespace baccan::ui
