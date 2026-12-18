#pragma once

#include "audio/audio_engine.hpp"
#include "audio/tune_render.hpp"
#include "core/command_bus.hpp"
#include "ui/panel.hpp"
#include "ui/panels/piano_roll_view.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <unordered_map>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

struct ImDrawList;

namespace baccan::ui {

/// Timeline View synced 1:1 with `ProjectModel` via `CommandBus`: track creation, time grid with
/// GPU zoom & snap, loop region, MIDI & RAM Audio clip editing, Automation Lanes (M6), and
/// double-click to Piano Roll (SPEC UI-4, Issues #33..#37, #39).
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
    /// Ids of the clips selected on the timeline (the multi-selection, else the single clip).
    [[nodiscard]] std::vector<std::uint32_t> selected_clip_ids() const {
        std::vector<std::uint32_t> ids;
        for (const auto& ref : selected_clips_) {
            ids.push_back(ref.clip_id);
        }
        if (ids.empty() && selected_clip_id_ != 0U) {
            ids.push_back(selected_clip_id_);
        }
        return ids;
    }
    [[nodiscard]] std::uint32_t selected_clip_id() const noexcept { return selected_clip_id_; }
    /// Counts clicks that selected a track header or a clip (the Inspector follows each one, also
    /// a click on what was already selected); `clicked_track_id()` is the track of the last.
    [[nodiscard]] std::uint64_t selection_clicks() const noexcept { return selection_clicks_; }
    [[nodiscard]] std::uint32_t clicked_track_id() const noexcept { return clicked_track_id_; }

    // ---- Loop region & markers (M14), also used by global shortcuts / transport bar ----------
    void toggle_loop();
    /// Sets (and enables) the loop region; `coalesce` merges drag frames into one undo step.
    void set_loop(bool enabled, double start_beat, double end_beat, bool coalesce = false);
    void loop_selection();     ///< Loop around the selected clips (or the selected track's clips)
    void loop_whole_song();
    void add_marker_at_playhead();
    void jump_to_marker(int direction); ///< -1 previous, +1 next (relative to the playhead)
    void seek_to_beat(double beat);
    /// Scrolls so that `beat` is in view at the next draw (a playhead moved from elsewhere).
    void reveal_beat(double beat) noexcept { reveal_beat_ = beat; }

    /// Baccan Tune: clips whose pitch edits are still being rendered show it in their title.
    void set_tune_renderer(const audio::TuneRenderService* renderer) noexcept { tune_renderer_ = renderer; }
    /// "Edit pitch..." in an audio clip's menu (Baccan Tune).
    void set_pitch_editor_opener(std::function<void(std::uint32_t track_id, std::uint32_t clip_id)> open) {
        open_pitch_editor_ = std::move(open);
    }
    /// "Send to Sampler" on an audio clip: `target_track_id` 0 = a new sampler track.
    void set_send_to_sampler_handler(
        std::function<void(std::uint32_t track_id, std::uint32_t clip_id, std::uint32_t target_track_id)> send) {
        send_to_sampler_ = std::move(send);
    }
    /// "Edit audio..." and a double click on an audio clip: the owner shows the Audio Editor.
    void set_audio_editor_opener(std::function<void(std::uint32_t track_id, std::uint32_t clip_id)> open) {
        open_audio_editor_ = std::move(open);
    }

    /// 0.2 Teleprompter: the Lyrics lane's menu shows the Teleprompter panel (`edit`: its text
    /// editor).
    void set_lyrics_opener(std::function<void(bool edit)> open) { open_lyrics_ = std::move(open); }

    /// Where Freeze / Bounce write their rendered audio (the recordings folder of the project).
    void set_render_directory(std::function<std::filesystem::path()> dir) {
        render_dir_ = std::move(dir);
    }
    /// Short messages about what a menu action did (the app's status line).
    void set_notifier(std::function<void(const std::string&)> notify) { notify_ = std::move(notify); }
    /// What the empty-song card offers besides adding tracks and clips (File menu actions).
    struct EmptySongActions {
        std::function<void()> open_project;
        std::function<void()> open_demo;
    };
    void set_empty_song_actions(EmptySongActions actions) { empty_actions_ = std::move(actions); }
    /// True when no track has a clip (the Timeline then shows how to start).
    [[nodiscard]] bool song_is_empty() const;
    /// D-022: shows which followed clips are still being stretched to the tempo.
    void set_stretch_service(const audio::TempoStretchService* service) noexcept { stretch_service_ = service; }
    /// Clip menu "Save as sample" (audio clips): the owner writes it to the sample library.
    void set_save_sample_handler(std::function<void(std::uint32_t, std::uint32_t)> handler) {
        save_sample_ = std::move(handler);
    }

private:
    std::function<std::filesystem::path()> render_dir_;
    const audio::TuneRenderService* tune_renderer_ = nullptr;
    std::function<void(std::uint32_t, std::uint32_t)> save_sample_;
    std::function<void(std::uint32_t, std::uint32_t)> open_pitch_editor_;
    std::function<void(std::uint32_t, std::uint32_t, std::uint32_t)> send_to_sampler_;
    std::function<void(std::uint32_t, std::uint32_t)> open_audio_editor_;
    std::function<void(const std::string&)> notify_;
    std::function<void(bool)> open_lyrics_;
    EmptySongActions empty_actions_;
    std::uint64_t selection_clicks_ = 0;
    std::uint32_t clicked_track_id_ = 0;
    void note_click(std::uint32_t track_id) noexcept {
        ++selection_clicks_;
        clicked_track_id_ = track_id;
    }
    void draw_empty_state(ImVec2 area_min, ImVec2 area_max);
    /// Whether a buffer's channels are identical, remembered per buffer (see `is_mono`).
    std::unordered_map<const core::AudioClipBuffer*, std::pair<std::weak_ptr<const core::AudioClipBuffer>, bool>>
        mono_cache_;
    [[nodiscard]] bool is_mono(const std::shared_ptr<const core::AudioClipBuffer>& buffer);
    enum class ClipDragMode : std::uint8_t {
        None = 0,
        Move,
        Resize,
        TrimStart, ///< M22: drag the left edge
        FadeIn,    ///< M22: drag the fade-in handle of an audio clip
        FadeOut,
    };

