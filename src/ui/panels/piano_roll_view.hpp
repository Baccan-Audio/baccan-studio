#pragma once

#include "audio/audio_engine.hpp"
#include "core/command_bus.hpp"
#include "ui/panel.hpp"

#include <cstdint>
#include <functional>
#include <utility>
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

    /// Once per frame, after the panels were drawn: a note previewed by a panel that was not drawn
    /// (hidden, closed) is released, so that nothing keeps sounding.
    void end_frame() noexcept;
    /// The note a click or drag in the grid is previewing (-1: none).
    [[nodiscard]] int previewed_pitch() const noexcept { return preview_pitch_; }
    /// Called with the beat a click on the ruler moved the playhead to.
    void set_seek_listener(std::function<void(double)> listener) { seek_listener_ = std::move(listener); }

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
    // ---- Song / clip playback, ruler and note preview (piano_roll_playback.cpp) --------------------
    void draw_play_mode_switch();
    /// While a clip plays alone, it is the one shown here: follows a change of the shown clip.
    void follow_shown_clip() noexcept;
    /// Click or drag on the ruler: moves the playhead (Shift snaps, as on the Timeline).
    void scrub_ruler(double clip_start_beat, bool over_ruler, float grid_x0, float grid_x1);
    /// Sounds the note held in the grid and releases it when it is let go.
    void update_note_preview(const core::ClipModel& clip);
    void release_note_preview() noexcept;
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
    double last_snap_beats_ = 0.25; ///< the step the snap toggle comes back to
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

    std::function<void(double)> seek_listener_;
    std::pair<std::uint32_t, std::uint32_t> shown_clip_{}; ///< (track, clip) of the last frame
    bool scrubbing_ = false;
    double last_scrub_beat_ = -1.0;
    int preview_pitch_ = -1;
    std::uint32_t preview_track_ = 0;
    double preview_until_ = 0.0; ///< a short click still sounds this long (ImGui time)
    bool drawn_ = false;         ///< `draw` ran to its end in this frame
};

} // namespace baccan::ui
