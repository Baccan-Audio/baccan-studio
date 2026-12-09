#pragma once

#include "audio/audio_graph.hpp"
#include "audio/engine_command.hpp"
#include "audio/graveyard.hpp"
#include "audio/master_analysis.hpp"
#include "audio/rt_alloc_guard.hpp"
#include "audio/telemetry.hpp"
#include "audio/transport.hpp"
#include "core/project_model.hpp"
#include "core/spsc_queue.hpp"
#include "core/audio_codecs.hpp"
#include "core/wav_io.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace baccan::audio {

class AlsaBackend;

/// Primary PipeWire / JACK real-time audio engine (SPEC §4.1, ST-8).
///
/// Connects to PipeWire (via `pipewire-jack`) or `jackd` through `libjack`. When no JACK server is
/// available and `allow_fallback` is enabled, runs an internal real-time simulation thread so UI,
/// transport, meters and tests operate deterministically in headless environments.
class AudioEngine {
public:
    static constexpr std::size_t kCommandQueueCapacity = 1024;

    /// User preferences for the JACK / PipeWire backend (Settings → Audio / MIDI).
    enum class Backend : std::uint8_t { Auto, Jack, Alsa };

    struct BackendConfig {
        Backend backend = Backend::Auto; ///< Auto: JACK/PipeWire, then ALSA, then simulated
        std::string alsa_playback = "default";
        std::string alsa_capture;        ///< empty = no capture
        std::uint32_t alsa_periods = 2;
        std::uint32_t requested_buffer_size = 0; ///< 0 = server default
        std::uint32_t requested_sample_rate = 0; ///< 0 = server default
        std::vector<std::string> output_ports;   ///< empty = first physical playback ports
        std::vector<std::string> input_ports;    ///< empty = first physical capture ports
        bool auto_connect_inputs = true;
        bool midi_connect_all = true;
        std::vector<std::string> midi_inputs;    ///< used when !midi_connect_all
    };

    enum class PortKind : std::uint8_t { AudioPlayback, AudioCapture, MidiSource };

    struct PortInfo {
        std::string name;  ///< Full JACK port name ("client:port")
        std::string alias; ///< First alias if any (often the hardware name)
        bool physical = false;
        bool connected = false; ///< Connected to one of Baccan's ports
    };

    AudioEngine();
    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;
    AudioEngine(AudioEngine&&) = delete;
    AudioEngine& operator=(AudioEngine&&) = delete;
    ~AudioEngine();

    /// Starts the audio engine (attempts JACK connection first; falls back to simulated clock if
    /// `allow_fallback` is true). Also starts the Graveyard maintenance thread.
    bool start(bool allow_fallback = true);

    /// Stops audio processing, closes JACK client and drains the Graveyard.
    void stop() noexcept;

    /// Non-RT: stores backend preferences. Buffer size / sample rate requests apply on the next
    /// `start()`; port connections can be re-applied live with `apply_connections()`.
    void set_backend_config(BackendConfig config);
    [[nodiscard]] const BackendConfig& backend_config() const noexcept { return backend_config_; }

    /// Non-RT: lists JACK ports usable for connections (empty when JACK is not running).
    [[nodiscard]] std::vector<PortInfo> list_ports(PortKind kind) const;

    /// Non-RT: (re)connects master out / inputs (`audio`) and the MIDI input (`midi`)
    /// according to the config.
    void apply_connections(bool audio = true, bool midi = true);

    /// Non-RT: true once after JACK reported a port (un)registration (device hot-plug).
    [[nodiscard]] bool consume_ports_changed() noexcept {
        return ports_changed_.exchange(false, std::memory_order_acq_rel);
    }

    /// True once after the JACK server went away while running (UI should offer a restart).
    [[nodiscard]] bool consume_server_lost() noexcept {
        return server_lost_.exchange(false, std::memory_order_acq_rel);
    }

    /// True when no audio device is driven (simulated clock fallback).
    [[nodiscard]] bool is_simulated() const noexcept {
        return fallback_running_.load(std::memory_order_acquire);
    }
    /// True when the direct ALSA backend is running (M18).
    [[nodiscard]] bool is_alsa() const noexcept { return alsa_ != nullptr; }

    /// Backend description, e.g. "JACK 1.9.22" / "PipeWire (JACK API)" / "Simulated clock".
    [[nodiscard]] const std::string& backend_name() const noexcept { return backend_name_; }

    /// Populates the default M2 studio routing layout.
    void setup_default_m2_session();

