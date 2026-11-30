#pragma once

#include "audio/audio_edit_service.hpp"
#include "audio/audio_engine.hpp"
#include "audio/tune_render.hpp"
#include "core/audio_edit.hpp"
#include "core/command_bus.hpp"
#include "ui/panel.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>

namespace baccan::ui {

/// The Audio Editor: the waveform of one audio clip with sample-accurate selection, preview playback
/// and the editing operations of `core::AudioEditOp`. Files are never overwritten and every change
/// is one undo step (docs/AUDIO_EDITOR.md). Positions are source frames counted from the first frame
/// the clip plays.
class AudioEditorView final : public Panel {
public:
    AudioEditorView(audio::AudioEngine& engine, core::CommandBus& command_bus, audio::AudioEditService& service,
                    audio::TuneRenderService* renderer = nullptr) noexcept;
    ~AudioEditorView() override = default;

    [[nodiscard]] const char* id() const override { return "audio_editor"; }
    [[nodiscard]] const char* title() const override { return "Audio Editor"; }
    [[nodiscard]] ImVec2 default_detached_size() const override { return {1200.0F, 680.0F}; }
    [[nodiscard]] ImGuiWindowFlags window_flags() const override {
        return ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
    }
    [[nodiscard]] bool visible_by_default() const override { return false; }

    void draw_toolbar() override;
    void draw() override;

    /// Edits this audio clip, with `selection` selected (default: nothing, cursor at the start).
    void open_clip(std::uint32_t track_id, std::uint32_t clip_id,
                   std::optional<core::FrameRange> selection = std::nullopt);
    /// Edits the sample of a Baccan Sampler zone instead of a clip: the same operations, applied to
    /// every zone that plays the file.
    void open_zone(std::uint32_t track_id, std::uint32_t zone_id,
                   std::optional<core::FrameRange> selection = std::nullopt);
    /// The zone being edited; nullopt while a clip is.
    [[nodiscard]] std::optional<std::uint32_t> zone_id() const noexcept { return zone_id_; }
    [[nodiscard]] std::uint32_t track_id() const noexcept { return track_id_; }
    [[nodiscard]] std::uint32_t clip_id() const noexcept { return clip_id_; }
    [[nodiscard]] core::FrameRange selection() const noexcept { return selection_; }
    void set_selection(core::FrameRange selection) noexcept {
        selection_ = selection;
        anchor_ = selection.begin;
    }
    /// Fills the view with the selection (done when the waveform is next drawn).
    void zoom_to_selection_soon() noexcept { zoom_selection_pending_ = true; }
    /// Runs an operation on the selection with the values of the panel's fields.
    void run(core::AudioEditOp op);

    /// Plays the selection (or from the cursor to the end); `stop` ends it.
    void play();
    void stop();
    [[nodiscard]] bool playing() const noexcept { return engine_.is_range_auditioning(play_serial_); }
    [[nodiscard]] bool loop() const noexcept { return loop_; }
    /// Call once per UI frame, drawn or not: ends the preview when the transport takes over.
    void update_playback();

    // ---- The last frame, for UI tests -------------------------------------------------------------
    /// {x0, y0, x1, y1} of the waveform area.
    [[nodiscard]] ImVec4 wave_screen_rect() const noexcept { return wave_rect_; }
    [[nodiscard]] ImVec4 overview_screen_rect() const noexcept { return overview_rect_; }
    /// The button of an operation; nullopt when it was not drawn.
    [[nodiscard]] std::optional<ImVec4> button_rect(core::AudioEditOp op) const noexcept;
    [[nodiscard]] ImVec4 save_sample_rect() const noexcept { return save_rect_; }
    [[nodiscard]] ImVec4 clip_gain_rect() const noexcept { return gain_rect_; }
    /// True when the panel is too small for rows of buttons and shows menus instead.
    [[nodiscard]] bool compact() const noexcept { return compact_; }
    /// Compact layout: the Edit (0), Process (1), Level (2) and View (3) menu buttons.
    [[nodiscard]] ImVec4 menu_rect(std::size_t menu) const noexcept { return menu_rects_[menu % 4]; }
    [[nodiscard]] ImVec4 limit_peaks_rect() const noexcept { return limit_rect_; }
    /// {first visible frame, frames per pixel}.
    [[nodiscard]] std::pair<double, double> visible_range() const noexcept { return {view_first_, view_spp_}; }
    [[nodiscard]] const std::string& message() const noexcept { return message_; }
    [[nodiscard]] bool message_is_error() const noexcept { return message_is_error_; }
    /// Frames of audio the shown clip plays (0: nothing shown).
    [[nodiscard]] std::size_t length() const noexcept { return shown_.region.length(); }

private:
    enum class Drag : std::uint8_t { None, Select, Pan, Overview };

    /// What is drawn: the clip and its audio, kept while the audio of a newer version loads.
    struct Shown {
        core::ClipModel clip;
        core::ClipAudioRegion region;
        std::shared_ptr<const core::WaveformPeaks> peaks;
    };
    struct Context;

