#pragma once

#include "audio/channel_strip.hpp"
#include "audio/engine_command.hpp"
#include "audio/graveyard.hpp"
#include "audio/rt_thread_pool.hpp"
#include "audio/transport.hpp"
#include "core/project_model.hpp"

#include <atomic>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>
#include <utility>
#include <vector>

namespace baccan::audio {

/// Resolved Send edge inside an immutable `GraphPlan`.
struct ResolvedSend {
    ChannelStrip* source = nullptr;
    ChannelStrip* target_aux = nullptr;
    std::size_t send_index = 0;
};

/// Pre-sorted timeline MIDI note event inside an immutable `GraphPlan` (SPEC CL-1).
struct ScheduledMidiEvent {
    double beat = 0.0;
    NoteEventType type = NoteEventType::NoteOff;
    std::uint8_t key = 60;
    float velocity = 0.8F;
};

/// Preloaded RAM audio clip reference inside an immutable `GraphPlan` (SPEC CL-2).
struct ScheduledAudioClip {
    double start_beat = 0.0;
    double length_beats = 0.0;
    std::shared_ptr<const core::AudioClipBuffer> buffer;
    double source_offset_beats = 0.0; ///< offset inside `buffer`, in beats (see clip_read_params)
    double read_rate = 1.0;           ///< varispeed factor (1 when pre-stretched)
};

/// Per-track timeline playback schedule compiled on the main thread.
struct TrackSchedule {
    std::uint32_t track_id = 0;
    ChannelStrip* strip = nullptr;
    std::vector<ScheduledMidiEvent> midi_events;
    std::vector<ScheduledAudioClip> audio_clips;
};

/// Pre-sorted automation breakpoint inside an immutable `GraphPlan` (M6).
struct ScheduledAutomationPoint {
    double beat = 0.0;
    float value = 0.5F;
};

/// Pre-compiled automation lane evaluated lock-free on the RT thread (M6).
struct ScheduledAutomationLane {
    ChannelStrip* strip = nullptr;
    core::AutomationTargetKind target_kind = core::AutomationTargetKind::StripGain;
    int slot_index = -1;
    std::uint32_t param_id = 0;
    std::vector<ScheduledAutomationPoint> points;
};

/// Immutable execution plan compiled on the main thread and swapped atomically into the RT thread
/// (SPEC RT-5, RT-7, §6.3 GR-1..GR-3).
/// M17: live input monitoring of an Audio track (input → track FX / fader / sends).
struct MonitorRoute {
    ChannelStrip* strip = nullptr;
    std::uint8_t first_input = 0;
    bool stereo = true;
};

struct GraphPlan {
    std::vector<ChannelStrip*> sources;
    std::vector<ChannelStrip*> auxes;
    std::vector<ChannelStrip*> all_strips;
    ChannelStrip* master = nullptr;
    std::vector<ResolvedSend> sends;
    std::vector<TrackSchedule> schedules;
    std::vector<ScheduledAutomationLane> automation_lanes;

    /// Objects removed in this topology revision; pushed to the Graveyard by the RT thread as soon
    /// as this plan replaces the previous plan.
    std::vector<GarbageItem> retire_on_activate;

    ~GraphPlan() {
        for (GarbageItem& item : retire_on_activate) {
            if (item.ptr != nullptr && item.destroy != nullptr) {
                item.destroy(item.ptr);
                item.ptr = nullptr;
            }
        }
    }
    std::vector<MonitorRoute> monitors; ///< M17 input monitoring
};

/// 3-stage DSP routing graph: Stage 1 (Sources) → Stage 2 (Aux) → Stage 3 (Master)
/// (SPEC §4.2 RO-1..RO-4, §6.3 GR-1..GR-3).
class AudioGraph {
public:
    AudioGraph();
    AudioGraph(const AudioGraph&) = delete;
    AudioGraph& operator=(const AudioGraph&) = delete;
    AudioGraph(AudioGraph&&) = delete;
    AudioGraph& operator=(AudioGraph&&) = delete;
    ~AudioGraph();

