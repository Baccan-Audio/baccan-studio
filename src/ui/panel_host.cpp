#include "ui/panel_host.hpp"

#include "core/frame_profiler.hpp"

#include <algorithm>
#include <cmath>

namespace baccan::ui {

namespace {

constexpr int kSyncGraceFrames = 3;

bool nearly_equal(float a, float b) {
    return std::fabs(a - b) < 0.5F;
}

} // namespace

PanelHost::PanelHost(core::AppSettings& settings)
    : settings_(settings) {
}

std::string PanelHost::window_name(const Panel& panel) {
    return std::string(panel.title()) + "###" + panel.id();
}

void PanelHost::add(std::unique_ptr<Panel> panel) {
    Entry entry;
    entry.window_name = window_name(*panel);
    const bool unknown = !settings_.panels.contains(panel->id());
    entry.state = &settings_.panel(panel->id());
    if (unknown) {
        entry.state->visible = panel->visible_by_default();
    }
    // A panel persisted as detached must be re-created as an independent window on startup.
    entry.pending_detach = entry.state->detached;
    entry.sync_grace_frames = kSyncGraceFrames;
    entry.panel = std::move(panel);
    entries_.push_back(std::move(entry));
}

PanelHost::Entry* PanelHost::find(const std::string& panel_id) {
    const auto it =
        std::ranges::find_if(entries_, [&](const Entry& e) { return panel_id == e.panel->id(); });
    return it == entries_.end() ? nullptr : &*it;
}

const PanelHost::Entry* PanelHost::find(const std::string& panel_id) const {
    const auto it =
        std::ranges::find_if(entries_, [&](const Entry& e) { return panel_id == e.panel->id(); });
    return it == entries_.end() ? nullptr : &*it;
}

void PanelHost::set_detached(const std::string& panel_id, bool detached) {
    Entry* entry = find(panel_id);
    if (entry == nullptr) {
        return;
    }
    core::PanelState& state = *entry->state;
    state.visible = true;
    if (state.detached == detached) {
        return;
    }
    state.detached = detached;
    entry->pending_detach = detached;
    entry->pending_attach = !detached;
    entry->sync_grace_frames = kSyncGraceFrames;
    dirty_ = true;
}

void PanelHost::show(const std::string& panel_id, const std::string& beside_id) {
    Entry* entry = find(panel_id);
    if (entry == nullptr) {
        return;
    }
    if (!entry->state->visible) {
        entry->state->visible = true;
        entry->sync_grace_frames = kSyncGraceFrames;
        dirty_ = true;
    }
    entry->focus_frames = 2;
    entry->dock_beside = entry->state->detached ? std::string{} : beside_id;
}

void PanelHost::hide(const std::string& panel_id) {
    Entry* entry = find(panel_id);
    if (entry != nullptr && entry->state->visible) {
        entry->state->visible = false;
        dirty_ = true;
    }
}

bool PanelHost::is_visible(const std::string& panel_id) const {
    const Entry* entry = find(panel_id);
    return entry != nullptr && entry->state->visible;
}

bool PanelHost::is_detached(const std::string& panel_id) const {
    const Entry* entry = find(panel_id);
    return entry != nullptr && entry->state->detached;
}

void PanelHost::reset_states() {
    for (Entry& entry : entries_) {
        *entry.state = core::PanelState{};
        entry.state->visible = entry.panel->visible_by_default();
        entry.pending_detach = false;
        entry.pending_attach = false;
        entry.sync_grace_frames = kSyncGraceFrames;
    }
    dirty_ = true;
}

bool PanelHost::consume_dirty() {
    const bool was_dirty = dirty_;
    dirty_ = false;
    return was_dirty;
}

void PanelHost::draw_all(ImGuiID dockspace_id) {
    for (Entry& entry : entries_) {
        const core::FrameProfiler::ScopedSection timed(entry.panel->title()); // slow-frame logger
        draw_entry(entry, dockspace_id);
    }
}

bool PanelHost::supports_os_windows() {
    return (ImGui::GetIO().BackendFlags & ImGuiBackendFlags_PlatformHasViewports) != 0;
}

void PanelHost::draw_entry(Entry& entry, ImGuiID dockspace_id) {
    core::PanelState& state = *entry.state;
    if (!state.visible) {
        return;
    }

    if (entry.pending_detach) {
        const ImGuiViewport* main_vp = ImGui::GetMainViewport();
        ImVec2 size = entry.panel->default_detached_size();
        ImVec2 pos(main_vp->Pos.x + (main_vp->Size.x - size.x) * 0.5F + 48.0F,
                   main_vp->Pos.y + (main_vp->Size.y - size.y) * 0.5F + 48.0F);
        if (state.has_detached_geometry) {
            pos = ImVec2(state.detached_x, state.detached_y);
            size = ImVec2(state.detached_w, state.detached_h);
        }
        if (!supports_os_windows()) {
            // Geometry saved on X11 is in desktop coordinates and may lie outside the main window.
            size.x = std::min(size.x, main_vp->Size.x);
            size.y = std::min(size.y, main_vp->Size.y);
            pos.x  = std::clamp(pos.x, main_vp->Pos.x, main_vp->Pos.x + main_vp->Size.x - size.x);
            pos.y  = std::clamp(pos.y, main_vp->Pos.y, main_vp->Pos.y + main_vp->Size.y - size.y);
        }
        ImGui::SetNextWindowDockID(0, ImGuiCond_Always);
        ImGui::SetNextWindowPos(pos, ImGuiCond_Always);
        ImGui::SetNextWindowSize(size, ImGuiCond_Always);
        entry.pending_detach = false;
    } else if (entry.pending_attach) {
        const ImGuiID target = state.last_dock_id != 0 ? state.last_dock_id : dockspace_id;
        ImGui::SetNextWindowDockID(target, ImGuiCond_Always);
        entry.pending_attach = false;
    }

    if (!entry.dock_beside.empty()) {
        // Only applies to a window without a saved place.
        if (const Entry* other = find(entry.dock_beside); other != nullptr && other->state->last_dock_id != 0) {
            ImGui::SetNextWindowDockID(other->state->last_dock_id, ImGuiCond_FirstUseEver);
        }
        entry.dock_beside.clear();
    }
    if (entry.focus_frames > 0) {
        --entry.focus_frames;
        ImGui::SetNextWindowFocus();
    }

    if (state.detached) {
        // Never merge back into the main OS window: the panel is an independent window.
        ImGuiWindowClass window_class;
        window_class.ViewportFlagsOverrideSet = ImGuiViewportFlags_NoAutoMerge;
        ImGui::SetNextWindowClass(&window_class);
    }

    bool open = true;
    const bool expanded =
        ImGui::Begin(entry.window_name.c_str(), &open, entry.panel->window_flags());

    // --- Sync persisted state with what ImGui actually did (user drags, docking, …) ---------
    const bool docked = ImGui::IsWindowDocked();
    if (docked && ImGui::GetWindowDockID() != 0 && state.last_dock_id != ImGui::GetWindowDockID()) {
        state.last_dock_id = ImGui::GetWindowDockID();
        dirty_ = true;
    }
    if (entry.sync_grace_frames > 0) {
        --entry.sync_grace_frames;
    } else {
        // Without platform viewports (native Wayland: ImGui's SDL3 backend cannot create extra OS
        // windows there) a "detached" panel is a floating window inside the main window.
        const bool own_os_window =
            !docked && (!supports_os_windows() ||
                        ImGui::GetWindowViewport() != ImGui::GetMainViewport());
        if (own_os_window != state.detached) {
            state.detached = own_os_window;
            dirty_ = true;
        }
    }
    if (state.detached && !docked) {
        const ImVec2 pos = ImGui::GetWindowPos();
        const ImVec2 size = ImGui::GetWindowSize();
        if (!state.has_detached_geometry || !nearly_equal(pos.x, state.detached_x) ||
            !nearly_equal(pos.y, state.detached_y) || !nearly_equal(size.x, state.detached_w) ||
            !nearly_equal(size.y, state.detached_h)) {
            state.has_detached_geometry = true;
            state.detached_x = pos.x;
            state.detached_y = pos.y;
            state.detached_w = size.x;
            state.detached_h = size.y;
            dirty_ = true;
        }
    }

    if (expanded) {
        draw_header(entry);
        entry.panel->draw();
    }
    ImGui::End();

    if (!open) {
        state.visible = false;
        dirty_ = true;
    }
}

void PanelHost::draw_header(Entry& entry) {
    const core::PanelState& state = *entry.state;
    const ImGuiStyle& style = ImGui::GetStyle();

    ImGui::PushID("##panel_header");
    const float start_x = ImGui::GetCursorPosX();
    const float avail = ImGui::GetContentRegionAvail().x;

    ImGui::BeginGroup();
    entry.panel->draw_toolbar();
    ImGui::EndGroup();

    const bool os_windows = supports_os_windows();
    const char* label     = state.detached ? "Dock" : (os_windows ? "Detach" : "Float");
    const float button_w = ImGui::CalcTextSize(label).x + style.FramePadding.x * 2.0F;
    ImGui::SameLine();
    const float target_x = start_x + avail - button_w;
    if (ImGui::GetCursorPosX() < target_x) {
        ImGui::SetCursorPosX(target_x);
    }
    if (ImGui::Button(label)) {
        set_detached(entry.panel->id(), !state.detached);
    }
    ImGui::SetItemTooltip(state.detached ? "Dock back into the main window"
                          : os_windows   ? "Detached (Independent Window)"
                                         : "Floating window (this video driver cannot create "
                                           "independent OS windows)");
    ImGui::Separator();
    ImGui::PopID();
}

void PanelHost::draw_view_menu_items() {
    for (Entry& entry : entries_) {
        core::PanelState& state = *entry.state;
        if (ImGui::BeginMenu(entry.panel->title())) {
            if (ImGui::MenuItem("Visible", nullptr, &state.visible)) {
                dirty_ = true;
            }
            if (ImGui::MenuItem("Detached (Independent Window)", nullptr, state.detached)) {
                set_detached(entry.panel->id(), !state.detached);
            }
            ImGui::EndMenu();
        }
    }
}

} // namespace baccan::ui
