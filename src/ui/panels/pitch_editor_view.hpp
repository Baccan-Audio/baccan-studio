#pragma once

#include "audio/audio_engine.hpp"
#include "audio/tune_render.hpp"
#include "audio/tune_service.hpp"
#include "core/command_bus.hpp"
#include "core/pitch_edit.hpp"
#include "ui/panel.hpp"
#include "ui/panels/pitch_editor_harmony.hpp"

#include <functional>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace baccan::ui {

/// Baccan Tune's pitch editor (M26): the notes of one audio clip as "blobs" over a piano grid, with
/// the detected and the edited pitch curve, a waveform lane, an overview bar and a note inspector.
/// Edits are non-destructive and undoable (CommandBus), saved with the project, and rendered in the
/// background (`audio::TuneRenderService`): the timeline, Play and Solo play the edited audio.
class PitchEditorView final : public Panel {
public:
    PitchEditorView(audio::AudioEngine& engine, core::CommandBus& command_bus, audio::TuneService& service,
                    audio::TuneRenderService* renderer = nullptr) noexcept;
    ~PitchEditorView() override = default;

    [[nodiscard]] const char* id() const override { return "pitch_editor"; }
    [[nodiscard]] const char* title() const override { return "Pitch Editor"; }
    [[nodiscard]] ImVec2 default_detached_size() const override { return {1280.0F, 720.0F}; }
    [[nodiscard]] ImGuiWindowFlags window_flags() const override {
        return ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
    }
    [[nodiscard]] bool visible_by_default() const override { return false; }

    void draw_toolbar() override;
    void draw() override;

    /// What is heard while a note is clicked or dragged in pitch.
    enum class PreviewMode : std::uint8_t { Off = 0, Voice, Tone };
    void set_preview_mode(PreviewMode mode) noexcept { preview_mode_ = mode; }
    [[nodiscard]] PreviewMode preview_mode() const noexcept { return preview_mode_; }
    /// Called when the user changes the preview mode, so that it can be remembered.
    void set_preview_changed_handler(std::function<void(PreviewMode)> handler) {
        preview_changed_ = std::move(handler);
    }

    /// Edits this audio clip (starts the background analysis if needed).
    void open_clip(std::uint32_t track_id, std::uint32_t clip_id);
    /// Selects notes by id and scrolls to them (ids the clip does not have are dropped).
    void select_notes(const std::vector<std::uint32_t>& note_ids) {
        selected_ = note_ids;
        reveal_pending_ = !note_ids.empty();
    }
    [[nodiscard]] const std::vector<std::uint32_t>& selected_notes() const noexcept { return selected_; }

    /// Screen geometry of the last frame, for UI tests: {x0, centre y, x1, half height} of a note,
    /// and {x0, y0, x1, y1} of the note grid. Nullopt when the note was not on screen.
    [[nodiscard]] std::optional<ImVec4> note_screen_rect(std::uint32_t note_id) const;
    [[nodiscard]] ImVec4 grid_screen_rect() const noexcept { return grid_rect_; }
    /// The text of the render indicator drawn in the last frame ("" when none), for UI tests.
    [[nodiscard]] const std::string& render_notice() const noexcept { return render_notice_; }
    /// The "Harmony..." button of the last frame {x0, y0, x1, y1} and the window it opens, for UI tests.
    [[nodiscard]] ImVec4 harmony_button_rect() const noexcept { return harmony_rect_; }
    [[nodiscard]] const HarmonyDialog& harmony() const noexcept { return harmony_; }
    /// Audio without a note drawn in the last frame: {x0, centre y, x1, half height}, for UI tests
    /// (stored blocks are also in `note_screen_rect` under their id).
    [[nodiscard]] const std::vector<ImVec4>& unpitched_screen_rects() const noexcept { return block_rects_; }
    /// The last message of an action that did not do all it was asked ("" = none), for UI tests.
    [[nodiscard]] const std::string& notice() const noexcept { return notice_; }
    /// Detection settings being analysed (background) before they are applied, for UI tests.
    [[nodiscard]] const std::optional<tune::DetectionSettings>& pending_detection() const noexcept {
        return pending_detection_;
    }
    /// Asks for the clip to be analysed with `settings` (the Sensitivity control): applied once the
    /// analysis is ready, after a confirmation when edits would be lost.
    void request_detection(const tune::DetectionSettings& settings) {
        pending_detection_ = tune::clamp(settings);
        confirm_open_ = false;
    }

private:
    enum class Tool : std::uint8_t { Pitch, Time, Split, Boundary, Add };
    enum class Drag : std::uint8_t {
        None, PitchMove, TimeMove, StartEdge, EndEdge, BoundaryStart, BoundaryEnd, AddSpan, Marquee, Pan, Seek, Overview
    };

