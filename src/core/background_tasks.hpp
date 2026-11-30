#pragma once

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace baccan::core {

/// Work taken off the UI thread: each task gets its own thread (they are few and long: renders,
/// exports). Never used from the audio callback.
class BackgroundTasks {
public:
    BackgroundTasks() = default;
    ~BackgroundTasks();
    BackgroundTasks(const BackgroundTasks&) = delete;
    BackgroundTasks& operator=(const BackgroundTasks&) = delete;

    void run(std::function<void()> work);
    /// Joins the tasks that have ended (cheap; call once per frame).
    void reap();
    /// Waits for every task (quitting).
    void join_all();
    [[nodiscard]] std::size_t running() const;

private:
    struct Task {
        std::thread thread;
        std::shared_ptr<bool> done; ///< guarded by mutex_
    };
    mutable std::mutex mutex_;
    std::list<Task> tasks_;
};

/// One background thread that runs its tasks in order: the project's file I/O (saves, autosaves,
/// opening), so two writes never overlap and an autosave never races a save.
class SerialWorker {
public:
    SerialWorker() = default;
    ~SerialWorker();
    SerialWorker(const SerialWorker&) = delete;
    SerialWorker& operator=(const SerialWorker&) = delete;

    void post(std::function<void()> work);
    /// Tasks queued or running.
    [[nodiscard]] std::size_t pending() const;
    /// Blocks until every queued task has run.
    void wait_idle();
    /// Runs what is queued, then stops the thread.
    void stop();

private:
    void loop();
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::condition_variable idle_cv_;
    std::deque<std::function<void()>> queue_;
    std::size_t busy_ = 0;
    bool stopping_ = false;
    std::thread thread_;
};

/// UI-thread work that waits until the window has shown a frame (so the activity indicator says
/// what is about to hold the window). The UI loop calls `run()` right after presenting.
class AfterFrameQueue {
public:
    void post(std::function<void()> work);
    /// Runs what was posted before this frame was presented (work posted while running waits for
    /// the next frame). Returns how many ran.
    std::size_t run();
    /// Quitting: drops what never ran (its owners answer with an error).
    void drop();
    [[nodiscard]] bool empty() const;

private:
    mutable std::mutex mutex_;
    std::vector<std::function<void()>> queue_;
};

} // namespace baccan::core
