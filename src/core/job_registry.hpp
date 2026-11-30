#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace baccan::core {

/// What the program is doing in the background (and the few things it still does on the UI thread):
/// saving, opening, scanning plugins, rendering, analysing... The activity indicator at the top of
/// the window, the `baccan://activity` MCP resource and `baccan_ctl.py activity` all read it.
///
/// Thread-safe, independent of any user interface. Never touch it from the audio callback: it locks
/// and allocates.
class JobRegistry {
public:
    enum class State { Running, Done, Failed, Cancelled };

    /// One entry as the readers see it.
    struct Info {
        std::uint64_t id = 0;
        std::string kind;     ///< stable machine name: "project_save", "plugin_scan", ...
        std::string label;    ///< what it does, for people: "Saving project"
        std::string detail;   ///< optional: the file, the plugin being scanned, ...
        float progress = -1.0F; ///< 0..1, or < 0 when unknown
        bool cancellable = false;
        bool cancel_requested = false;
        bool on_ui_thread = false; ///< it cannot leave the UI thread: the window waits for it
        State state = State::Running;
        std::string message;  ///< outcome (finished jobs): "Saved", the error, ...
        double elapsed_s = 0.0;  ///< running: since it started; finished: how long it took
        double finished_ago_s = 0.0; ///< finished jobs: seconds since they ended
    };

    /// A slow UI frame and what took its time (see `FrameProfiler`).
    struct SlowFrame {
        double total_ms = 0.0;
        std::string parts; ///< "mcp tools/call export_mix 812.4 ms, panels 12.0 ms"
        double ago_s = 0.0;
    };

    class Job;

    /// The registry of the application.
    static JobRegistry& global();

    JobRegistry() = default;
    JobRegistry(const JobRegistry&) = delete;
    JobRegistry& operator=(const JobRegistry&) = delete;

    /// Registers a running job. `cancel` (optional) is called once, on the thread that asks for the
    /// cancellation, and makes the job cancellable.
    [[nodiscard]] Job start(std::string kind, std::string label, std::string detail = {},
                            std::function<void()> cancel = {});

    /// Running jobs and the finished ones still shown (finished: 3 s, failed: 8 s), oldest first.
    /// Quiet jobs (see `Job::set_quiet`) are left out while young unless `everything`.
    [[nodiscard]] std::vector<Info> snapshot(bool everything = false) const;
    [[nodiscard]] std::size_t running_count() const;
    /// Changes every time a job starts, finishes or changes its text or progress.
    [[nodiscard]] std::uint64_t version() const noexcept { return version_.load(std::memory_order_acquire); }
    /// True while something is running or a finished job is still shown (the indicator animates).
    [[nodiscard]] bool needs_redraw() const;

    /// Asks a running job to stop. False with the reason when it cannot.
    bool cancel(std::uint64_t id, std::string* why = nullptr);

    /// Called (from any thread) when a job starts or ends, so an idle window can wake up and draw
    /// it. Progress changes do not call it: the window redraws while jobs run anyway.
    void set_wake_callback(std::function<void()> wake);

    void record_slow_frame(double total_ms, std::string parts);
    [[nodiscard]] std::vector<SlowFrame> slow_frames() const;

    /// Tests: forget everything.
    void clear();

    static constexpr double kDoneLingerS = 3.0;
    static constexpr double kFailedLingerS = 8.0;
    static constexpr std::size_t kMaxSlowFrames = 20;
    static constexpr double kQuietShowAfterS = 0.5;

    /// Owner of a running entry: move-only. Destroying it while the job runs finishes it as done.
    class Job {
    public:
        Job() = default;
        Job(Job&& other) noexcept;
        Job& operator=(Job&& other) noexcept;
        Job(const Job&) = delete;
        Job& operator=(const Job&) = delete;
        ~Job();

        [[nodiscard]] std::uint64_t id() const noexcept { return id_; }
        [[nodiscard]] bool active() const noexcept { return registry_ != nullptr; }
        void set_label(std::string label);
        void set_detail(std::string detail);
        /// 0..1, or < 0 when unknown.
        void set_progress(float fraction);
        /// Reads the progress when someone looks (from any thread, under the registry's lock: it must
        /// be cheap, e.g. atomics). Dropped when the job ends.
        void set_progress_source(std::function<float()> source);
        /// The work cannot leave the UI thread: the indicator says the window waits for it.
        void set_on_ui_thread(bool on_ui_thread);
        /// Frequent background work (pitch renders, stretching, analysis): shown only once it has
        /// run for `kQuietShowAfterS`, and not kept on screen when it ended sooner.
        void set_quiet();
        /// True once someone asked to cancel it (cheap: workers may poll it often).
        [[nodiscard]] bool cancel_requested() const noexcept;
        void finish(std::string message = {});
        void fail(std::string message);
        void cancelled(std::string message = {});

    private:
        friend class JobRegistry;
        Job(JobRegistry* registry, std::uint64_t id, std::shared_ptr<std::atomic<bool>> cancel_flag)
            : registry_(registry), id_(id), cancel_flag_(std::move(cancel_flag)) {}
        void end(State state, std::string message);

        JobRegistry* registry_ = nullptr;
        std::uint64_t id_ = 0;
        std::shared_ptr<std::atomic<bool>> cancel_flag_;
    };

private:
    using Clock = std::chrono::steady_clock;
    struct Entry {
        std::string kind;
        std::string label;
        std::string detail;
        float progress = -1.0F;
        bool on_ui_thread = false;
        bool quiet = false;
        std::function<float()> progress_source;
        std::function<void()> cancel;
        std::shared_ptr<std::atomic<bool>> cancel_flag;
        State state = State::Running;
        std::string message;
        Clock::time_point started;
        Clock::time_point ended;
    };
    struct Slow {
        double total_ms = 0.0;
        std::string parts;
        Clock::time_point when;
    };

    template <typename F> void update(std::uint64_t id, F&& change, bool wake);
    void notify(bool wake);
    void prune_locked(Clock::time_point now) const;

    mutable std::mutex mutex_;
    mutable std::map<std::uint64_t, Entry> entries_; ///< pruned lazily
    std::vector<Slow> slow_;
    std::uint64_t next_id_ = 1;
    std::atomic<std::uint64_t> version_{0};
    std::function<void()> wake_; ///< guarded by mutex_ (copied out before the call)
};

[[nodiscard]] const char* job_state_name(JobRegistry::State state) noexcept;

/// What the activity indicator says about a snapshot: one running job by name, several by number
/// ("3 background actions"), otherwise the last one that ended.
struct ActivitySummary {
    enum class Look { Idle, Running, Done, Failed };
    Look look = Look::Idle;
    std::size_t running = 0;
    std::string text;        ///< "" when idle
    float progress = -1.0F;  ///< the single running job's progress (< 0: unknown or several jobs)
    bool window_waits = false; ///< a running job holds the UI thread
};
[[nodiscard]] ActivitySummary summarize_activity(const std::vector<JobRegistry::Info>& jobs);

} // namespace baccan::core