    /// What the frame being drawn is about (rebuilt every frame).
    struct Context;
    /// Screen layout of the canvas.
    struct Layout;

    /// Visible range: `t0` clip-relative timeline seconds at the left edge, `spp` seconds per pixel,
    /// `top` the pitch (heard MIDI) at the top edge, `row` pixels per semitone.
    struct View {
        double t0 = 0.0;
        double spp = 0.01;
        double top = 80.0;
        double row = 18.0;
    };

    [[nodiscard]] bool build_context(Context& ctx);
    void draw_controls(Context& ctx);
    void draw_detection_popup(Context& ctx);
    void draw_detection_confirm(Context& ctx);
    /// Follows a re-analysis with other detection settings: applies it when ready.
    void update_detection(Context& ctx);
    void apply_detection(Context& ctx, const tune::RebaseResult& result);
    void draw_unpitched(const Context& ctx, const Layout& l);
    /// The found (not stored) unpitched block under the mouse, or -1.
    [[nodiscard]] int hit_block(const Context& ctx, const Layout& l, ImVec2 mouse) const;
    /// Stores the found block `index` so it can be edited (joins the following drag's undo step).
    std::uint32_t store_block(Context& ctx, int index);
    void add_note_over(Context& ctx, double from_s, double to_s, double heard_midi);
    void convert_selection(Context& ctx);
    void set_notice(std::string text);
    void draw_render_notice(const Context& ctx);
    void draw_canvas(Context& ctx, ImVec2 size);
    void draw_inspector(Context& ctx);
    void draw_inspector_selection(Context& ctx);
    void draw_inspector_clip(Context& ctx);
    void draw_analysis_card(const Context& ctx, const Layout& l);

    void draw_ruler(const Context& ctx, const Layout& l);
    void draw_grid(const Context& ctx, const Layout& l);
    void draw_clip_edges(const Context& ctx, const Layout& l);
    void draw_keys(const Context& ctx, const Layout& l);
    void draw_notes(const Context& ctx, const Layout& l);
    void draw_curves(const Context& ctx, const Layout& l);
    void draw_wave_lane(const Context& ctx, const Layout& l);
    void draw_overview(const Context& ctx, const Layout& l);
    void draw_playhead(const Context& ctx, const Layout& l);

    void handle_view_input(const Context& ctx, const Layout& l);
    void handle_grid_input(Context& ctx, const Layout& l);
    void handle_shortcuts(Context& ctx);
    void note_context_menu(Context& ctx);
    void animate_view(const Context& ctx, const Layout& l);
    void fit_view(const Context& ctx, const Layout& l, bool animate);
    void follow_playhead(const Context& ctx, const Layout& l);
    void reveal_selection(const Context& ctx, const Layout& l); ///< scrolls the selection into view
    void update_playback(const Context& ctx);

    void begin_drag(Context& ctx, const Layout& l, Drag mode, std::uint32_t note_id);
    void update_drag(Context& ctx, const Layout& l);
    void end_drag();
    void cancel_drag();

