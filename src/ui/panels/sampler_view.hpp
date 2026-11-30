#pragma once

#include "audio/audio_engine.hpp"
#include "audio/sampler_service.hpp"
#include "core/audio_edit.hpp"
#include "core/command_bus.hpp"
#include "core/sampler_zones.hpp"
#include "ui/panel.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace baccan::ui {

/// The window of Baccan Sampler (docs/SAMPLER.md): one sampler track at a time, with three views of
/// the same zones. Classic edits one sample's start, end and loop on its waveform; Slice cuts it onto
/// the keys; Zones maps many samples over keys and velocities. Samples come from a file, a drop from
/// the Browser, a recording or a resample; destructive edits open the Audio Editor. Every change goes
/// through the CommandBus.
class SamplerView final : public Panel {
public:
    enum class Mode : std::uint8_t { Classic, Slice, Zones };
    /// The four points of a zone on the waveform.
    enum class Marker : std::uint8_t { Start, End, LoopStart, LoopEnd };
    /// The sections below the waveform. `Zone` is a column of its own when the window is wide.
    enum class Tab : std::uint8_t { Zone, Envelopes, Filter, Modulation, Effects, About };

    SamplerView(audio::AudioEngine& engine, core::CommandBus& command_bus, audio::sampler::Recorder& recorder);

    [[nodiscard]] const char* id() const override { return "sampler"; }
    [[nodiscard]] const char* title() const override { return "Sampler"; }
    [[nodiscard]] ImVec2 default_detached_size() const override { return {1180.0F, 760.0F}; }
    [[nodiscard]] bool visible_by_default() const override { return false; }

    void draw_toolbar() override;
    void draw() override;
    /// Call once per UI frame, drawn or not: file dialog answers, the recording's time limit.
    void update();

    /// Where recordings and resamples are written.
    void set_directory(std::function<std::filesystem::path()> directory) { directory_ = std::move(directory); }
    /// *Edit audio...* on a zone.
    void set_audio_editor_opener(std::function<void(std::uint32_t track_id, std::uint32_t zone_id)> open) {
        open_audio_editor_ = std::move(open);
    }

    /// Shows the sampler of this track.
    void open_track(std::uint32_t track_id);
    [[nodiscard]] std::uint32_t track_id() const noexcept { return track_id_; }
    /// The track this window was showing and which now has the preset player instead, so the window is the
    /// wrong one; 0 when there is none. Reading it clears it.
    [[nodiscard]] std::uint32_t take_switched_track() noexcept { return std::exchange(switched_, 0U); }
    [[nodiscard]] Mode mode() const noexcept { return mode_; }
    void set_mode(Mode mode) noexcept {
        mode_ = mode;
        mode_chosen_ = true;
    }
    /// A mode or a section by name, as `sampler_open_editor` takes it; anything else is ignored.
    void show(std::string_view view) noexcept;
    /// Brings a section to the front (`Zone` has no effect when it is already a column).
    void show_tab(Tab tab) noexcept { wanted_tab_ = tab; }
    [[nodiscard]] std::uint32_t selected_zone() const noexcept { return zone_id_; }
    void select_zone(std::uint32_t zone_id) noexcept { zone_id_ = zone_id; }

    // ---- Actions (buttons call these) -----------------------------------------------------------
    /// Loads files: one into Classic / Slice, any number as zones in the Zones view.
    void load_files(const std::vector<std::filesystem::path>& files);
    /// Cuts the selected sample with the Slice view's settings.
    void slice_now();
    void start_recording();
    void stop_recording();
    [[nodiscard]] audio::sampler::SliceRequest& slice_settings() noexcept { return slice_; }

    // ---- The last frame, for UI tests -----------------------------------------------------------
    [[nodiscard]] ImVec4 wave_screen_rect() const noexcept { return wave_rect_; }
    /// Screen x of a sample frame in the waveform.
    [[nodiscard]] float x_of_frame(double frame) const noexcept;
    [[nodiscard]] std::optional<ImVec4> key_rect(int note) const noexcept;
    [[nodiscard]] ImVec4 map_screen_rect() const noexcept { return map_rect_; }
    [[nodiscard]] ImVec4 slice_button_rect() const noexcept { return slice_rect_; }
    /// The graph of an envelope (0 amplitude, 1 filter) and of the filter; empty when not drawn.
    [[nodiscard]] ImVec4 envelope_rect(std::size_t envelope) const noexcept { return envelope_rects_[envelope % 2]; }
    [[nodiscard]] ImVec4 filter_rect() const noexcept { return filter_rect_; }
    /// True when the last frame showed the zone settings beside the tabs.
    [[nodiscard]] bool wide_layout() const noexcept { return wide_; }
    [[nodiscard]] const std::string& message() const noexcept { return message_; }
    [[nodiscard]] bool message_is_error() const noexcept { return message_is_error_; }

private:
    struct DialogMailbox {
        std::mutex mutex;
        std::uint32_t track_id = 0;
        std::vector<std::filesystem::path> files;
        bool ready = false;
    };
    enum class MapDrag : std::uint8_t { None, Low, High, Bottom, Top, Move };

    void say(const audio::sampler::Result& result);
    void say(std::string message, bool error);
    [[nodiscard]] const core::TrackModel* track() const;
    /// Notices that the shown track got the other sample instrument.
    void watch_instrument();
    [[nodiscard]] audio::AudioDevice* device() const;
    [[nodiscard]] std::filesystem::path directory() const;
    void open_file_dialog();
    void new_sampler_track();
    /// Changes the selected zone; a non-zero `gesture` merges the steps of one drag.
    void edit_zone(const core::SampleSlotModel& zone, std::uint64_t gesture = 0);
    void accept_drop();