    [[nodiscard]] double snap_beat(double beat) const noexcept;
    void draw_track_context_menu();
    void draw_clip_context_menu();
    void draw_mono_menu(); ///< "Convert to mono" in the clip menu of an audio clip
    /// Renders the selected clips of each track into audio on a new track below and mutes them.
    void render_selected_clips_in_place();
    // M22 clip editing on the selection (Ctrl+C / X / V / D, Ctrl+B = split at the playhead)
    void copy_selected_clips(bool cut);
    void paste_clips_at(double beat, std::uint32_t target_track_id);
    void duplicate_selected_clips();
    /// Merges the selected clips of each track (Ctrl+J); returns how many groups were merged.
    int merge_selected_clips();
    void split_selected_clips_at(double beat);
    void select_refs(const std::vector<core::CommandBus::ClipRef>& refs);

    struct RulerGeometry {
        float tempo_y0;   ///< M25 tempo / signature strip (top of the ruler)
        float lane_x0;
        float end_x;
        float marker_y0;
        float loop_y0;
        float time_y0;
        float bottom;
        float scale;
    };
    /// Marker lane + loop strip interaction and drawing. Clears `left_clicked` / `right_clicked`
    /// when the event was consumed by the ruler.
    void handle_ruler(ImDrawList* dl, const RulerGeometry& g, bool hovered, bool& left_clicked,
                      bool& right_clicked, bool double_clicked);
    void draw_ruler_popups();
    // ---- 0.2 Teleprompter: the Lyrics lane under the time strip (timeline_lyrics.cpp) ----------
    struct LyricsGeometry {
        float header_x0;
        float lane_x0;
        float end_x;
        float y0;
        float y1;
        float scale;
    };
    void handle_lyrics_lane(ImDrawList* dl, const LyricsGeometry& g, bool hovered, bool& left_clicked,
                            bool& right_clicked, bool double_clicked);
    void draw_lyrics_popups();
    enum class LyricDrag : std::uint8_t { None, Move, Start, End };
    LyricDrag lyric_drag_ = LyricDrag::None;
    std::uint32_t lyric_drag_id_ = 0;
    double lyric_anchor_beat_ = 0.0;
    double lyric_orig_start_ = 0.0;
    double lyric_orig_len_ = 0.0;
    bool lyric_moved_ = false;
    std::uint32_t lyric_ctx_id_ = 0;  ///< line under the right click (0 = empty lane)
    double lyric_ctx_beat_ = 0.0;
    std::uint32_t lyric_edit_id_ = 0; ///< line being retyped (0 = a new line at lyric_ctx_beat_)
    bool lyric_edit_open_ = false;
    bool lyric_edit_focus_ = false;
    std::array<char, 512> lyric_edit_buf_{};
    void draw_automation_popup();
    void draw_automation_menu(); ///< right click in the automation rows: delete one or all lanes
    /// Deletes every lane of a track (0 = every track) and says how many.
    void delete_all_automation(std::uint32_t track_id);
    [[nodiscard]] std::string automation_lane_label(const core::TrackModel& trk,
                                                    const core::AutomationLane& lane) const;
    std::uint32_t auto_menu_track_ = 0;
    [[nodiscard]] float beat_to_x(double beat, float lane_x0) const noexcept {
        return lane_x0 + (static_cast<float>(beat) - scroll_beats_) * pixels_per_beat_;
    }
    [[nodiscard]] double x_to_beat(float x, float lane_x0) const noexcept {
        return std::max(0.0, static_cast<double>(scroll_beats_) +
                                 static_cast<double>(x - lane_x0) /
                                     static_cast<double>(pixels_per_beat_));
    }