    // ---- Actions (also bound to keys and buttons) -----------------------------------------------
    void split_at(Context& ctx, std::uint32_t note_id, double source_s);
    void split_at_playhead(Context& ctx);
    void merge_selection(Context& ctx);
    void correct_selection(Context& ctx, float amount);
    void reset_selection(Context& ctx);
    /// Plays the preview of note `preview_note_` if one is waiting (see `PreviewMode`).
    void update_preview(const Context& ctx);
    void draw_style_items(Context& ctx); ///< the entries of the "Style" menus
    /// A ready-made sound for the selected notes, or all of the clip's notes. One undo step.
    void apply_style(Context& ctx, tune::Style style);
    void transpose_selection(Context& ctx, int steps, bool cents);
    void nudge_selection(Context& ctx, double seconds);
    void select_neighbour(Context& ctx, int direction);
    /// Applies `change` to the selected notes as part of a slider drag (one undo step).
    template <typename Fn>
    void edit_selected(Context& ctx, const Fn& change);

    // ---- Playback -----------------------------------------------------------------------------------
    void play_in_mix(const Context& ctx);
    void play_solo(const Context& ctx, double from_t, double to_t);
    void hear_selection(const Context& ctx);
    void stop_playback();
    /// Playhead position in clip-relative timeline seconds (solo preview or transport).
    [[nodiscard]] double playhead_t(const Context& ctx) const;

    // ---- Coordinates ---------------------------------------------------------------------------------
    [[nodiscard]] float x_of_t(const Layout& l, double t) const noexcept;
    [[nodiscard]] double t_of_x(const Layout& l, float x) const noexcept;
    [[nodiscard]] float y_of_midi(const Layout& l, double midi) const noexcept;
    [[nodiscard]] double midi_of_y(const Layout& l, float y) const noexcept;
    [[nodiscard]] float x_of_source(const Context& ctx, const Layout& l, double source_s) const noexcept;
    [[nodiscard]] double source_of_x(const Context& ctx, const Layout& l, float x) const noexcept;

    [[nodiscard]] bool is_selected(std::uint32_t note_id) const noexcept;
    void select_only(std::uint32_t note_id);
    void toggle_selected(std::uint32_t note_id);
    /// The note under the mouse (0 = none) and which part of it (-1 start edge, 0 body, 1 end edge).
    [[nodiscard]] std::uint32_t hit_note(const Context& ctx, const Layout& l, ImVec2 mouse, int& part) const;
    [[nodiscard]] float blob_half_height(const Layout& l) const noexcept;

    audio::AudioEngine& engine_;
    core::CommandBus& bus_;
    audio::TuneService& service_;
    audio::TuneRenderService* renderer_ = nullptr;
    std::string render_notice_;
    HarmonyDialog harmony_;
    ImVec4 harmony_rect_{0.0F, 0.0F, 0.0F, 0.0F};
    // "Vocoder..." (0.2): send the corrected notes to a Baccan Vocoder keyed from this voice.
    bool vocoder_mute_voice_ = true;
    int vocoder_octave_ = 0;
    std::string vocoder_message_;

    // ---- Target clip ----------------------------------------------------------------------------------
    bool has_target_ = false;
    std::uint32_t track_id_ = 0;
    std::uint32_t clip_id_ = 0;
    std::shared_ptr<const core::AudioClipBuffer> buffer_; ///< of the clip when opened
    bool analysis_requested_ = false;

    // ---- Cached derived data ------------------------------------------------------------------------------
    struct Peaks {
        std::shared_ptr<const core::AudioClipBuffer> buffer;
        std::vector<float> blocks; ///< max |sample| of both channels per kPeakBlock frames
        float highest = 0.05F;
    };
    Peaks peaks_;
    [[nodiscard]] float peak_between(double buffer_from_s, double buffer_to_s) const noexcept;
    std::shared_ptr<const tune::PitchEdit> curve_edit_;
    std::shared_ptr<const audio::PitchAnalysis> curve_analysis_;
    double curve_transpose_ = 0.0;
    std::vector<tune::EditFrame> curve_; ///< edit_frames() of the shown edit

