#pragma once

#include "audio/channel_strip.hpp"
#include "audio/delay_line.hpp"
#include "audio/engine_command.hpp"
#include "audio/graveyard.hpp"
#include "audio/rt_thread_pool.hpp"
#include "audio/tempo_stretch.hpp"
#include "audio/transport.hpp"
#include "audio/tune_slot.hpp"
#include "core/clip_tempo.hpp"
#include "core/project_model.hpp"

#include <atomic>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace baccan::audio {

class TuneRenderService;

/// Resolved Send edge inside an immutable `GraphPlan`.
struct ResolvedSend {
    ChannelStrip* source = nullptr;
    ChannelStrip* target_aux = nullptr;
    std::size_t send_index = 0;
    std::size_t routed_index = 0; ///< index of `source` in `GraphPlan::routed` (mute / solo lookup)
    DelayLine* delay = nullptr;   ///< M24 PDC: aligns this send with the Aux's slowest input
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
    float gain = 1.0F;                ///< linear clip gain (M22)
    double fade_in_beats = 0.0;       ///< linear fades in timeline beats (M22)
    double fade_out_beats = 0.0;
    /// Baccan Tune: the live render of the clip's pitch edit over `buffer` (null: the buffer as is).
    std::shared_ptr<TuneSlot> tune;
    /// Set for a clip that follows the tempo (D-022): which second of `buffer` (the source) plays
    /// when; `source_offset_beats` and `read_rate` are then unused.
    std::shared_ptr<const core::ClipTimeline> follow;
    /// A followed clip that keeps its pitch: its time-stretched rendering (it reads `buffer` at the
    /// changing speed while there is none).
    std::shared_ptr<StretchSlot> stretch;
};

/// Per-track timeline playback schedule compiled on the main thread.
struct TrackSchedule {
    std::uint32_t track_id = 0;
    ChannelStrip* strip = nullptr;
    std::vector<ScheduledMidiEvent> midi_events;
    std::vector<ScheduledAudioClip> audio_clips;
    /// M25: controllers this track's lanes drive, with the value to restore when playback stops or
    /// jumps (pitch bend centre, mod wheel 0, sustain off, ...). Only `type`, `key`, `velocity` are used.
    std::vector<ScheduledMidiEvent> controller_resets;
};

/// Pre-sorted automation breakpoint inside an immutable `GraphPlan` (M6).
struct ScheduledAutomationPoint {
    double beat = 0.0;
    float value = 0.5F;
};

/// Pre-compiled automation lane evaluated lock-free on the RT thread (M6).
struct ScheduledAutomationLane {
    std::uint32_t lane_id = 0; ///< M25: lets recording suspend the lane (`set_lane_override_rt`)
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

/// M24: a Source or Group strip together with where its output goes (D-016).
struct RoutedStrip {
    ChannelStrip* strip = nullptr;
    int parent = -1; ///< index into `GraphPlan::routed` of the Group it feeds; -1 = Master
    DelayLine* out_delay = nullptr; ///< M24 PDC: aligns this output with its destination's slowest input
};

struct GraphPlan {
    /// Source strips ordered by sidechain dependency: a strip keyed from another Source comes after
    /// it. `source_wave_ends` marks the end index of each wave (strips of one wave are
    /// independent and run in parallel; waves run one after another).
    std::vector<ChannelStrip*> sources;
    std::vector<std::size_t> source_wave_ends;
    std::vector<ChannelStrip*> groups; ///< topological order: a Group follows every strip feeding it
    std::vector<ChannelStrip*> auxes;
    std::vector<DelayLine*> aux_out_delay; ///< M24 PDC, parallel to `auxes` (Aux -> Master)
    std::uint32_t total_latency_samples = 0; ///< M24: latency of the whole mix at the Master output
    /// Sources followed by `groups`, with output routing. RT scratch below is sized to match.
    std::vector<RoutedStrip> routed;
    std::vector<std::uint8_t> audible_scratch; ///< RT: per `routed` entry, mute / solo result
    std::vector<std::uint8_t> solo_below_scratch;
    std::vector<ChannelStrip*> all_strips;
    ChannelStrip* master = nullptr;
    std::vector<ResolvedSend> sends;       ///< sends of Source strips
    std::vector<ResolvedSend> group_sends; ///< sends of Group strips, in `groups` order
    std::vector<TrackSchedule> schedules;
    /// Baccan Tune: the slots of `schedules`, taken from once per block (owned by the schedules).
    std::vector<TuneSlot*> tune_slots;
    std::vector<StretchSlot*> stretch_slots; ///< likewise, of the followed clips (D-022)
    std::vector<ScheduledAutomationLane> automation_lanes;
    /// M25: tempo / signature map the audio thread converts with (D-017); immutable once compiled.
    core::TempoMap tempo{120.0};