    enum class RulerDrag : std::uint8_t { None, LoopCreate, LoopStart, LoopEnd, LoopMove, Marker, Tempo };
    // M25 tempo strip drag / context state
    double tempo_drag_beat_ = 0.0;
    double tempo_drag_lo_ = 60.0;
    double tempo_drag_hi_ = 180.0;
    double ctx_tempo_beat_ = 0.0;
    float tempo_edit_bpm_ = 120.0F;
    RulerDrag ruler_drag_ = RulerDrag::None;
    double ruler_anchor_beat_ = 0.0;
    double ruler_orig_start_ = 0.0;
    double ruler_orig_end_ = 0.0;
    std::uint32_t ruler_marker_id_ = 0;
    bool ruler_moved_ = false;
    std::uint32_t ctx_marker_id_ = 0;
    double ctx_ruler_beat_ = 0.0;
    std::array<char, 64> marker_name_buf_{};

    audio::AudioEngine& engine_;
    core::CommandBus& bus_;
    PianoRollView& piano_roll_;

    std::uint32_t selected_track_id_ = 1;
    std::uint32_t selected_clip_id_ = 0;

    float pixels_per_beat_ = 36.0F;
    float scroll_beats_ = 0.0F;
    double snap_step_beats_ = 1.0;
    double last_snap_beats_ = 1.0; ///< the step the snap toggle comes back to

    ClipDragMode drag_mode_ = ClipDragMode::None;
    std::uint32_t drag_track_id_ = 0;
    std::uint32_t drag_clip_id_ = 0;
    double drag_anchor_beat_ = 0.0;
    double drag_orig_start_ = 0.0;
    double drag_orig_len_ = 4.0;

    // Automation Lane UI & drag state (M6)
    std::unordered_map<std::uint32_t, bool> auto_expanded_;
    std::uint32_t ctx_auto_track_ = 0;
    std::uint32_t ctx_auto_lane_ = 0; ///< 0 when the menu was opened on the header strip
    // Vertical scrolling of the track rows (wheel over the headers, or the bar on the right)
    float scroll_y_ = 0.0F;
    bool dragging_scrollbar_ = false;
    float scrollbar_grab_ = 0.0F;
    bool dragging_auto_point_ = false;
    std::uint32_t drag_auto_track_ = 0;
    std::uint32_t drag_auto_lane_ = 0;
    std::uint32_t drag_auto_point_ = 0;
    float drag_auto_y0_ = 0.0F;
    float drag_auto_y1_ = 0.0F;

    std::optional<double> reveal_beat_;
    // Playhead scrubbing (ruler / empty lane / playhead line drag)
    bool scrubbing_playhead_ = false;
    double last_scrub_beat_ = -1.0;

    // Clip clipboard and right-click menu (M22)
    std::vector<core::CommandBus::PasteItem> clip_clipboard_;
    std::uint32_t ctx_clip_track_ = 0;
    std::uint32_t ctx_clip_id_ = 0;
    double ctx_clip_beat_ = 0.0;        ///< timeline beat under the cursor when the menu opened
    double drag_orig_fade_in_ = 0.0;
    double drag_orig_fade_out_ = 0.0;
    float drag_orig_gain_db_ = 0.0F;

    // Track header right-click context menu
    std::uint32_t ctx_track_id_ = 0;
    std::array<char, 64> rename_buf_{};

    // Clip multi-selection (Ctrl/Shift+Click, Ctrl/Shift+drag box, Ctrl+A)
    [[nodiscard]] bool is_clip_selected(std::uint32_t track_id, std::uint32_t clip_id) const noexcept;
    void select_clip_only(std::uint32_t track_id, std::uint32_t clip_id);
    void add_clip_to_selection(std::uint32_t track_id, std::uint32_t clip_id);
    void toggle_clip_selection(std::uint32_t track_id, std::uint32_t clip_id);
    void clear_clip_selection() noexcept;
    void prune_clip_selection();
    void handle_shortcuts();

    std::vector<core::CommandBus::ClipRef> selected_clips_;
    std::vector<core::CommandBus::ClipRef> drag_group_orig_; ///< start_beat = original start

    // Audio clips and the project tempo (D-022, timeline_tempo.cpp)
    void draw_tempo_menu(); ///< "Tempo" in the clip menu of an audio clip
    /// The tempo label of a followed clip (and "stretching" while its audio is being made) in the
    /// clip's lower left corner, between `x0` and `x1`.
    void draw_tempo_badge(ImDrawList& draw, std::uint32_t track_id, const core::ClipModel& clip, float x0, float x1,
                          float bottom) const;
    const audio::TempoStretchService* stretch_service_ = nullptr;
    float source_bpm_field_ = 120.0F; ///< "Source BPM" of the tempo menu
    bool marquee_active_ = false;
    bool marquee_additive_ = false;
    double marquee_beat0_ = 0.0;
    float marquee_y0_ = 0.0F;
};

} // namespace baccan::ui