    /// Non-RT: sets sample rate and maximum block size, preparing all strips and republishing plan.
    void prepare(double sample_rate, std::uint32_t max_frames);

    /// Non-RT: synchronizes tracks, devices, parameters, sends and timeline clips from `project`
    /// while preserving live `ChannelStrip` and `AudioDevice` instances when IDs match.
    void sync_from_project(const core::ProjectModel& project);

    /// Non-RT (M15): when enabled, VST3 plugins (incl. yabridge-bridged Windows plugins, whose
    /// Wine start takes ~1 s) are instantiated on a loader thread instead of blocking
    /// `sync_from_project()`. The slot stays empty ("loading") until `poll_async_loads()`
    /// installs the device. CLAP plugins are always created synchronously (the CLAP spec
    /// requires the main thread). Disabled by default (offline render, tests, headless).
    void set_async_plugin_loading(bool enabled) noexcept { async_loading_ = enabled; }

    /// Main thread: installs plugins finished by loader threads; returns true if any changed.
    bool poll_async_loads();

    /// Main thread: true while the plugin for (`track_id`, `slot_index`) is being created
    /// (`slot_index` -1 = instrument, 0..3 = inserts; track 0 = Master).
    [[nodiscard]] bool is_slot_loading(std::uint32_t track_id, int slot_index) const;
    [[nodiscard]] std::size_t loading_count() const noexcept { return loading_.size(); }

    /// Non-RT: captures live plugin state streams (CLAP/VST3) into `project` as Base64 blobs
    /// before saving a `.baccan.json` file (SPEC §12 PS-4, Issue #48).
    void capture_plugin_states(core::ProjectModel& project) const;

    /// Non-RT: creates a new Source (`Instrument` or `Audio`) or `Aux` track and publishes a new
    /// immutable execution plan. Returns the new strip's `track_id` (or 0 on invalid kind).
    std::uint32_t add_track(TrackKind kind, std::string_view name,
                            std::uint32_t color_rgba = 0xD49B3DFF);

    /// Non-RT: removes a Source or Aux track (Master cannot be removed). The strip is retired to
    /// the Graveyard once the new plan becomes active on the RT thread.
    bool remove_track(std::uint32_t track_id);

    /// Non-RT: finds a strip by `track_id` (0 returns Master).
    [[nodiscard]] ChannelStrip* find_strip(std::uint32_t track_id) const noexcept;
    [[nodiscard]] ChannelStrip* master_strip() const noexcept { return master_.get(); }

    /// Non-RT: read-only access to the current strips for 1:1 UI rendering (Timeline & Mixer).
    [[nodiscard]] const std::vector<std::unique_ptr<ChannelStrip>>& strips() const noexcept {
        return strips_;
    }

    /// Non-RT: configures a Send from `source_track_id` to `target_aux_id` (`0` = disconnect).
    /// Enforces RO-2 and RO-3 (rejects sends from Aux/Master or to non-Aux tracks, and rejects
    /// cycles). Publishes an updated execution plan on success.
    bool configure_send(std::uint32_t source_track_id, std::size_t send_index,
                        std::uint32_t target_aux_id, float gain_db = -6.0F, bool pre_fader = false,
                        bool enabled = true);

    /// Non-RT: installs an instrument on `track_id` and retires any replaced device via plan swap.
    bool set_track_instrument(std::uint32_t track_id, std::unique_ptr<AudioDevice> device);

    /// Non-RT: installs an FX insert on `track_id` at `slot_index` (0..kMaxInserts-1).
    bool set_track_insert(std::uint32_t track_id, std::size_t slot_index,
                          std::unique_ptr<AudioDevice> device);

    /// Non-RT: recompiles and atomically publishes a new `GraphPlan`.
    void publish_plan();

    /// Utility: checks whether a directed routing graph contains any cycle (SPEC RO-3).
    [[nodiscard]] static bool
    has_routing_cycle(const std::vector<std::pair<std::uint32_t, std::uint32_t>>& edges);