    /// Objects removed in this topology revision; pushed to the Graveyard by the RT thread once
    /// this plan replaces the previous plan. A full queue is retried next block.
    std::vector<GarbageItem> retire_on_activate;
    std::size_t retire_cursor = 0; ///< RT only (once active)

    /// A clip that was just muted: if it is under the playhead when this plan starts playing, the
    /// held notes of its track are released (their note-offs went with the clip).
    struct MutedSpan {
        std::uint32_t track_id = 0;
        double start_beat = 0.0;
        double end_beat = 0.0;
    };
    std::vector<MutedSpan> releases;
    bool released = false; ///< audio thread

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

    /// Graph owner thread: close any native editor while the device is still alive.
    void set_before_device_retired(std::function<void(AudioDevice&)> callback) {
        before_device_retired_ = std::move(callback);
    }

    /// Non-RT (Baccan Tune): who renders pitch-edited clips while playing. Without one (offline
    /// renders, tests) `sync_from_project` renders them itself before it returns.
    void set_tune_renderer(TuneRenderService* renderer) noexcept { tune_ = renderer; }
    /// Non-RT (D-022): who stretches the clips that follow the tempo while playing. Without one
    /// (offline renders, tests) `sync_from_project` stretches them itself before it returns.
    void set_stretch_service(TempoStretchService* service) noexcept { stretch_ = service; }
    [[nodiscard]] TempoStretchService* stretch_service() const noexcept { return stretch_; }
    /// Non-RT: where the transport is (timeline seconds) while it plays, so a preview starts there.
    void set_playhead_hint(std::optional<double> seconds) noexcept { playhead_hint_ = seconds; }

    /// Non-RT (M15): when enabled, VST3 plugins (incl. yabridge-bridged Windows plugins, whose
    /// Wine start takes ~1 s) are instantiated on a loader thread instead of blocking
    /// `sync_from_project()`. The slot stays empty ("loading") until `poll_async_loads()`
    /// installs the device. CLAP plugins are always created synchronously (the CLAP spec
    /// requires the main thread). Disabled by default (offline render, tests, headless).
    void set_async_plugin_loading(bool enabled) noexcept { async_loading_ = enabled; }

    /// Main thread: installs plugins finished by loader threads; returns true if any changed.
    bool poll_async_loads();

    /// Main thread (M24 PDC): lets plugins that announced a latency change re-read it and
    /// recompiles the plan (new delay compensation) if any strip's latency differs from the one the
    /// current plan was compiled with. Returns true if the plan was republished.
    bool poll_latency_changes();
    /// Main thread: latency (samples) of the signal at `track_id`'s output (after its own devices
    /// and everything feeding it); 0 = Master. Used to align stems with the timeline.
    [[nodiscard]] std::uint32_t output_latency_of(std::uint32_t track_id) const {
        const auto it = out_latency_by_id_.find(track_id);
        return it != out_latency_by_id_.end() ? it->second : 0U;
    }
    /// Latency (samples) the whole mix has at the Master output with the current compensation.
    [[nodiscard]] std::uint32_t total_latency_samples() const noexcept {
        return total_latency_.load(std::memory_order_acquire);
    }

    /// Main thread: true while the plugin for (`track_id`, `slot_index`) is being created
    /// (`slot_index` -1 = instrument, 0..3 = inserts; track 0 = Master).
    [[nodiscard]] bool is_slot_loading(std::uint32_t track_id, int slot_index) const;
    [[nodiscard]] std::size_t loading_count() const noexcept { return loading_.size(); }