    /// Non-RT: synchronizes Transport and AudioGraph (tracks, devices, params, sends and clips)
    /// from the authoritative `ProjectModel`.
    void sync_from_project(const core::ProjectModel& project);

    /// Non-RT (Baccan Tune, GUI): pitch-edited clips are rendered in the background by `renderer`
    /// and previewed while they change. Set before the first sync; without one, syncing renders them
    /// itself. The renderer must outlive the engine's use of it (set nullptr first).
    void set_tune_renderer(TuneRenderService* renderer) noexcept { graph_.set_tune_renderer(renderer); }
    /// Non-RT (D-022): the live stretcher of clips that follow the tempo. Set it before the first
    /// project load (without one, loading stretches on the calling thread).
    void set_stretch_service(TempoStretchService* service) noexcept { graph_.set_stretch_service(service); }

    /// Non-RT (M15): instantiate VST3 / yabridge plugins on loader threads (GUI only).
    void set_async_plugin_loading(bool enabled) noexcept { graph_.set_async_plugin_loading(enabled); }

    /// Main thread, once per UI frame: installs finished plugins and re-applies the current
    /// parameters from `project`. Returns true if the graph changed.
    bool poll_async_loads(const core::ProjectModel& project) {
        if (!graph_.poll_async_loads()) {
            return false;
        }
        graph_.sync_from_project(project);
        return true;
    }

    /// Non-RT: renders `project` offline at `sample_rate` and writes a 16-bit PCM stereo WAV file
    /// to `wav_path` (SPEC PS-6, D-008). When `duration_beats <= 0.0`, renders the full song span
    /// plus a 2-beat reverb/release tail.
    static bool render_offline_to_wav(const core::ProjectModel& project,
                                      const std::filesystem::path& wav_path,
                                      double duration_beats = 0.0,
                                      std::uint32_t sample_rate = 48000);

    /// M20/M21: options of the Export dialog (WAV bit depths, FLAC, Ogg Vorbis, Opus, MP3, AAC).
    struct ExportOptions {
        enum class Range { WholeProject, LoopRegion };
        Range range = Range::WholeProject;
        std::uint32_t sample_rate = 48000;
        core::AudioExportFormat format = core::AudioExportFormat::Wav16;
        int lossy_kbps = 0; ///< bit rate of lossy formats (0 = encoder default)
        double tail_beats = 2.0; ///< reverb/release tail added after the last clip (whole project)
    };
    /// Renders according to `options`. `Range::LoopRegion` needs an enabled loop region and
    /// renders exactly `[loop_start, loop_end)`; returns false if there is none.
    static bool render_to_wav(const core::ProjectModel& project,
                              const std::filesystem::path& wav_path, const ExportOptions& options);

    /// UI / MCP thread: enqueues a fixed-size command for the RT thread (SPEC RT-5).
    bool submit_command(const EngineCommand& cmd) noexcept { return command_queue_.try_push(cmd); }

    /// Number of mono engine inputs (`in_1`..`in_8`, M17).
    static constexpr std::size_t kMaxInputs = 8;

    /// Directly executes a single audio block of `nframes` into `out_l` and `out_r`.
    /// Optional `in_l`/`in_r` carry live hardware capture frames for inputs 1 and 2 (M8).
    /// Bound by SPEC §4.1 (zero heap allocations, zero locks, zero blocking syscalls).
    void process_block(float* out_l, float* out_r, std::uint32_t nframes,
                       const float* in_l = nullptr, const float* in_r = nullptr) noexcept;

    /// M17: same with up to kMaxInputs mono input buffers (nullptr entries allowed).
    void process_block_inputs(float* out_l, float* out_r, std::uint32_t nframes,
                              const float* const* inputs, std::uint32_t num_inputs) noexcept
        BACCAN_NONBLOCKING;

    /// RT: handles one raw MIDI message for the live MIDI target track (JACK / ALSA backends).
    void handle_midi_message_rt(const std::uint8_t* data, std::size_t size) noexcept;

