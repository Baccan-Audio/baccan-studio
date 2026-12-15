#pragma once

#include "core/job_registry.hpp"
#include "core/project_model.hpp"
#include "tune/analysis.hpp"
#include "tune/edit.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <tuple>
#include <utility>

namespace baccan::audio {

/// What the analysis of one clip recording found. All times are source seconds (see tune/edit.hpp).
struct PitchAnalysis {
    tune::PitchContour contour;
    std::shared_ptr<const tune::PitchEdit> seed; ///< the unedited notes
};

enum class TuneState : std::uint8_t { None = 0, Queued, Running, Ready, Cancelled, Failed };
[[nodiscard]] const char* tune_state_name(TuneState state) noexcept; ///< "none", "queued", ...

struct TuneStatus {
    TuneState state = TuneState::None;
    float progress = 0.0F;                        ///< 0..1
    std::shared_ptr<const PitchAnalysis> result;  ///< when Ready
    std::string error;                            ///< when Failed
    bool from_disk_cache = false;
};

/// Baccan Tune's background analysis: one worker thread analyses clip recordings (never the UI or
/// audio thread), with progress and cancel. Results are kept in memory per recording and on disk
/// (`<cache>/tune`, keyed by the audio content), so opening a clip again is instant.
///
/// Every method is thread-safe and returns without waiting for an analysis.
class TuneService {
public:
    struct Options {
        std::filesystem::path cache_dir; ///< empty = `core::cache_root() / "tune"`
        bool disk_cache = true;
        tune::AnalysisSettings settings;
    };

    TuneService();
    explicit TuneService(Options options);
    TuneService(const TuneService&) = delete;
    TuneService& operator=(const TuneService&) = delete;
    TuneService(TuneService&&) = delete;
    TuneService& operator=(TuneService&&) = delete;
    ~TuneService(); ///< cancels every job and joins the worker

    /// Offline (blocking): the analysis of `buffer` from the disk cache, or computed now and cached.
    /// Null when the audio cannot be analysed or `cancel` is set. For renders outside the editor
    /// (export, freeze); the same result the background worker gives.
    /// `detection` is the clip's (`PitchEdit::detection`); Normal analyses with `options.settings`.
    [[nodiscard]] static std::shared_ptr<const PitchAnalysis>
    analyze_now(const core::AudioClipBuffer& buffer, double buffer_scale, const Options& options,
                const std::atomic<bool>* cancel = nullptr, const tune::DetectionSettings& detection = {});

    /// The analysis settings for a clip's detection settings: `base` itself for Normal, else `base`
    /// with the detection values in place.
    [[nodiscard]] static tune::AnalysisSettings effective_settings(const tune::AnalysisSettings& base,
                                                                   const tune::DetectionSettings& detection);

    /// The state of the analysis of `buffer` (nothing is started). `buffer_scale` is
    /// `core::ClipTuneMap::buffer_scale`: source seconds per buffer second.
    /// Each detection setting is its own analysis (the clip's `PitchEdit::detection`).
    [[nodiscard]] TuneStatus status(const std::shared_ptr<const core::AudioClipBuffer>& buffer,
                                    double buffer_scale, const tune::DetectionSettings& detection = {}) const;
    /// Starts the analysis unless it is already queued, running or ready (a cancelled or failed one
    /// starts again). `force` re-analyses even a ready or disk-cached result.
    TuneStatus request(const std::shared_ptr<const core::AudioClipBuffer>& buffer, double buffer_scale,
                       bool force = false, const tune::DetectionSettings& detection = {});
    /// Cancels a queued or running analysis; false if there was none.
    bool cancel(const std::shared_ptr<const core::AudioClipBuffer>& buffer, double buffer_scale,
                const tune::DetectionSettings& detection = {});
    void cancel_all();

    /// Called from the worker thread whenever a job ends (e.g. to wake an idle UI). Thread-safe.
    void set_wake_callback(std::function<void()> wake);
    /// Waits until nothing is queued or running (tests, headless tools). False on timeout.
    bool wait_idle(std::chrono::milliseconds timeout);

private:
    struct Job {
        std::shared_ptr<const core::AudioClipBuffer> buffer; ///< released when the job ends
        double scale = 1.0;
        tune::DetectionSettings detection;
        bool force = false;
        std::atomic<bool> cancel{false};
        std::atomic<float> progress{0.0F};
        // Guarded by the service mutex:
        TuneState state = TuneState::Queued;
        std::shared_ptr<const PitchAnalysis> result;
        std::string error;
        bool from_disk = false;
    };
    using Key = std::tuple<const void*, long long, std::uint64_t>;
    struct Entry {
        std::weak_ptr<const core::AudioClipBuffer> buffer; ///< detects a recycled address
        std::shared_ptr<Job> job;
    };

    [[nodiscard]] static Key key_of(const core::AudioClipBuffer* buffer, double scale,
                                    const tune::DetectionSettings& detection) noexcept;
    [[nodiscard]] static TuneStatus status_of(const Job& job);
    [[nodiscard]] const Entry* find_locked(const std::shared_ptr<const core::AudioClipBuffer>& buffer,
                                           double scale, const tune::DetectionSettings& detection) const;
    struct Outcome {
        std::shared_ptr<const PitchAnalysis> result;
        bool from_disk = false;
        std::string error;
    };
    [[nodiscard]] static Outcome compute(const core::AudioClipBuffer& buffer, double scale, const Options& options,
                                         const tune::DetectionSettings& detection, bool force,
                                         const tune::AnalysisHooks& hooks);
    void worker();
    void run(Job& job, core::JobRegistry::Job& activity);

    Options options_;
    mutable std::mutex mutex_;
    std::condition_variable work_cv_;
    std::condition_variable idle_cv_;
    std::map<Key, Entry> entries_;
    std::deque<std::shared_ptr<Job>> queue_;
    std::shared_ptr<Job> running_;
    std::function<void()> wake_;
    bool stop_ = false;
    std::thread thread_;
};

} // namespace baccan::audio
