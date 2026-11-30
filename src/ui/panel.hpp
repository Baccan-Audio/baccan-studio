#pragma once

#include <imgui.h>

namespace baccan::ui {

/// Base class for every dockable/detachable view (Transport, Timeline, Mixer, …).
///
/// The PanelHost owns window creation, docking and the Detached toggle; a panel only draws its
/// contents. `id()` must be stable across releases because it keys persisted settings and the
/// ImGui window identity (`"<title>###<id>"`).
class Panel {
public:
    Panel() = default;
    Panel(const Panel&) = delete;
    Panel& operator=(const Panel&) = delete;
    Panel(Panel&&) = delete;
    Panel& operator=(Panel&&) = delete;
    virtual ~Panel() = default;

    [[nodiscard]] virtual const char* id() const = 0;
    [[nodiscard]] virtual const char* title() const = 0;
    [[nodiscard]] virtual ImVec2 default_detached_size() const { return {720.0F, 420.0F}; }
    [[nodiscard]] virtual ImGuiWindowFlags window_flags() const { return ImGuiWindowFlags_None; }
    /// false: the panel starts hidden until something shows it (View menu, "Edit pitch...").
    [[nodiscard]] virtual bool visible_by_default() const { return true; }

    /// Optional toolbar drawn on the same row as the host's Detach/Dock button.
    virtual void draw_toolbar() {}

    /// Main contents.
    virtual void draw() = 0;
};

} // namespace baccan::ui
