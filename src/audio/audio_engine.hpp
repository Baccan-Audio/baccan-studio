#pragma once

#include "audio/audio_graph.hpp"
#include "audio/engine_command.hpp"
#include "audio/graveyard.hpp"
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
                              const float* const* inputs, std::uint32_t num_inputs) noexcept;

    /// RT: handles one raw MIDI message for the live MIDI target track (JACK / ALSA backends).
    void handle_midi_message_rt(const std::uint8_t* data, std::size_t size) noexcept;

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

    void set_active_midi_track_id(std::uint32_t track_id) noexcept {
        active_midi_track_id_.store(track_id, std::memory_order_release);
    }
    [[nodiscard]] std::uint32_t active_midi_track_id() const noexcept {
        return active_midi_track_id_.load(std::memory_order_acquire);
    }

    /// UI thread: starts lock-free real-time preview playback of a preloaded WAV buffer (M7).
    void start_audition(std::shared_ptr<const core::AudioClipBuffer> buffer,
                        float gain = 0.85F) noexcept;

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

    /// Non-RT (M17): starts recording every target simultaneously. Frames are captured once the
    /// count-in (if any) is over; the take start beat is the transport position at that moment
    /// (`start_beat` is used when the transport does not move, e.g. in tests).
    bool begin_recording(std::vector<CaptureTarget> targets, double start_beat);

    /// Non-RT (M17): stops recording and returns one take per target (empty if nothing captured).
    std::vector<RecordedTake> stop_recording();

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
    };

    static int jack_process_cb(std::uint32_t nframes, void* arg) noexcept;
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
    void mix_audition_rt(float* out_l, float* out_r, std::uint32_t nframes) noexcept;
    void capture_input_rt(const float* const* inputs, std::uint32_t num_inputs,
                          std::uint32_t nframes) noexcept;
    void process_count_in_rt(float* out_l, float* out_r, std::uint32_t nframes) noexcept;

    Transport transport_;
    AudioGraph graph_;
    Graveyard graveyard_;
    EngineTelemetry telemetry_;
    core::SpscQueue<EngineCommand, kCommandQueueCapacity> command_queue_;
    std::atomic<std::uint32_t> active_midi_track_id_{1};

    // Lock-free Browser sample audition state (M7)
    std::atomic<AuditionBufferHolder*> pending_audition_{nullptr};
    std::atomic<bool> audition_stop_requested_{false};
    std::atomic<bool> audition_active_{false};
    AuditionBufferHolder* active_audition_ = nullptr;
    double audition_read_pos_ = 0.0;

    // Lock-free multi-input recording capture state (M8, M17)
    struct InputFrame {
        std::array<float, kMaxInputs> ch{};
    };
    std::unique_ptr<core::SpscQueue<InputFrame, kCaptureQueueCapacity>> capture_queue_;
    std::atomic<bool> capture_active_{false};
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
