#pragma once

#include "audio/audio_engine.hpp"
#include "core/command_bus.hpp"
#include "ui/panel.hpp"
#include "ui/panels/piano_roll_view.hpp"

#include <cstdint>

namespace baccan::ui {

/// Timeline View synced 1:1 with `ProjectModel` via `CommandBus`: track creation, time grid with
/// GPU zoom & snap, loop region, MIDI & RAM Audio clip editing, and double-click to Piano Roll
/// (SPEC UI-4, Issues #33..#37, #39).
class TimelineView final : public Panel {
public:
    TimelineView(audio::AudioEngine& engine, core::CommandBus& command_bus,
                 PianoRollView& piano_roll) noexcept;
    ~TimelineView() override = default;

    [[nodiscard]] const char* id() const override { return "timeline"; }
    [[nodiscard]] const char* title() const override { return "Timeline"; }
    [[nodiscard]] ImVec2 default_detached_size() const override { return {1100.0F, 520.0F}; }
    [[nodiscard]] ImGuiWindowFlags window_flags() const override {
        return ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
    }

    void draw_toolbar() override;
    void draw() override;

    [[nodiscard]] std::uint32_t selected_track_id() const noexcept { return selected_track_id_; }
    [[nodiscard]] std::uint32_t selected_clip_id() const noexcept { return selected_clip_id_; }

private:
    enum class ClipDragMode : std::uint8_t {
        None = 0,
        Move,
        Resize,
    };

    [[nodiscard]] double snap_beat(double beat) const noexcept;

    audio::AudioEngine& engine_;
    core::CommandBus& bus_;
    PianoRollView& piano_roll_;

    std::uint32_t selected_track_id_ = 1;
    std::uint32_t selected_clip_id_ = 0;

    float pixels_per_beat_ = 36.0F;
    float scroll_beats_ = 0.0F;
    double snap_step_beats_ = 1.0;

    ClipDragMode drag_mode_ = ClipDragMode::None;
    std::uint32_t drag_track_id_ = 0;
    std::uint32_t drag_clip_id_ = 0;
    double drag_anchor_beat_ = 0.0;
    double drag_orig_start_ = 0.0;
    double drag_orig_len_ = 4.0;
};

} // namespace baccan::ui
