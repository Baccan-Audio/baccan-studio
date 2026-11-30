#pragma once

#include "audio/audio_engine.hpp"
#include "core/command_bus.hpp"
#include "ui/panel.hpp"

#include <cstdint>
#include <vector>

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
        Marquee,
        GlideNote, ///< slant the note: drag its left/right half up or down
        EditController, ///< M25: drag a point of the controller / pitch-bend lane
    };

    /// M25 bottom lane: velocity stems (default) or a controller curve.
    enum class LaneKind : std::uint8_t { Velocity, CC, PitchBend, ChannelPressure };
    LaneKind lane_kind_ = LaneKind::Velocity;
    std::uint8_t lane_cc_ = 1;
    std::uint32_t ctrl_drag_point_ = 0;
    [[nodiscard]] std::string lane_label() const;

    void ensure_valid_clip() noexcept;
    [[nodiscard]] double snap_beat(double beat) const noexcept;

    // ---- Selection helpers ----------------------------------------------------------------------
    [[nodiscard]] bool is_selected(std::uint32_t note_id) const noexcept;
    void select_only(std::uint32_t note_id);
    void toggle_selected(std::uint32_t note_id);
    void add_selected(std::uint32_t note_id);
    void clear_selection() noexcept { selected_notes_.clear(); }
    /// Quantizes the selected notes (all when none selected) to the snap grid (M22).
    void quantize_selection(float strength);
    /// Drops selected IDs that no longer exist in the clip (after undo/delete).
    void prune_selection(const core::ClipModel& clip);

    // ---- Keyboard shortcuts (focused window) ------------------------------------------------------
    void handle_shortcuts(const core::ClipModel& clip);
    void delete_selection();
    void copy_selection(const core::ClipModel& clip);
    void paste_clipboard(const core::ClipModel& clip, double at_beat);
    void nudge_selection(const core::ClipModel& clip, int semitones, double beats);

    audio::AudioEngine& engine_;
    core::CommandBus& bus_;

    std::uint32_t track_id_ = 1;
    std::uint32_t clip_id_ = 1;
    std::vector<std::uint32_t> selected_notes_;
    std::vector<core::MidiNote> clipboard_;
    bool focus_requested_ = false;

    float pixels_per_beat_ = 64.0F;
    float row_height_ = 15.0F;
    float scroll_beats_ = 0.0F;
    int top_pitch_ = 84; // C6 at top of visible range by default
    double snap_step_beats_ = 0.25;
    double default_note_beats_ = 0.5;

    DragMode drag_mode_ = DragMode::None;
    std::uint32_t drag_note_id_ = 0;      ///< Note under the cursor that started the drag
    double drag_anchor_beat_ = 0.0;
    int drag_anchor_pitch_ = 60;
    std::vector<core::MidiNote> drag_orig_notes_; ///< Snapshot of selected notes at drag start
    bool drag_moved_ = false;

    // Marquee (rubber-band) selection in beat/pitch space so it survives scrolling
    double marquee_beat0_ = 0.0;
    float marquee_pitch0_ = 0.0F;
    bool marquee_additive_ = false;

    // Glide editing (M23): while on, dragging a note slants it (left half = start, right = end).
    bool glide_mode_ = false;
    bool glide_end_ = true;          ///< which end the current glide drag edits
    float drag_anchor_pitch_f_ = 0.0F;

    int audition_pitch_ = -1;
};

} // namespace baccan::ui
