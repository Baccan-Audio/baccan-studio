#include "ui/panel_host.hpp"

#include "core/frame_profiler.hpp"
#include "ui/icons.hpp"
#include "ui/kit.hpp"

#include <imgui_internal.h>

#include <algorithm>
#include <cstdio>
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

void PanelHost::apply_states(const std::map<std::string, core::PanelState>& states) {
    for (Entry& entry : entries_) {
        const auto it = states.find(entry.panel->id());
        if (it == states.end()) {
            continue;
        }
        const bool was_detached = entry.state->detached;
        *entry.state = it->second; // the map node stays: entries point into it
        // One in its own window is placed there again; one that was in its own window goes back to its
        // dock node (the layout's dock tree names it).
        entry.pending_detach = entry.state->detached;
        entry.pending_attach = was_detached && !entry.state->detached;
        entry.focus_frames = 0;
        entry.dock_beside.clear();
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
    if (frames_drawn_ < kStartFrames) {
        ++frames_drawn_;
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
        ImGui::Begin(entry.window_name.c_str(), &open,
                     entry.panel->window_flags() |
                         // At start every panel appears at once: none takes the front of its dock node, so
                         // the tabs in front are the ones saved (imgui.ini). Later a panel that appears comes
                         // to the front, as before.
                         (frames_drawn_ < kStartFrames ? ImGuiWindowFlags_NoFocusOnAppearing : ImGuiWindowFlags_None));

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
        if (!entry.panel->toolbar_only()) {
            entry.panel->draw();
        }
        draw_corner_buttons(entry);
    }
    ImGui::End();

    if (!open) {
        state.visible = false;
        dirty_ = true;
    }
}

float PanelHost::header_buttons_width() {
    return 2.0F * kit::icon_button_width() + ImGui::GetStyle().ItemSpacing.x * 0.5F;
}

bool PanelHost::header_buttons_shown(const Entry& entry) {
    // Shown while the pointer is over the panel, while its menu is open, or when a test asks.
    return ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows | ImGuiHoveredFlags_AllowWhenBlockedByPopup |
                                  ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) ||
           ImGui::IsPopupOpen("##panel_menu_popup") || entry.menu_open;
}

void PanelHost::draw_header_buttons(Entry& entry) {
    const bool detached = entry.state->detached;
    const bool os_windows = supports_os_windows();
    const char* pop_tip = detached ? "Dock back into the main window"
                          : os_windows ? "Open in its own window"
                                       : "Float over the main window";
    if (kit::icon_button("##panel_popout", detached ? icons::kLayoutPanelLeft : icons::kSquareArrowOutUpRight,
                         pop_tip)) {
        set_detached(entry.panel->id(), !detached);
    }
    ImGui::SameLine(0.0F, ImGui::GetStyle().ItemSpacing.x * 0.5F);
    if (kit::icon_button("##panel_menu", icons::kEllipsis, "Panel menu")) {
        ImGui::OpenPopup("##panel_menu_popup");
    }
    if (ImGui::BeginPopup("##panel_menu_popup")) {
        entry.menu_open = true;
        draw_panel_menu_items(entry);
        ImGui::EndPopup();
    }
}

bool PanelHost::has_toolbar(const Entry& entry) {
    // Known from the last frame: a panel whose toolbar drew nothing gets no toolbar row.
    return entry.panel->toolbar_only() || !entry.toolbar_measured || entry.toolbar_height > 0.5F;
}

