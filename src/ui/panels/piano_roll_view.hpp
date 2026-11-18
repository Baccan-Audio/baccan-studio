#pragma once

#include "audio/audio_engine.hpp"
#include "core/command_bus.hpp"
#include "ui/panel.hpp"

#include <cstdint>

namespace baccan::ui {

/// Detachable Piano Roll editor for MIDI clips: pitch/time grid + velocity lane
/// (SPEC UI-6, Issues #37, #38).
class PianoRollView final : public Panel {
public:
    PianoRollView(audio::AudioEngine& engine, core::CommandBus& command_bus) noexcept;
    ~PianoRollView() override = default;

    [[nodiscard]] const char* id() const override { return "piano_roll"; }
    [[nodiscard]] const char* title() const override { return "Piano Roll"; }
    [[nodiscard]] ImVec2 default_detached_size() const override { return {920.0F, 520.0F}; }
    [[nodiscard]] ImGuiWindowFlags window_flags() const override {
        return ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
    }

    void draw_toolbar() override;
    void draw() override;

    /// Selects a MIDI clip for editing and requests focus on the Piano Roll window.
    void open_clip(std::uint32_t track_id, std::uint32_t clip_id) noexcept;

    [[nodiscard]] std::uint32_t active_track_id() const noexcept { return track_id_; }
    [[nodiscard]] std::uint32_t active_clip_id() const noexcept { return clip_id_; }
    [[nodiscard]] bool consume_focus_request() noexcept {
        const bool req = focus_requested_;
        focus_requested_ = false;
        return req;
    }

private:
    enum class DragMode : std::uint8_t {
        None = 0,
        MoveNote,
        ResizeNote,
        EditVelocity,
    };

    void ensure_valid_clip() noexcept;
    [[nodiscard]] double snap_beat(double beat) const noexcept;

    audio::AudioEngine& engine_;
    core::CommandBus& bus_;

    std::uint32_t track_id_ = 1;
    std::uint32_t clip_id_ = 1;
    std::uint32_t selected_note_id_ = 0;
    bool focus_requested_ = false;

    float pixels_per_beat_ = 64.0F;
    float row_height_ = 15.0F;
    float scroll_beats_ = 0.0F;
    int top_pitch_ = 84; // C6 at top of visible range by default
    double snap_step_beats_ = 0.25;
    double default_note_beats_ = 0.5;

    DragMode drag_mode_ = DragMode::None;
    std::uint32_t drag_note_id_ = 0;
    double drag_anchor_beat_ = 0.0;
    double drag_orig_start_ = 0.0;
    double drag_orig_len_ = 0.5;
    int audition_pitch_ = -1;
};

} // namespace baccan::ui