    // ---- M25 MIDI learn ---------------------------------------------------------------------
    /// A hardware control change that is bound to a parameter (or being learned) is NOT sent to the
    /// instrument: it is queued here for the main thread (`MidiLearn::pump`).
    struct MidiCcEvent {
        std::uint8_t channel = 0;
        std::uint8_t cc = 0;
        std::uint8_t value = 0;
    };
    /// Main thread: which controllers are bound. Bit `ch` (0..15) of entry `cc` = bound on that
    /// channel, bit 16 = bound on any channel.
    void set_midi_cc_map(const std::array<std::uint32_t, 128>& bits) noexcept {
        for (std::size_t i = 0; i < bits.size(); ++i) {
            midi_cc_map_[i].store(bits[i], std::memory_order_relaxed);
        }
    }
    /// Main thread: while true every control change is consumed (the next one gets bound).
    void set_midi_learning(bool learning) noexcept { midi_learning_.store(learning, std::memory_order_release); }
    /// Main thread: next queued control change; false when none.
    [[nodiscard]] bool pop_midi_cc(MidiCcEvent& out) noexcept { return midi_cc_queue_.try_pop(out); }
    /// Translates one raw MIDI message (note on/off, controller, pitch bend) into an engine command
    /// for `target_track` (RT-safe, no allocation). False for messages that are ignored.
    static bool midi_message_to_command(const std::uint8_t* data, std::size_t size,
                                        std::uint32_t target_track, EngineCommand& out) noexcept;

    /// UI: recent peak (linear, decaying) of engine input `index` (0-based), for meters.
    [[nodiscard]] float input_peak(std::size_t index) const noexcept {
        return index < kMaxInputs ? input_peaks_[index].load(std::memory_order_relaxed) : 0.0F;
    }
    /// True while the engine plays the count-in clicks before starting the transport.
    [[nodiscard]] bool is_counting_in() const noexcept {
        return count_in_active_.load(std::memory_order_acquire);
    }

    [[nodiscard]] Transport& transport() noexcept { return transport_; }
    [[nodiscard]] const Transport& transport() const noexcept { return transport_; }

    [[nodiscard]] AudioGraph& graph() noexcept { return graph_; }
    [[nodiscard]] const AudioGraph& graph() const noexcept { return graph_; }

    [[nodiscard]] Graveyard& graveyard() noexcept { return graveyard_; }
    [[nodiscard]] const EngineTelemetry& telemetry() const noexcept { return telemetry_; }
    /// M24: loudness (LUFS, true peak, range) and spectrum of the Master output. Read
    /// `master_analysis().results()` after `pump_master_analysis()` (which does the analysis
    /// itself unless the analysis worker runs: see MasterAnalysis::start_worker).
    [[nodiscard]] MasterAnalysis& master_analysis() noexcept { return master_analysis_; }
    /// Main thread: follows the engine's sample rate and drains the analysis ring.
    void pump_master_analysis() {
        const double rate = transport_.sample_rate() > 1000.0 ? transport_.sample_rate() : 48000.0;
        if (master_analysis_.sample_rate() != rate) {
            master_analysis_.set_sample_rate(rate);
        }
        master_analysis_.pump();
    }

    void set_active_midi_track_id(std::uint32_t track_id) noexcept {
        active_midi_track_id_.store(track_id, std::memory_order_release);
    }
    [[nodiscard]] std::uint32_t active_midi_track_id() const noexcept {
        return active_midi_track_id_.load(std::memory_order_acquire);
    }

    /// UI thread: starts lock-free real-time preview playback of a preloaded WAV buffer (M7).
    void start_audition(std::shared_ptr<const core::AudioClipBuffer> buffer,
                        float gain = 0.85F) noexcept;

    /// UI thread (Baccan Tune): previews frames [first, end) of a clip's buffer at `speed`, through
    /// its live render `tune` when it has one, so edits made while it plays are heard.
    void start_clip_audition(std::shared_ptr<const core::AudioClipBuffer> buffer, std::shared_ptr<TuneSlot> tune,
                             std::size_t first, std::size_t end, double speed, float gain) noexcept;

    /// UI thread (Audio Editor): like `start_clip_audition`, but the range repeats while
    /// `set_audition_loop(true)`. Returns the preview's serial number (0: nothing to play).
    std::uint32_t start_range_audition(std::shared_ptr<const core::AudioClipBuffer> buffer,
                                       std::shared_ptr<TuneSlot> tune, std::size_t first, std::size_t end,
                                       double speed, float gain, bool loop) noexcept;
    /// Whether a range preview repeats; may be changed while it plays.
    void set_audition_loop(bool loop) noexcept { audition_loop_.store(loop, std::memory_order_relaxed); }
    /// True while the range preview `serial` is the one playing (no later preview replaced it).
    [[nodiscard]] bool is_range_auditioning(std::uint32_t serial) const noexcept {
        return serial != 0 && audition_serial_.load(std::memory_order_acquire) == serial && is_auditioning();
    }
    /// Buffer frame the range preview `serial` has reached; nullopt before it was first played.
    [[nodiscard]] std::optional<double> audition_position(std::uint32_t serial) const noexcept {
        const std::uint64_t packed = audition_position_.load(std::memory_order_acquire);
        if (serial == 0 || static_cast<std::uint32_t>(packed >> 40U) != (serial & 0xFFFFFFU)) {
            return std::nullopt;
        }
        return static_cast<double>(packed & 0xFFFFFFFFFFULL);
    }

