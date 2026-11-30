#pragma once

#include "core/app_settings.hpp"
#include "ui/panel.hpp"

#include <memory>
#include <string>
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

    /// Window name used by ImGui for a panel: "<title>###<id>".
    [[nodiscard]] static std::string window_name(const Panel& panel);

    /// True if settings changed since the last call (consumed on read).
    bool consume_dirty();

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
    };

    void draw_entry(Entry& entry, ImGuiID dockspace_id);
    void draw_header(Entry& entry);
    Entry* find(const std::string& panel_id);
    [[nodiscard]] const Entry* find(const std::string& panel_id) const;

    core::AppSettings& settings_;
    std::vector<Entry> entries_;
    bool dirty_ = false;
};

} // namespace baccan::ui
