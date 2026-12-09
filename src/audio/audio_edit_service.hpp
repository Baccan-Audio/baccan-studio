// The Audio Editor's background work: computing edits, loading audio to draw and measuring it.
#pragma once

#include "core/audio_edit.hpp"
#include "core/command_bus.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace baccan::audio {

/// `core::PitchBaker`: the clip's pitch edit rendered into `source` (its audio at its own speed).
[[nodiscard]] std::shared_ptr<const core::AudioClipBuffer>
bake_pitch_edit(const core::ClipModel& clip, const std::shared_ptr<const core::AudioClipBuffer>& source,
                const core::TempoMap& tempo);

enum class AudioEditState : std::uint8_t { Idle, Running, Done, Failed };
[[nodiscard]] const char* audio_edit_state_name(AudioEditState state) noexcept; ///< "running", ...

struct AudioEditStatus {
    std::uint64_t job = 0; ///< 0: the request was refused before it started
    AudioEditState state = AudioEditState::Idle;
    std::string operation; ///< slug ("gain", "save_sample", ...)
    std::uint32_t track_id = 0;
    std::uint32_t clip_id = 0; ///< the clip to look at now (a split makes new ones)
    std::optional<std::uint32_t> zone_id; ///< the edit was on this sampler zone, not on a clip
    core::FrameRange selection; ///< what to select there afterwards
    bool changed = false;       ///< the project changed (one undo step)
    std::string message;
    std::string error;
    std::string file; ///< the new audio file or saved sample
};

/// What the editor draws: the clip's audio at its own speed with its overview.
struct AudioEditView {
    std::shared_ptr<const core::WaveformPeaks> peaks; ///< null while loading or on failure
    std::string error;
};

/// A thread that runs posted tasks one after the other.
class TaskThread {
public:
    TaskThread() = default;
    TaskThread(const TaskThread&) = delete;
    TaskThread& operator=(const TaskThread&) = delete;
    TaskThread(TaskThread&&) = delete;
    TaskThread& operator=(TaskThread&&) = delete;
    ~TaskThread();
    void post(std::function<void()> task);
    void stop(); ///< finishes the running task, drops the waiting ones

private:
    void run();
    std::mutex mutex_;
    std::condition_variable ready_;
    std::deque<std::function<void()>> tasks_;
    std::thread thread_;
    bool stop_ = false;
};

/// Runs the Audio Editor's operations. All methods are for the main (UI) thread, which is also where
/// finished edits are applied to the project (`poll`); the heavy work happens on two worker threads,
/// one for edits and one for loading and measuring, so long files do not stall the UI.
class AudioEditService {
public:
    explicit AudioEditService(core::CommandBus& bus);
    AudioEditService(const AudioEditService&) = delete;
    AudioEditService& operator=(const AudioEditService&) = delete;
    AudioEditService(AudioEditService&&) = delete;
    AudioEditService& operator=(AudioEditService&&) = delete;
    ~AudioEditService();

    /// Where new audio files go (default: a temporary folder).
    void set_output_directory(std::function<std::filesystem::path()> directory) {
        output_directory_ = std::move(directory);
    }
    /// The sample folder of "Save as sample", and what to do after a sample was written there.
    void set_sample_directory(std::function<std::filesystem::path()> directory, std::function<void()> saved) {
        sample_directory_ = std::move(directory);
        sample_saved_ = std::move(saved);
    }
    /// Called from a worker thread when something finished (wakes an idle UI).
    void set_wake_callback(std::function<void()> wake);