    // ---- Playing one clip alone (docs/USER_GUIDE.md, Piano Roll). Main thread. --------------------
    struct ClipPlayback {
        std::uint32_t track_id = 0;
        std::uint32_t clip_id = 0;
        double start_beat = 0.0;
        double end_beat = 0.0;
    };
    /// From now on playback repeats that MIDI clip with nothing but its track's timeline (heard even
    /// if muted; its sends and Groups too; live playing on other tracks stays audible), until
    /// `clear_clip_playback`. The project's loop, mute and solo are not
    /// touched, nothing is saved, and renders ignore it. It follows the clip when it moves or changes
    /// length and ends when the clip is deleted or muted. Recording plays the whole song. False, with
    /// the reason in `why`, for a clip that cannot play alone.
    bool set_clip_playback(const core::ProjectModel& project, std::uint32_t track_id, std::uint32_t clip_id,
                           std::string* why = nullptr);
    void clear_clip_playback() noexcept;
    [[nodiscard]] const std::optional<ClipPlayback>& clip_playback() const noexcept { return clip_playback_; }
    /// Moves the playhead (main thread; applied by the audio thread).
    void seek_to_beat(double beat) noexcept;

    /// UI thread: stops any active sample audition preview (M7).
    void stop_audition() noexcept;

    [[nodiscard]] bool is_auditioning() const noexcept {
        return audition_active_.load(std::memory_order_acquire);
    }

    /// Completed live audio recording take returned on stop (M8).
    struct RecordedTake {
        std::uint32_t track_id = 0;
        double start_beat = 0.0;
        std::shared_ptr<core::AudioClipBuffer> buffer;
    };

    /// M17: one armed track and the engine input(s) it records.
    struct CaptureTarget {
        std::uint32_t track_id = 0;
        int first_input = 0; ///< 0-based engine input
        bool stereo = true;  ///< inputs (first, first+1) or mono duplicated to L/R
    };

    /// What a recording captures.
    enum class CaptureSource : std::uint8_t {
        Inputs, ///< the hardware inputs each target names
        Master, ///< the Master mix as it plays (no metronome, no previews); inputs 0 / 1 = left / right
    };

    /// Non-RT (M17): starts recording every target simultaneously. Frames are captured once the
    /// count-in (if any) is over; the take start beat is the transport position at that moment
    /// (`start_beat` is used when the transport does not move, e.g. in tests).
    bool begin_recording(std::vector<CaptureTarget> targets, double start_beat,
                         CaptureSource source = CaptureSource::Inputs);

    /// Non-RT (M17): stops recording and returns one take per target (empty if nothing captured).
    std::vector<RecordedTake> stop_recording();

    // ---- MIDI recording (M22) -------------------------------------------------------------------
    /// One note on / off played live on the target Instrument track.
    struct MidiCaptureEvent {
        /// Note on / off, or (M26) a controller value: CC number in `key`, pitch bend, channel pressure.
        enum class Kind : std::uint8_t { Note, CC, PitchBend, ChannelPressure };
        double beat = 0.0;     ///< absolute beat (take start + elapsed play time), block granularity
        float velocity = 0.0F; ///< 0..1 (Note: velocity; controllers: the value, bend 0.5 = centre)
        std::uint8_t key = 0;  ///< Note: pitch; CC: controller number
        bool on = true;
        Kind kind = Kind::Note;
    };
    struct RecordedMidi {
        std::uint32_t track_id = 0;
        double start_beat = 0.0;
        double end_beat = 0.0;
        std::vector<MidiCaptureEvent> events;
        std::uint64_t dropped_events = 0;
    };
    /// Non-RT: starts capturing the notes played on `track_id` (the engine's live MIDI target).
    /// Events are stored once the transport runs (after the count-in).
    bool begin_midi_capture(std::uint32_t track_id);
    /// Non-RT: stops the capture and returns what was played (empty events = nothing played).
    std::optional<RecordedMidi> stop_midi_capture();
    [[nodiscard]] bool is_capturing_midi() const noexcept {
        return midi_capture_active_.load(std::memory_order_acquire);
    }