void PanelHost::draw_header(Entry& entry) {
    ImGui::PushID("##panel_header");
    // Pop-out and the panel menu sit at the right end of the first toolbar row and appear only
    // while the pointer is over the panel. Their room is always kept: the toolbar wraps before it
    // (kit::same_line_or_wrap), so nothing moves when they appear and nothing is drawn under them.
    // A panel without a toolbar gets them over its top-right corner instead (draw_entry).
    const ImVec2 start = ImGui::GetCursorPos();
    const float buttons_w = header_buttons_width();
    const float avail = ImGui::GetContentRegionAvail().x;
    const bool toolbar_only = entry.panel->toolbar_only();
    const bool toolbar = has_toolbar(entry);
    entry.buttons_shown = header_buttons_shown(entry); // reads last frame's menu_open
    entry.menu_open = false;
    if (toolbar && entry.buttons_shown) {
        // A one-row panel centres the buttons on its row; others put them on the first toolbar line.
        const float row_h = toolbar_only ? std::max(entry.toolbar_height, ImGui::GetFrameHeight())
                                         : ImGui::GetFrameHeight();
        const float y = start.y + std::floor((row_h - ImGui::GetFrameHeight()) * 0.5F);
        ImGui::SetCursorPos(ImVec2(start.x + std::max(0.0F, avail - buttons_w), y));
        draw_header_buttons(entry);
        ImGui::SetCursorPos(start);
    }

    // Keep the toolbar clear of the buttons.
    const float reserve = buttons_w + ImGui::GetStyle().ItemSpacing.x;
    ImGui::PushClipRect(ImGui::GetCursorScreenPos(),
                        ImVec2(ImGui::GetCursorScreenPos().x + std::max(0.0F, avail - reserve),
                               ImGui::GetWindowPos().y + ImGui::GetWindowSize().y),
                        true);
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    const float saved_work = window->WorkRect.Max.x;
    const float saved_content = window->ContentRegionRect.Max.x;
    window->WorkRect.Max.x = std::max(window->WorkRect.Min.x, saved_work - reserve);
    window->ContentRegionRect.Max.x = std::max(window->ContentRegionRect.Min.x, saved_content - reserve);
    ImGui::BeginGroup();
    entry.panel->draw_toolbar();
    // For the layout check: how far the toolbar reaches past its room (under the panel buttons).
    entry.toolbar_overflow = window->DC.CursorMaxPos.x - window->WorkRect.Max.x;
    ImGui::EndGroup();
    entry.toolbar_height = ImGui::GetItemRectSize().y;
    entry.toolbar_measured = true;
    window->WorkRect.Max.x = saved_work;
    window->ContentRegionRect.Max.x = saved_content;
    ImGui::PopClipRect();
    if (!toolbar) {
        ImGui::SetCursorPos(start); // no toolbar row: the panel starts at the top
    } else {
        // At least the height of the buttons.
        if (ImGui::GetCursorPosY() < start.y + ImGui::GetFrameHeightWithSpacing()) {
            ImGui::SetCursorPosY(start.y + ImGui::GetFrameHeightWithSpacing());
        }
        if (!toolbar_only) {
            ImGui::Separator();
        }
    }
    ImGui::PopID();
}

void PanelHost::draw_corner_buttons(Entry& entry) {
    // Over the panel's top-right corner, in a small child submitted last so it is on top of
    // the panel's own content and child windows (and gets the clicks there).
    if (has_toolbar(entry) || !entry.buttons_shown) {
        return;
    }
    ImGui::PushID("##panel_header");
    const float h = ImGui::GetFrameHeight();
    const float w = header_buttons_width();
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    const ImVec2 pos(window->WorkRect.Max.x - w, window->WorkRect.Min.y);
    const ImVec2 backup = ImGui::GetCursorScreenPos();
    ImGui::SetCursorScreenPos(pos);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0F, 0.0F));
    if (ImGui::BeginChild("##panel_corner", ImVec2(w, h), ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoBackground |
                              ImGuiWindowFlags_NoSavedSettings)) {
        draw_header_buttons(entry);
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::SetCursorScreenPos(backup);
    ImGui::Dummy(ImVec2(0.0F, 0.0F));
    ImGui::PopID();
}

int PanelHost::report_toolbar_overflow() const {
    int found = 0;
    for (const Entry& entry : entries_) {
        if (entry.state->visible && entry.toolbar_overflow > 1.5F) {
            std::fprintf(stderr, "baccan: overflow: toolbar of \"%s\" by %.0f px\n", entry.panel->title(),
                         entry.toolbar_overflow);
            ++found;
        }
    }
    return found;
}

void PanelHost::draw_panel_menu_items(Entry& entry) {
    core::PanelState& state = *entry.state;
    const bool os_windows = supports_os_windows();
    const char* float_label = os_windows ? "Open in its own window" : "Float over the main window";
    if (state.detached) {
        if (ImGui::MenuItem("Dock back into the main window")) {
            set_detached(entry.panel->id(), false);
        }
    } else if (ImGui::MenuItem(float_label)) {
        set_detached(entry.panel->id(), true);
    }
    if (!os_windows) {
        ImGui::SetItemTooltip("This video driver cannot create independent windows");
    }
    ImGui::TextDisabled("Tip: drag the panel's tab to move or float it");
    ImGui::Separator();
    if (ImGui::MenuItem("Hide panel")) {
        hide(entry.panel->id());
    }
}

std::vector<std::pair<std::string, std::string>> PanelHost::list() const {
    std::vector<std::pair<std::string, std::string>> out;
    out.reserve(entries_.size());
    for (const Entry& entry : entries_) {
        out.emplace_back(entry.panel->id(), entry.panel->title());
    }
    return out;
}

void PanelHost::draw_view_menu_items() {
    for (Entry& entry : entries_) {
        core::PanelState& state = *entry.state;
        if (ImGui::BeginMenu(entry.panel->title())) {
            if (ImGui::MenuItem("Visible", nullptr, &state.visible)) {
                dirty_ = true;
            }
            if (ImGui::MenuItem(supports_os_windows() ? "In its own window" : "Floating", nullptr, state.detached)) {
                set_detached(entry.panel->id(), !state.detached);
            }
            ImGui::EndMenu();
        }
    }
}

} // namespace baccan::ui