    /// Starts an edit. Geometry operations are applied at once (state Done or Failed); the others
    /// return Running and are applied by a later `poll`. Only one edit runs at a time.
    /// With `zone_id` the target is that sampler zone's sample (`clip_id` is ignored).
    AudioEditStatus start(std::uint32_t track_id, std::uint32_t clip_id, core::AudioEditOp op,
                          core::FrameRange selection, const core::AudioEditParams& params = {},
                          std::optional<std::uint32_t> zone_id = std::nullopt);
    /// Writes the selection (empty: the whole clip), as the clip plays it, into the sample folder.
    AudioEditStatus save_selection(std::uint32_t track_id, std::uint32_t clip_id, core::FrameRange selection,
                                   std::optional<std::uint32_t> zone_id = std::nullopt);
    /// Applies a finished edit. Call every frame.
    void poll();
    [[nodiscard]] bool busy() const noexcept { return status_.state == AudioEditState::Running; }
    /// The latest edit that was started.
    [[nodiscard]] const AudioEditStatus& status() const noexcept { return status_; }
    /// The edit with that job number, the latest or an earlier one (the last 64 are kept).
    [[nodiscard]] std::optional<AudioEditStatus> status_of(std::uint64_t job) const {
        if (status_.job == job) {
            return status_;
        }
        for (const AudioEditStatus& s : past_) {
            if (s.job == job) {
                return s;
            }
        }
        return std::nullopt;
    }
    /// Waits for the running edit and applies it (MCP, tests). False if it is still running.
    bool wait(std::chrono::milliseconds timeout);

    /// Audio from the last Cut or Copy (null: nothing).
    [[nodiscard]] const std::shared_ptr<const core::AudioClipBuffer>& clipboard() const noexcept {
        return clipboard_;
    }

    /// The audio of `clip` to draw, loading it in the background the first time.
    [[nodiscard]] AudioEditView view(const core::ClipModel& clip);
    /// The measurements of a range of `source`, in the background: nullopt until they are ready. A
    /// newer request abandons the one being computed.
    [[nodiscard]] std::optional<core::AudioStats>
    stats(const std::shared_ptr<const core::AudioClipBuffer>& source, core::FrameRange range);
    /// Waits until the views and measurements asked for so far are done (MCP, tests).
    bool wait_analysis(std::chrono::milliseconds timeout);

private:
    struct ViewEntry {
        std::shared_ptr<const core::AudioClipBuffer> key; ///< the clip's buffer
        std::string path;
        bool done = false;
        AudioEditView view;
    };
    struct StatsEntry {
        std::shared_ptr<const core::AudioClipBuffer> source;
        core::FrameRange range;
        bool done = false;
        core::AudioStats stats;
        std::atomic<bool> cancel{false};
    };

    [[nodiscard]] std::filesystem::path output_directory() const;
    /// Makes `next` the latest edit, keeping the one before it.
    void replace_status(AudioEditStatus next) {
        if (status_.job != 0 && status_.job != next.job) {
            past_.push_back(std::move(status_));
            while (past_.size() > 64) {
                past_.pop_front();
            }
        }
        status_ = std::move(next);
    }
    void wake();

    core::CommandBus& bus_;
    std::function<std::filesystem::path()> output_directory_;
    std::function<std::filesystem::path()> sample_directory_;
    std::function<void()> sample_saved_;

    // Main thread only:
    AudioEditStatus status_;
    std::deque<AudioEditStatus> past_;
    std::uint64_t next_job_ = 1;
    std::uint64_t generation_ = 0; ///< project the cached views and measurements belong to
    std::shared_ptr<const core::AudioClipBuffer> clipboard_;

    // Shared with the workers:
    mutable std::mutex mutex_;
    std::condition_variable finished_;
    std::function<void()> wake_;
    struct Finished {
        core::AudioEditJob job;
        core::AudioEditOutput output;
        std::uint64_t generation = 0;
        bool sample = false; ///< a "Save as sample": `output.path` is the file, nothing to commit
    };
    std::optional<Finished> done_;
    std::vector<std::shared_ptr<ViewEntry>> views_;  ///< most recently used first
    std::vector<std::shared_ptr<StatsEntry>> stats_; ///< most recently used first
    int analysing_ = 0;

    TaskThread editor_;
    TaskThread analyser_;
};

} // namespace baccan::audio