    std::vector<std::pair<std::uint32_t, ImVec4>> note_rects_; ///< drawn in the last frame
    std::shared_ptr<const tune::PitchEdit> blocks_edit_;
    std::shared_ptr<const audio::PitchAnalysis> blocks_analysis_;
    std::vector<tune::UnpitchedBlock> blocks_;
    std::vector<ImVec4> block_rects_;
    // ---- Detection settings ------------------------------------------------------------------------------
    std::optional<tune::DetectionSettings> pending_detection_; ///< being analysed, then applied
    tune::DetectionSettings advanced_;                         ///< the values in the Advanced section
    bool advanced_open_ = false;
    bool confirm_open_ = false;
    tune::RebaseResult confirm_;                                 ///< what applying would keep and lose
    std::string notice_;
    std::chrono::steady_clock::time_point notice_since_{};
    double add_from_s_ = 0.0;  ///< Add tool: where the drag started (source seconds, output time)
    double add_midi_ = 60.0;   ///< ... and the pitch (heard)
    ImVec4 grid_rect_{0.0F, 0.0F, 0.0F, 0.0F};

    // ---- View -----------------------------------------------------------------------------------------------
    View view_;
    View goal_;
    bool fit_pending_ = true;
    bool view_ready_ = false;
    bool reveal_pending_ = false;
    bool zoom_x_anchored_ = false;
    bool zoom_y_anchored_ = false;
    double anchor_t_ = 0.0;
    float anchor_px_ = 0.0F;
    double anchor_midi_ = 0.0;
    float anchor_py_ = 0.0F;

    // ---- Tools and options --------------------------------------------------------------------------------
    Tool tool_ = Tool::Pitch;
    tune::SnapMode snap_ = tune::SnapMode::Semitone;
    bool follow_ = true;
    bool show_inspector_ = true;

    // ---- Selection and interaction --------------------------------------------------------------------------
    std::vector<std::uint32_t> selected_;
    std::uint32_t hover_note_ = 0;
    int hover_part_ = 0;
    std::uint32_t menu_note_ = 0;
    double menu_source_s_ = 0.0;
    float hover_time_ = 0.0F; ///< how long the mouse has rested on `hover_note_`
    double hover_source_s_ = -1.0;

    Drag drag_ = Drag::None;
    std::shared_ptr<const tune::PitchEdit> drag_base_; ///< the edit when the drag started
    std::uint32_t drag_note_ = 0;
    ImVec2 drag_from_{0.0F, 0.0F};
    bool drag_started_ = false;  ///< moved beyond the click threshold
    bool drag_changed_ = false;  ///< an undo step was made
    View drag_view_;
    double marquee_t_ = 0.0;
    double marquee_midi_ = 0.0;
    std::vector<std::uint32_t> marquee_base_;
    int overview_mode_ = 0; ///< -1 left edge, 0 move, 1 right edge
    double overview_grab_ = 0.0;
    double last_seek_s_ = -1.0;

    // ---- Playback ---------------------------------------------------------------------------------------------
    bool own_transport_ = false; ///< the editor started the transport and stops it at the clip end
    bool own_transport_seen_ = false;
    std::chrono::steady_clock::time_point own_transport_since_;
    bool solo_ = false;
    double solo_from_t_ = 0.0;
    double solo_length_s_ = 0.0;
    std::chrono::steady_clock::time_point solo_since_;
    PreviewMode preview_mode_ = PreviewMode::Voice;
    std::function<void(PreviewMode)> preview_changed_;
    std::uint32_t preview_note_ = 0; ///< note to be heard (0: none waiting)
    double preview_pitch_ = -1000.0; ///< the heard pitch of the last preview of the current drag
    std::chrono::steady_clock::time_point preview_since_{};
};

} // namespace baccan::ui