    /// Legacy single-track API (M8): records inputs 1+2 (stereo) into `target_track_id`.
    bool begin_recording_capture(std::uint32_t target_track_id, double start_beat);

    /// Legacy single-track API (M8): returns the first take.
    std::optional<RecordedTake> stop_recording_capture();

    [[nodiscard]] bool is_capturing_audio() const noexcept {
        return capture_active_.load(std::memory_order_acquire);
    }
    [[nodiscard]] double capture_start_beat() const noexcept { return capture_start_beat_; }
    [[nodiscard]] std::uint32_t capture_target_track_id() const noexcept {
        return capture_target_track_id_;
    }
    [[nodiscard]] float capture_live_peak() const noexcept {
        return capture_live_peak_.load(std::memory_order_relaxed);
    }
    /// Frames lost because the capture queue was full (collector thread stalled). Reset at start.
    [[nodiscard]] std::uint64_t capture_dropped_frames() const noexcept {
        return capture_dropped_frames_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] const std::vector<CaptureTarget>& capture_targets() const noexcept {
        return capture_targets_;
    }

private:
    /// ~5.5 s at 48 kHz of slack for the collector thread (8 inputs × 4 bytes per frame).
    static constexpr std::size_t kCaptureQueueCapacity = 262144;

    struct AuditionBufferHolder {
        std::shared_ptr<const core::AudioClipBuffer> buffer;
        float gain = 0.85F;
        // Baccan Tune: part of a clip, with its live render over the buffer.
        std::shared_ptr<TuneSlot> tune;
        std::size_t first = 0;
        std::size_t end = 0;   ///< 0 = the whole buffer
        double speed = 1.0;    ///< buffer seconds per second (varispeed clips)
        std::size_t fade = 0;  ///< buffer frames faded at both ends
        std::uint32_t serial = 0;
        bool loopable = false; ///< repeats while `audition_loop_` is set
    };

    static int jack_process_cb(std::uint32_t nframes, void* arg) noexcept BACCAN_NONBLOCKING;
    static int jack_xrun_cb(void* arg) noexcept;
    static int jack_sample_rate_cb(std::uint32_t nframes, void* arg) noexcept;
    static int jack_buffer_size_cb(std::uint32_t nframes, void* arg) noexcept;
    static void jack_shutdown_cb(void* arg) noexcept;
    static void jack_port_registration_cb(std::uint32_t port_id, int registered,
                                          void* arg) noexcept;
    void apply_pipewire_requests() const;
    bool start_alsa();

    void drain_commands_rt() noexcept;
    void process_jack_midi_rt(std::uint32_t nframes) noexcept;
    void mix_metronome_rt(float* out_l, float* out_r, std::uint32_t nframes) noexcept;
    std::uint32_t start_audition_holder(AuditionBufferHolder* holder) noexcept; ///< returns its serial
    /// Length of the crossfade between two renders of a pitch-edited clip (12 ms).
    [[nodiscard]] std::uint32_t tune_fade_frames_rt() const noexcept {
        return static_cast<std::uint32_t>(0.012 * std::max(8000.0, transport_.sample_rate()));
    }
    void mix_audition_rt(float* out_l, float* out_r, std::uint32_t nframes) noexcept;
    /// Audio thread: while a clip plays alone, a playhead outside it jumps to its start.
    void keep_inside_clip_rt() noexcept;
    /// Main thread: keeps the clip playing alone in step with the project.
    void follow_clip_playback(const core::ProjectModel& project);
    std::optional<ClipPlayback> clip_playback_;
    /// Pushes one block of `inputs` into the capture queue while a recording runs.
    void capture_frames_rt(const float* const* inputs, std::uint32_t num_inputs,
                           std::uint32_t nframes) noexcept;
    /// Updates the input meters and, when `capture_inputs`, records this block of `inputs`.
    void capture_input_rt(const float* const* inputs, std::uint32_t num_inputs,
                          std::uint32_t nframes, bool capture_inputs) noexcept;
    void process_count_in_rt(float* out_l, float* out_r, std::uint32_t nframes) noexcept;