    [[nodiscard]] bool build_context(Context& ctx);
    void draw_controls(const Context& ctx);
    void draw_banner(const Context& ctx);
    void draw_canvas(const Context& ctx, ImVec2 size);
    void draw_status(const Context& ctx);
    void draw_waveform(const Context& ctx, ImDrawList* dl);
    void draw_ruler(ImDrawList* dl, ImVec4 rect) const;
    void draw_overview(const Context& ctx, ImDrawList* dl);
    void handle_input(const Context& ctx);
    void handle_shortcuts(const Context& ctx);
    /// One operation button; disabled with the reason as its tooltip.
    void op_button(const Context& ctx, core::AudioEditOp op, const char* label, const char* help);
    bool op_menu_item(const Context& ctx, core::AudioEditOp op, const char* label, const char* shortcut);
    void draw_edit_items(const Context& ctx);
    void draw_process_items(const Context& ctx);
    void draw_mono_items();
    void draw_view_items();
    void draw_level_controls(const Context& ctx, bool stacked);
    void draw_play_controls();
    void draw_save_button(const Context& ctx);
    void draw_wave_menu(const Context& ctx);
    [[nodiscard]] std::string why_not(core::AudioEditOp op) const;
    void say(std::string message, bool error);
    void follow_job();

    void fit_view() noexcept;
    void zoom_to_selection() noexcept;
    void zoom(double factor, float at_x) noexcept;
    void clamp_view() noexcept;
    [[nodiscard]] double frame_of_x(float x) const noexcept;
    [[nodiscard]] float x_of_frame(double frame) const noexcept;
    /// A position from the mouse: a whole frame, moved to a zero crossing when that is on.
    [[nodiscard]] std::size_t position_at(const Context& ctx, float x) const noexcept;
    void move_cursor(std::size_t frame, bool extend) noexcept;
    /// The clip being edited (a sampler zone seen as one); nullopt when it is gone.
    [[nodiscard]] std::optional<core::ClipModel> target_clip() const;
    /// The tempo the target is timed with (a zone does not follow the project's).
    [[nodiscard]] core::TempoMap target_tempo() const;
    void retarget(std::uint32_t track_id, std::uint32_t clip_id, std::optional<std::uint32_t> zone_id,
                  std::optional<core::FrameRange> selection);

    audio::AudioEngine& engine_;
    core::CommandBus& bus_;
    audio::AudioEditService& service_;
    audio::TuneRenderService* renderer_ = nullptr;

    bool has_target_ = false;
    std::uint32_t track_id_ = 0;
    std::uint32_t clip_id_ = 0;
    std::optional<std::uint32_t> zone_id_; ///< set while a sampler zone is the target
    std::uint64_t generation_ = 0; ///< of the project the clip belongs to
    Shown shown_;

    core::FrameRange selection_; ///< empty: the cursor is at `begin`
    std::size_t anchor_ = 0;     ///< the fixed end while the selection is extended

    double view_first_ = 0.0; ///< frame at the left edge
    double view_spp_ = 1.0;   ///< frames per pixel
    bool fit_pending_ = true;
    bool zoom_selection_pending_ = false;
    float amplitude_ = 1.0F; ///< vertical zoom
    ImVec4 wave_rect_{0.0F, 0.0F, 0.0F, 0.0F};
    ImVec4 ruler_rect_{0.0F, 0.0F, 0.0F, 0.0F};
    ImVec4 overview_rect_{0.0F, 0.0F, 0.0F, 0.0F};
    std::array<std::optional<ImVec4>, core::kAudioEditOpCount> buttons_{};

    bool compact_ = false;
    std::array<ImVec4, 4> menu_rects_{};
    ImVec4 limit_rect_{0.0F, 0.0F, 0.0F, 0.0F};
    ImVec4 save_rect_{0.0F, 0.0F, 0.0F, 0.0F};
    ImVec4 gain_rect_{0.0F, 0.0F, 0.0F, 0.0F};

    Drag drag_ = Drag::None;
    double drag_view_first_ = 0.0;
    float drag_from_x_ = 0.0F;
    bool drag_moved_ = false;

    // The last measurement shown (kept while the same range is measured again).
    std::optional<core::AudioStats> stats_;
    core::FrameRange stats_range_;
    std::shared_ptr<const core::AudioClipBuffer> stats_source_;

    // The values of the level fields.
    float gain_db_ = 3.0F;
    float peak_db_ = -1.0F;
    float lufs_ = -14.0F;
    bool limit_peaks_ = true;
    bool snap_zero_ = false;
    core::MonoSource mono_source_ = core::MonoSource::Mix;

    std::uint64_t pending_job_ = 0;
    std::string message_;
    bool message_is_error_ = false;

    bool loop_ = false;
    std::uint32_t play_serial_ = 0;
    core::FrameRange play_range_;
    bool transport_stopped_seen_ = false;
};

} // namespace baccan::ui
