#pragma once

#include "audio/audio_graph.hpp"
#include "audio/engine_command.hpp"
#include "audio/graveyard.hpp"
#include "audio/telemetry.hpp"
#include "audio/transport.hpp"
#include "core/project_model.hpp"
#include "core/spsc_queue.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <thread>

namespace baccan::audio {

/// Primary PipeWire / JACK real-time audio engine (SPEC §4.1, ST-8).
///
/// Connects to PipeWire (via `pipewire-jack`) or `jackd` through `libjack`. When no JACK server is
/// available and `allow_fallback` is enabled, runs an internal real-time simulation thread so UI,
/// transport, meters and tests operate deterministically in headless environments.
class AudioEngine {
public:
    static constexpr std::size_t kCommandQueueCapacity = 1024;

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

    /// Populates the default M2 studio routing layout.
    void setup_default_m2_session();

    /// Non-RT: synchronizes Transport and AudioGraph (tracks, devices, params, sends and clips)
    /// from the authoritative `ProjectModel`.
    void sync_from_project(const core::ProjectModel& project);

    /// Non-RT: renders `project` offline at `sample_rate` and writes a 16-bit PCM stereo WAV file
    /// to `wav_path` (SPEC PS-6, D-008). When `duration_beats <= 0.0`, renders the full song span
    /// plus a 2-beat reverb/release tail.
    static bool render_offline_to_wav(const core::ProjectModel& project,
                                      const std::filesystem::path& wav_path,
                                      double duration_beats = 0.0,
                                      std::uint32_t sample_rate = 48000);

    /// UI / MCP thread: enqueues a fixed-size command for the RT thread (SPEC RT-5).
    bool submit_command(const EngineCommand& cmd) noexcept { return command_queue_.try_push(cmd); }

    /// Directly executes a single audio block of `nframes` into `out_l` and `out_r`.
    /// Optional `in_l`/`in_r` carry live hardware capture frames (M8).
    /// Bound by SPEC §4.1 (zero heap allocations, zero locks, zero blocking syscalls).
    void process_block(float* out_l, float* out_r, std::uint32_t nframes,
                       const float* in_l = nullptr, const float* in_r = nullptr) noexcept;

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

    /// Non-RT: begins capturing stereo audio from JACK `in_L`/`in_R` (or `process_block` inputs)
    /// into a background collector thread via a lock-free SPSC ring buffer (M8).
    bool begin_recording_capture(std::uint32_t target_track_id, double start_beat);

    /// Non-RT: stops capturing, drains remaining frames from the SPSC ring, and returns the take.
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

private:
    static constexpr std::size_t kCaptureQueueCapacity = 65536;

    struct AuditionBufferHolder {
        std::shared_ptr<const core::AudioClipBuffer> buffer;
        float gain = 0.85F;
    };

    static int jack_process_cb(std::uint32_t nframes, void* arg) noexcept;
    static int jack_xrun_cb(void* arg) noexcept;
    static int jack_sample_rate_cb(std::uint32_t nframes, void* arg) noexcept;
    static int jack_buffer_size_cb(std::uint32_t nframes, void* arg) noexcept;

    void drain_commands_rt() noexcept;
    void process_jack_midi_rt(std::uint32_t nframes) noexcept;
    void mix_metronome_rt(float* out_l, float* out_r, std::uint32_t nframes) noexcept;
    void mix_audition_rt(float* out_l, float* out_r, std::uint32_t nframes) noexcept;
    void capture_input_rt(const float* in_l, const float* in_r, std::uint32_t nframes) noexcept;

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

    // Lock-free Live Audio Recording capture state (M8)
    std::unique_ptr<core::SpscQueue<StereoFrame, kCaptureQueueCapacity>> capture_queue_;
    std::atomic<bool> capture_active_{false};
    std::atomic<float> capture_live_peak_{0.0F};
    std::uint32_t capture_target_track_id_ = 0;
    double capture_start_beat_ = 0.0;
    std::shared_ptr<core::AudioClipBuffer> capture_buffer_;
    std::thread capture_thread_;

    float metro_phase_ = 0.0F;
    float metro_env_ = 0.0F;
    float metro_freq_ = 880.0F;
    std::int64_t last_metro_beat_ = -1;

    void* jack_client_ = nullptr;
    void* out_port_l_ = nullptr;
    void* out_port_r_ = nullptr;
    void* in_port_l_ = nullptr;
    void* in_port_r_ = nullptr;
    void* midi_in_port_ = nullptr;

    std::atomic<bool> fallback_running_{false};
    std::thread fallback_thread_;
};

} // namespace baccan::audio