    Transport transport_;
    AudioGraph graph_;
    Graveyard graveyard_;
    EngineTelemetry telemetry_;
    std::array<std::atomic<std::uint32_t>, 128> midi_cc_map_{};
    std::atomic<bool> midi_learning_{false};
    core::SpscQueue<MidiCcEvent, 1024> midi_cc_queue_;
    MasterAnalysis master_analysis_;
    core::SpscQueue<EngineCommand, kCommandQueueCapacity> command_queue_;
    std::atomic<std::uint32_t> active_midi_track_id_{1};

    // Lock-free Browser sample audition state (M7)
    std::atomic<AuditionBufferHolder*> pending_audition_{nullptr};
    std::atomic<bool> audition_stop_requested_{false};
    std::atomic<bool> audition_active_{false};
    AuditionBufferHolder* active_audition_ = nullptr;
    double audition_read_pos_ = 0.0;
    std::atomic<bool> audition_loop_{false};
    std::atomic<std::uint32_t> audition_serial_{0};  ///< of the latest preview started (UI thread)
    std::atomic<std::uint64_t> audition_position_{0}; ///< serial (24 bits) and buffer frame (40 bits)
    std::uint64_t rt_frame_clock_ = 0; ///< output frames processed (times Baccan Tune crossfades)

    // Lock-free multi-input recording capture state (M8, M17)
    struct InputFrame {
        std::array<float, kMaxInputs> ch{};
    };
    std::unique_ptr<core::SpscQueue<InputFrame, kCaptureQueueCapacity>> capture_queue_;
    // M22 MIDI capture (RT producer: command / MIDI input path, consumer: UI thread)
    std::unique_ptr<core::SpscQueue<MidiCaptureEvent, 4096>> midi_capture_queue_;
    std::atomic<bool> midi_capture_active_{false};
    std::atomic<std::uint32_t> midi_capture_track_{0};
    std::atomic<std::uint64_t> midi_capture_dropped_{0};
    /// Last controller value captured per lane (RT thread only; reset by begin_midi_capture while
    /// the capture is inactive): 0..127 CCs, 128 channel pressure, 129 pitch bend. -1 = none yet.
    std::array<std::int32_t, 130> midi_capture_last_{};
    /// Beats elapsed since the capture started: advances per processed block while the transport
    /// plays (not during the count-in), so a take is linear even when the loop wraps or Stop rewinds.
    std::atomic<double> midi_capture_elapsed_{0.0};
    double midi_capture_start_beat_ = 0.0;
    void midi_capture_rt(const EngineCommand& cmd) noexcept;
    void midi_capture_advance_rt(std::uint32_t nframes, bool playing_at_block_start) noexcept;
    std::atomic<bool> capture_active_{false};
    std::atomic<bool> capture_from_master_{false};
    std::atomic<bool> capture_started_{false};   ///< first frame captured (after count-in)
    std::atomic<double> capture_first_beat_{0.0}; ///< transport beat of the first frame
    std::atomic<float> capture_live_peak_{0.0F};
    std::atomic<std::uint64_t> capture_dropped_frames_{0};
    std::uint32_t capture_target_track_id_ = 0;
    double capture_start_beat_ = 0.0;
    std::uint32_t capture_sample_rate_ = 48000;
    std::vector<CaptureTarget> capture_targets_;
    std::array<std::vector<float>, kMaxInputs> capture_channels_;
    std::thread capture_thread_;
    std::array<std::atomic<float>, kMaxInputs> input_peaks_{};

    // Count-in (RT-owned, M17)
    std::atomic<bool> count_in_active_{false};
    std::uint64_t count_in_remaining_ = 0;
    std::uint64_t count_in_elapsed_ = 0;
    std::int64_t count_in_last_beat_ = -1;
    bool count_in_record_ = false;

    float metro_phase_ = 0.0F;
    float metro_env_ = 0.0F;
    float metro_freq_ = 880.0F;
    std::int64_t last_metro_beat_ = -1;

    void* jack_client_ = nullptr;
    void* out_port_l_ = nullptr;
    void* out_port_r_ = nullptr;
    std::array<void*, kMaxInputs> in_ports_{}; ///< `in_1`..`in_8` (M17)
    void* midi_in_port_ = nullptr;

    std::atomic<bool> fallback_running_{false};
    std::thread fallback_thread_;

    BackendConfig backend_config_;
    std::unique_ptr<AlsaBackend> alsa_; ///< M18 direct ALSA backend
    std::string backend_name_ = "Not started";
    std::atomic<bool> ports_changed_{false};
    std::atomic<bool> server_lost_{false};
};

} // namespace baccan::audio