    // ---- Real-Time Audio Thread API -----------------------------------------------------------

    /// RT thread: swaps in any pending `GraphPlan` (retiring the old plan to `graveyard`).
    void swap_pending_plan_rt(Graveyard& graveyard) noexcept;

    /// RT thread: applies a parameter/control/note `EngineCommand` to the active `GraphPlan`.
    void apply_command_rt(const EngineCommand& cmd) noexcept;

    /// RT thread: schedules timeline MIDI notes and RAM audio clips for the current block when
    /// `transport.is_playing()` is true.
    void schedule_timeline_rt(const Transport& transport, std::uint32_t nframes) noexcept;
    /// RT (M17): adds monitored engine inputs into their tracks before Stage 1 processing.
    void mix_monitor_inputs_rt(const float* const* inputs, std::uint32_t num_inputs,
                               std::uint32_t nframes) noexcept;

    /// RT thread: executes Stage 1 (Sources) → Stage 2 (Aux) → Stage 3 (Master) into `out_l/r`.
    void process_rt(float* out_l, float* out_r, std::uint32_t nframes, double sample_rate,
                    double bpm, Graveyard& graveyard) noexcept;

    [[nodiscard]] const GraphPlan* active_plan_rt() const noexcept { return active_plan_; }

    /// Non-RT: enables or disables lock-free multi-core Stage 1 execution (M10).
    void set_multicore_enabled(bool enabled, std::size_t worker_count = 2U);
    [[nodiscard]] bool is_multicore_enabled() const noexcept { return rt_pool_.is_running(); }

private:
    [[nodiscard]] ChannelStrip* find_strip_rt(std::uint32_t track_id) const noexcept;
    GraphPlan* compile_plan();
    void schedule_segment_rt(double beat_start, double beat_end, double sample_rate, double bpm,
                             std::uint32_t frame_offset, std::uint32_t seg_frames) noexcept;
    void emit_all_notes_off_rt(std::uint32_t sample_offset) noexcept;

    double sample_rate_ = 48000.0;
    std::uint32_t max_frames_ = ChannelStrip::kDefaultMaxFrames;
    std::uint32_t next_track_id_ = 1;

    std::unique_ptr<ChannelStrip> master_;
    std::vector<std::unique_ptr<ChannelStrip>> strips_;
    std::vector<TrackSchedule> staged_schedules_;
    std::vector<MonitorRoute> staged_monitors_;
    std::vector<ScheduledAutomationLane> staged_automation_lanes_;
    // ---- Async plugin loading (M15) ---------------------------------------------------------
    struct LoadResult {
        std::uint64_t ticket = 0;
        std::uint32_t track_id = 0;
        int slot = -1;
        core::DeviceInstanceModel model;
        std::unique_ptr<AudioDevice> device;
        std::thread::id worker;
    };
    /// Creates / keeps / replaces the device in one slot according to `model`.
    void sync_slot(ChannelStrip& strip, int slot, const core::DeviceInstanceModel& model,
                   bool is_aux);
    void clear_slot(ChannelStrip& strip, int slot);
    void retire_device(std::unique_ptr<AudioDevice> dev);
    [[nodiscard]] static bool should_load_async(std::string_view plugin_id);

    bool async_loading_ = false;
    std::uint64_t next_ticket_ = 1;
    /// (track_id, slot) → (expected plugin id, ticket) for jobs in flight.
    std::map<std::pair<std::uint32_t, int>, std::pair<std::string, std::uint64_t>> loading_;
    std::mutex load_mutex_;
    std::deque<LoadResult> load_done_;  ///< guarded by load_mutex_
    std::vector<std::thread> loader_threads_;

    std::vector<GarbageItem> pending_retire_;

    RtThreadPool rt_pool_;

    GraphPlan* active_plan_ = nullptr;
    std::atomic<GraphPlan*> pending_plan_{nullptr};
    bool was_playing_rt_ = false;
    std::uint64_t expected_sample_pos_rt_ = 0;
};

} // namespace baccan::audio