    /// Non-RT: live state streams (base64) of the devices on `track_id`: slot -1 = instrument,
    /// 0..3 = inserts. Used to duplicate a track with the plugins' current settings.
    [[nodiscard]] std::vector<std::pair<int, std::string>> capture_track_plugin_states(std::uint32_t track_id) const;

    /// Non-RT: captures live plugin state streams (CLAP/VST3) into `project` as Base64 blobs
    /// before saving a `.baccan` file (SPEC §12 PS-4, Issue #48).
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

    /// Non-RT: configures a Send from `source_track_id` (a Source or Group track) to
    /// `target_aux_id` (`0` = disconnect). Enforces RO-2 and RO-3 (rejects sends from Aux/Master or
    /// to non-Aux tracks, and rejects cycles). Publishes an updated execution plan on success.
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

    /// RT: takes the newest render of every pitch-edited clip (Baccan Tune) and of every clip
    /// stretched to the tempo, once per block; `clock` counts output frames.
    void begin_tune_block_rt(std::uint64_t clock, std::uint32_t fade_frames, Graveyard& graveyard) noexcept;

    /// RT thread: applies a parameter/control/note `EngineCommand` to the active `GraphPlan`.
    void apply_command_rt(const EngineCommand& cmd) noexcept;

    /// RT thread: schedules timeline MIDI notes and RAM audio clips for the current block when
    /// `transport.is_playing()` is true.
    void schedule_timeline_rt(const Transport& transport, std::uint32_t nframes) noexcept;
    /// Audio thread, before scheduling a block: the only track whose timeline plays (0: all of them).
    void set_focus_track_rt(std::uint32_t track_id) noexcept {
        release_pending_rt_ = release_pending_rt_ || track_id != focus_track_rt_;
        focus_track_rt_ = track_id;
    }
    /// RT (M17): adds monitored engine inputs into their tracks before Stage 1 processing.
    void mix_monitor_inputs_rt(const float* const* inputs, std::uint32_t num_inputs,
                               std::uint32_t nframes) noexcept;

    /// RT thread: executes Stage 1 (Sources) → Stage 2 (Aux) → Stage 3 (Master) into `out_l/r`.
    void process_rt(float* out_l, float* out_r, std::uint32_t nframes, double sample_rate,
                    double bpm, Graveyard& graveyard) noexcept;
    // `bpm` is the tempo at the start of the block (handed to plugins as host tempo).

    [[nodiscard]] const GraphPlan* active_plan_rt() const noexcept { return active_plan_; }

    /// RT (M25): suspends (or resumes) the playback of automation lane `lane_id` so a recording pass
    /// can drive the parameter itself. Up to `kMaxOverrides` lanes at once.
    void set_lane_override_rt(std::uint32_t lane_id, bool suspended) noexcept;
    [[nodiscard]] bool lane_overridden_rt(std::uint32_t lane_id) const noexcept;
    static constexpr std::size_t kMaxOverrides = 32;
    /// RT: tempo map of the active plan (a constant 120 BPM map before the first plan).
    [[nodiscard]] const core::TempoMap& rt_tempo_map() const noexcept {
        return active_plan_ != nullptr ? active_plan_->tempo : default_tempo_;
    }

    /// Non-RT: enables or disables lock-free multi-core Stage 1 execution (M10).
    void set_multicore_enabled(bool enabled, std::size_t worker_count = 2U);
    [[nodiscard]] bool is_multicore_enabled() const noexcept { return rt_pool_.is_running(); }

private:
    [[nodiscard]] ChannelStrip* find_strip_rt(std::uint32_t track_id) const noexcept;
    GraphPlan* compile_plan();
    void schedule_segment_rt(const core::TempoMap& map, std::uint64_t start_sample,
                             double sample_rate, std::uint32_t frame_offset,
                             std::uint32_t seg_frames) noexcept;
    void emit_all_notes_off_rt(std::uint32_t sample_offset) noexcept;

