#pragma once

#include "core/background_tasks.hpp"

#include <imgui.h>

namespace baccan::ui {

/// The activity indicator at the top of the window (docs/ACTIVITY.md): what the program is doing in
/// the background, read from `core::JobRegistry::global()`. One job: what it does (and its
/// progress); several: how many. Hovering opens a list of every job with its progress and, where
/// it can be stopped, a Cancel button. Jobs that just ended stay a moment with a tick or a cross.
///
/// The look lives here only; the registry knows nothing of Dear ImGui.
class ActivityIndicator {
public:
    /// Draws it in the current menu bar, ending at `right_x` (window coordinates) or after what is
    /// already on the line, whichever is further right. Nothing is drawn while idle.
    void draw_in_menu_bar(float right_x);

    /// Width it needs now (0 while idle).
    [[nodiscard]] float width() const;

    /// Tests and screenshots: keep the list open.
    void set_list_pinned(bool pinned) noexcept { pinned_ = pinned; }
    [[nodiscard]] bool list_open() const noexcept { return list_open_; }

private:
    void draw_list(const ImVec2& anchor_min, const ImVec2& anchor_max);

    bool list_open_ = false;
    bool pinned_ = false;
    double left_at_ = -1.0; ///< when the mouse left the indicator and its list
};

/// An animated spinner (an arc that turns) at the cursor, `radius` pixels; advances the cursor.
void draw_spinner(float radius, ImU32 color = 0);

/// True while the indicator animates (something runs, or just ended): the window keeps redrawing
/// at a modest rate (see AppShell::throttle_wait_ms).
[[nodiscard]] bool activity_needs_redraw();

/// Wakes an idle UI loop from any thread (an SDL user event).
void wake_ui();
/// Suppresses SDL event pushes from background threads before SDL_Quit().
void set_ui_events_enabled(bool enabled) noexcept;

/// The application's queues for slow work (set up by AppShell).
core::BackgroundTasks& background_tasks();
core::AfterFrameQueue& after_frame_queue();

/// Screenshots of the indicator: `BACCAN_ACTIVITY_PREVIEW=N` starts N stand-in jobs that run until
/// the program ends, and `BACCAN_ACTIVITY_PREVIEW_OPEN=1` keeps the list open. A debug aid; it
/// does nothing without the variables.
void start_activity_preview_from_env(ActivityIndicator& indicator);

} // namespace baccan::ui
