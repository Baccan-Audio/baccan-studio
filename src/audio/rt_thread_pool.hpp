#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <thread>

namespace baccan::audio {

/// Lock-free, allocation-free worker thread pool for parallelizing Stage 1 audio graph nodes.
///
/// The real-time audio thread submits a batch via `parallel_for_rt()`, participates in stealing
/// items alongside the background workers, and waits using `std::this_thread::yield()` with zero
/// heap allocations and zero blocking mutexes.
class RtThreadPool {
public:
    static constexpr std::size_t kMinWorkers = 1;
    static constexpr std::size_t kMaxWorkers = 8;

    using TaskFn = void (*)(std::size_t item_index, void* user_data) noexcept;

    RtThreadPool() noexcept = default;
    RtThreadPool(const RtThreadPool&) = delete;
    RtThreadPool& operator=(const RtThreadPool&) = delete;
    RtThreadPool(RtThreadPool&&) = delete;
    RtThreadPool& operator=(RtThreadPool&&) = delete;
    ~RtThreadPool();

    /// Non-RT: spawns `num_workers` background threads (clamped to `1..8`).
    /// If already running, stops existing workers before starting the new pool.
    void start(std::size_t num_workers);

    /// Non-RT: signals all workers to stop, wakes them via `generation_`, and joins all threads.
    void stop() noexcept;

    [[nodiscard]] bool is_running() const noexcept {
        return running_.load(std::memory_order_acquire);
    }

    [[nodiscard]] std::size_t worker_count() const noexcept {
        return worker_count_.load(std::memory_order_acquire);
    }

    /// RT-safe: executes `fn(i, user_data)` for `i in [0, count)` across worker threads and the
    /// calling thread. Falls back to inline execution if `!is_running()` or `count <= 1`.
    void parallel_for_rt(std::size_t count, TaskFn fn, void* user_data) noexcept;

private:
    static constexpr std::size_t kCacheLineSize = 64;
    static constexpr std::size_t kActiveSpinIterations = 32;
    static constexpr std::int64_t kIdleSleepUs = 50;

    void worker_loop() noexcept;

    alignas(kCacheLineSize) std::atomic<bool> running_{false};
    alignas(kCacheLineSize) std::atomic<std::uint64_t> generation_{0};
    alignas(kCacheLineSize) std::atomic<std::size_t> next_index_{0};
    alignas(kCacheLineSize) std::atomic<std::size_t> completed_{0};
    alignas(kCacheLineSize) std::atomic<std::size_t> active_workers_{0};

    std::atomic<TaskFn> task_fn_{nullptr};
    std::atomic<void*> task_user_data_{nullptr};
    std::atomic<std::size_t> task_count_{0};
    std::atomic<std::size_t> worker_count_{0};

    std::array<std::thread, kMaxWorkers> workers_{};
};

} // namespace baccan::audio