    void draw_header(const core::TrackModel& track);
    void draw_record_controls(const core::TrackModel& track);
    void draw_waveform(const core::TrackModel& track, const core::SampleSlotModel& zone, ImVec2 size);
    void draw_empty(const core::TrackModel& track, ImVec2 size);
    void draw_zone_controls(const core::TrackModel& track, const core::SampleSlotModel& zone);
    void draw_slice_controls(const core::TrackModel& track);
    void draw_zone_map(const core::TrackModel& track, ImVec2 size);
    void draw_sample_line(const core::SampleSlotModel& zone);
    void draw_zone_section(const core::TrackModel& track, float height);
    void draw_tabs(float height);
    void draw_envelopes_tab(const core::TrackModel& track);
    void draw_filter_tab(const core::TrackModel& track);
    void draw_modulation_tab(const core::TrackModel& track);
    void draw_effects_tab(const core::TrackModel& track);
    void draw_about_tab(const core::TrackModel& track);
    void draw_envelope(const core::TrackModel& track, std::size_t envelope, ImVec2 size);
    void draw_filter_graph(const core::TrackModel& track, ImVec2 size);
    void draw_lfo_shape(const core::TrackModel& track, std::uint32_t shape_param, ImVec2 size);
    void draw_preset_combo(const core::TrackModel& track);

    // ---- Device parameters (slot -1: the sampler itself, 0..3: an effect insert) ----------------
    [[nodiscard]] audio::AudioDevice* slot_device(int slot) const;
    [[nodiscard]] float param_value(const core::TrackModel& track, int slot, std::uint32_t id) const;
    void set_params(int slot, std::vector<std::pair<std::uint32_t, float>> params, const char* label, bool gesture);
    /// A knob bound to a parameter, with its value in words below.
    void param_knob(const core::TrackModel& track, std::uint32_t id, const char* label, int slot = -1);
    /// A list of the `count` choices of a parameter.
    void param_choice(const core::TrackModel& track, std::uint32_t id, int count, float width);
    void draw_keyboard(const core::TrackModel& track, ImVec2 size);
    void drag_marker(const core::TrackModel& track, const core::SampleSlotModel& zone);
    void move_slice_boundary(const core::TrackModel& track, std::uint32_t zone_id, std::uint64_t frame);
    void audition(std::uint32_t track_id, int note, float velocity);
    void release_audition();

    audio::AudioEngine& engine_;
    core::CommandBus& bus_;
    audio::sampler::Recorder& recorder_;
    std::function<std::filesystem::path()> directory_;
    std::function<void(std::uint32_t, std::uint32_t)> open_audio_editor_;
    std::shared_ptr<DialogMailbox> mailbox_ = std::make_shared<DialogMailbox>();

    std::uint32_t track_id_ = 0;
    std::uint32_t showing_ = 0;  ///< the track whose instrument was on screen
    std::uint32_t switched_ = 0; ///< see `take_switched_track`
    std::uint32_t zone_id_ = 0;
    std::uint64_t generation_ = 0;
    Mode mode_ = Mode::Classic;
    bool mode_chosen_ = false; ///< false: follow the layout of the zones

    // Waveform view
    std::unique_ptr<core::WaveformPeaks> peaks_;
    double view_first_ = 0.0;
    double view_spp_ = 0.0; ///< frames per pixel; 0: fit the whole sample
    ImVec4 wave_rect_{0.0F, 0.0F, 0.0F, 0.0F};
    std::optional<Marker> drag_;
    std::optional<std::uint32_t> drag_slice_; ///< the slice whose start is being dragged
    core::SampleSlotModel drag_origin_;
    std::vector<core::SampleSlotModel> drag_zones_;
    std::vector<core::SampleSlotModel> drag_seen_; ///< the zones as the drag last left them
    std::uint64_t gesture_ = 0;
    std::uint64_t next_gesture_ = 0;
    bool snap_zero_ = true;
    double context_frame_ = 0.0;

    // Zone map
    MapDrag map_drag_ = MapDrag::None;
    core::SampleSlotModel map_origin_;
    ImVec2 map_grab_{0.0F, 0.0F};
    ImVec4 map_rect_{0.0F, 0.0F, 0.0F, 0.0F};

    // Slicing and recording
    audio::sampler::SliceRequest slice_;
    ImVec4 slice_rect_{0.0F, 0.0F, 0.0F, 0.0F};
    int record_source_ = 0;
    bool trim_take_ = true;
    bool root_take_ = true;
    std::uint32_t record_target_ = 0;

    // Sections
    Tab tab_ = Tab::Zone;
    std::optional<Tab> wanted_tab_;
    bool wide_ = false;
    std::array<ImVec4, 2> envelope_rects_{};
    ImVec4 filter_rect_{0.0F, 0.0F, 0.0F, 0.0F};
    int envelope_node_ = -1; ///< envelope * 3 + node being dragged
    bool filter_drag_ = false;
    bool filter_switch_on_ = false;
    std::string credit_key_; ///< the sample whose credit fields are being edited
    std::array<char, 256> credit_author_{};
    std::array<char, 600> credit_source_{};
    std::array<char, 256> credit_licence_{};

    // Keyboard
    std::array<ImVec4, 128> keys_{};
    int first_octave_key_ = 36;
    int auditioning_ = -1;
    std::uint32_t auditioning_track_ = 0;

    std::string message_;
    bool message_is_error_ = false;
};

} // namespace baccan::ui
