#pragma once

#include "audio/audio_graph.hpp"
#include "core/project_model.hpp"

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace baccan::ai {

/// Output of 3-band heuristic stem separation (`separate_audio_stems`, M11 AI Layer 2).
struct StemSeparationResult {
    std::shared_ptr<core::AudioClipBuffer> bass;
    std::shared_ptr<core::AudioClipBuffer> mid_harmonic;
    std::shared_ptr<core::AudioClipBuffer> high_percussive;
};

/// Proposed gain and optional 3-band EQ adjustment for a single Source Track (`compute_auto_mix_plan`).
struct AutoMixStripAdjustment {
    std::uint32_t track_id = 0;
    std::string track_name;
    float measured_lufs = -70.0F;
    float old_gain_db = 0.0F;
    float new_gain_db = 0.0F;
    bool apply_eq = false;
    float eq_low_norm = 0.5F;
    float eq_mid_norm = 0.5F;
    float eq_high_norm = 0.5F;
};

/// Whole-mix gain-staging and spectral balance recommendation across Source Tracks.
struct AutoMixPlan {
    float target_lufs = -14.0F;
    std::vector<AutoMixStripAdjustment> adjustments;
};

/// Non-RT AI Layer 2 DSP analysis toolkit and asynchronous background job queue (M11).
///
/// All heavy analysis (audio-to-MIDI pitch tracking, 3-band stem splitting, auto-mix planning)
/// runs either synchronously via static helpers or asynchronously on a single dedicated background
/// worker thread — never touching the real-time audio thread.
class AiDspWorkerPool {
public:
    enum class JobStatus : std::uint8_t {
        Pending = 0,
        Running = 1,
        Completed = 2,
        Failed = 3,
    };

    AiDspWorkerPool();
    AiDspWorkerPool(const AiDspWorkerPool&) = delete;
    AiDspWorkerPool& operator=(const AiDspWorkerPool&) = delete;
    AiDspWorkerPool(AiDspWorkerPool&&) = delete;
    AiDspWorkerPool& operator=(AiDspWorkerPool&&) = delete;
    ~AiDspWorkerPool();

    /// Enqueues a background DSP/analysis job and returns its unique 1-based job ID.
    std::uint64_t submit_job(std::function<void()> task);

    /// Returns the current lifecycle status of `job_id` (returns `Failed` if unknown).
    [[nodiscard]] JobStatus job_status(std::uint64_t job_id) const;

    /// Blocks until `job_id` reaches `Completed` or `Failed` (returns immediately if unknown).
    void wait_for_job(std::uint64_t job_id) const;

    /// Monophonic YIN pitch tracker converting a stereo `AudioClipBuffer` to `MidiNote` events.
    [[nodiscard]] static std::vector<core::MidiNote>
    analyze_audio_to_midi(const core::AudioClipBuffer& buffer, double bpm,
                          double min_note_beats = 0.125);

    /// Splits a stereo `AudioClipBuffer` into `bass` (< 250 Hz), `mid_harmonic` (residual), and
    /// `high_percussive` (> 3500 Hz + subtle transient emphasis) such that their sum equals input.
    [[nodiscard]] static StemSeparationResult
    separate_audio_stems(const core::AudioClipBuffer& buffer);

    /// Computes per-track gain-staging and optional 3-band EQ suggestions toward `target_lufs`.
    [[nodiscard]] static AutoMixPlan compute_auto_mix_plan(const core::ProjectModel& model,
                                                             const audio::AudioGraph& graph,
                                                             float target_lufs = -14.0F,
                                                             bool suggest_eq = true);

private:
    struct JobEntry {
        std::uint64_t id = 0;
        std::function<void()> task;
    };

    void worker_loop();

    mutable std::mutex mutex_;
    std::condition_variable cv_;
    mutable std::condition_variable cv_done_;
    std::deque<JobEntry> queue_;
    std::unordered_map<std::uint64_t, JobStatus> statuses_;
    std::uint64_t next_job_id_ = 1;
    bool stopping_ = false;
    std::thread worker_;
};

} // namespace baccan::ai