    double sample_rate_ = 48000.0;
    std::uint32_t max_frames_ = ChannelStrip::kDefaultMaxFrames;
    std::uint32_t next_track_id_ = 1;

    /// M24 output routing (track id -> Group id, absent = Master), set by `sync_from_project`.
    std::map<std::uint32_t, std::uint32_t> outputs_;

    /// M24 PDC: persistent compensation delays, one per routing edge that needs one. Kept across
    /// plan recompiles (so a fader move does not flush them); replaced ones go to the graveyard.
    struct EdgeKey {
        std::uint32_t src = 0;
        std::uint32_t dst = 0; ///< 0 = Master
        std::uint8_t kind = 0; ///< 0 output, 1 send, 2 aux -> master
        std::uint8_t index = 0;
        auto operator<=>(const EdgeKey&) const = default;
    };
    std::map<EdgeKey, std::unique_ptr<DelayLine>> delay_lines_;
    std::atomic<std::uint32_t> total_latency_{0};
    std::map<std::uint32_t, std::uint32_t> out_latency_by_id_; ///< see `output_latency_of`
    std::map<std::uint32_t, std::uint32_t> compiled_latencies_; ///< strip id -> own latency in the live plan
    DelayLine* delay_for_edge(const EdgeKey& key, std::uint32_t samples, std::vector<EdgeKey>& used);

    std::unique_ptr<ChannelStrip> master_;
    std::vector<std::unique_ptr<ChannelStrip>> strips_;
    std::vector<TrackSchedule> staged_schedules_;
    std::set<std::pair<std::uint32_t, std::uint32_t>> muted_clips_; ///< (track, clip) at the last sync
    std::vector<GraphPlan::MutedSpan> staged_releases_;
    std::vector<MonitorRoute> staged_monitors_;
    std::vector<ScheduledAutomationLane> staged_automation_lanes_;
    core::TempoMap staged_tempo_{120.0};
    const core::TempoMap default_tempo_{120.0};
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
    /// Pushes `model` (state stream, parameters, sample slots) into a device.
    void apply_model_to_device(AudioDevice* dev, const core::DeviceInstanceModel& model,
                               bool newly_created);
    /// Parameter ids the model listed for a device at its last sync (see `apply_model_to_device`).
    std::map<const AudioDevice*, std::vector<std::uint32_t>> listed_params_;
    /// Third-party plugins: the value a parameter had before the project first set it (restored when
    /// the project stops setting it, e.g. on undo). Main thread.
    std::map<const AudioDevice*, std::map<std::uint32_t, float>> origin_params_;
    bool prepare_device_retirement(AudioDevice* dev);
    void retire_device(std::unique_ptr<AudioDevice> dev);
    void retire_strip(std::unique_ptr<ChannelStrip> strip);
    std::function<void(AudioDevice&)> before_device_retired_;
    [[nodiscard]] static bool should_load_async(std::string_view plugin_id);

    bool async_loading_ = false;
    std::uint64_t next_ticket_ = 1;
    /// (track_id, slot) → (expected plugin id, ticket) for jobs in flight.
    std::map<std::pair<std::uint32_t, int>, std::pair<std::string, std::uint64_t>> loading_;
    std::mutex load_mutex_;
    std::deque<LoadResult> load_done_;  ///< guarded by load_mutex_
    std::vector<std::thread> loader_threads_;

    std::vector<GarbageItem> pending_retire_;
    TuneRenderService* tune_ = nullptr;
    TempoStretchService* stretch_ = nullptr;
    std::optional<double> playhead_hint_;

    RtThreadPool rt_pool_;

    GraphPlan* active_plan_ = nullptr;
    GraphPlan* plan_waiting_for_retirement_ = nullptr; ///< RT owns it until the graveyard has room
    std::atomic<GraphPlan*> pending_plan_{nullptr};
    std::array<std::atomic<std::uint32_t>, kMaxOverrides> lane_overrides_{};
    bool was_playing_rt_ = false;
    std::uint32_t focus_track_rt_ = 0;
    bool release_pending_rt_ = false;
    std::uint64_t expected_sample_pos_rt_ = 0;
};

} // namespace baccan::audio
