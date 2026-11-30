#include "core/background_tasks.hpp"

namespace baccan::core {

// ---- BackgroundTasks ----------------------------------------------------------------------------

BackgroundTasks::~BackgroundTasks() {
    join_all();
}

void BackgroundTasks::run(std::function<void()> work) {
    auto done = std::make_shared<bool>(false);
    const std::scoped_lock lock(mutex_);
    Task& task = tasks_.emplace_back();
    task.done = done;
    task.thread = std::thread([this, done, work = std::move(work)]() mutable {
        work();
        work = nullptr; // release what the work held before saying it ended
        const std::scoped_lock done_lock(mutex_);
        *done = true;
    });
}

void BackgroundTasks::reap() {
    std::list<Task> finished;
    {
        const std::scoped_lock lock(mutex_);
        for (auto it = tasks_.begin(); it != tasks_.end();) {
            if (*it->done) {
                finished.splice(finished.end(), tasks_, it++);
            } else {
                ++it;
            }
        }
    }
    for (Task& t : finished) {
        t.thread.join(); // it has returned already, or is about to
    }
}

void BackgroundTasks::join_all() {
    std::list<Task> all;
    {
        const std::scoped_lock lock(mutex_);
        all.swap(tasks_);
    }
    for (Task& t : all) {
        if (t.thread.joinable()) {
            t.thread.join();
        }
    }
}

std::size_t BackgroundTasks::running() const {
    const std::scoped_lock lock(mutex_);
    std::size_t n = 0;
    for (const Task& t : tasks_) {
        n += *t.done ? 0U : 1U;
    }
    return n;
}

// ---- SerialWorker -------------------------------------------------------------------------------

SerialWorker::~SerialWorker() {
    stop();
}

void SerialWorker::post(std::function<void()> work) {
    {
        const std::scoped_lock lock(mutex_);
        if (!thread_.joinable()) {
            stopping_ = false;
            thread_ = std::thread([this]() { loop(); });
        }
        queue_.push_back(std::move(work));
    }
    cv_.notify_one();
}

std::size_t SerialWorker::pending() const {
    const std::scoped_lock lock(mutex_);
    return queue_.size() + busy_;
}

void SerialWorker::wait_idle() {
    std::unique_lock lock(mutex_);
    idle_cv_.wait(lock, [this]() { return queue_.empty() && busy_ == 0; });
}

void SerialWorker::stop() {
    {
        const std::scoped_lock lock(mutex_);
        stopping_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) {
        thread_.join();
    }
}

void SerialWorker::loop() {
    for (;;) {
        std::function<void()> work;
        {
            std::unique_lock lock(mutex_);
            cv_.wait(lock, [this]() { return stopping_ || !queue_.empty(); });
            if (queue_.empty()) {
                return; // stopping, and nothing left to do
            }
            work = std::move(queue_.front());
            queue_.pop_front();
            ++busy_;
        }
        work();
        work = nullptr;
        {
            const std::scoped_lock lock(mutex_);
            --busy_;
        }
        idle_cv_.notify_all();
    }
}

// ---- AfterFrameQueue ----------------------------------------------------------------------------

void AfterFrameQueue::post(std::function<void()> work) {
    const std::scoped_lock lock(mutex_);
    queue_.push_back(std::move(work));
}

std::size_t AfterFrameQueue::run() {
    std::vector<std::function<void()>> ready;
    {
        const std::scoped_lock lock(mutex_);
        ready.swap(queue_);
    }
    for (auto& work : ready) {
        work();
        work = nullptr;
    }
    return ready.size();
}

void AfterFrameQueue::drop() {
    std::vector<std::function<void()>> dropped;
    {
        const std::scoped_lock lock(mutex_);
        dropped.swap(queue_);
    }
    // destroyed here, outside the lock
}

bool AfterFrameQueue::empty() const {
    const std::scoped_lock lock(mutex_);
    return queue_.empty();
}

} // namespace baccan::core
