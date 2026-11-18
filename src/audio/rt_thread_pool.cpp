#include "audio/rt_thread_pool.hpp"

#include <algorithm>
#include <chrono>

namespace baccan::audio {

RtThreadPool::~RtThreadPool() {
    stop();
}

void RtThreadPool::start(std::size_t num_workers) {
    if (is_running()) {
        stop();
    }

    const std::size_t clamped = std::clamp(num_workers, kMinWorkers, kMaxWorkers);
    worker_count_.store(clamped, std::memory_order_release);
    running_.store(true, std::memory_order_release);

    for (std::size_t i = 0; i < clamped; ++i) {
        workers_[i] = std::thread([this]() { worker_loop(); });
    }
}

void RtThreadPool::stop() noexcept {
    running_.store(false, std::memory_order_release);
    // Increment by 2 to preserve even (idle) parity while waking any workers polling generation_.
    generation_.fetch_add(2, std::memory_order_release);

    for (auto& worker : workers_) {
        if (worker.joinable()) {
            worker.join();
        }
    }
    worker_count_.store(0, std::memory_order_release);
}

void RtThreadPool::parallel_for_rt(std::size_t count, TaskFn fn, void* user_data) noexcept {
    if (fn == nullptr || count == 0) {
        return;
    }
    if (!is_running() || count <= 1) {
        for (std::size_t i = 0; i < count; ++i) {
            fn(i, user_data);
        }
        return;
    }

    task_fn_.store(fn, std::memory_order_relaxed);
    task_user_data_.store(user_data, std::memory_order_relaxed);
    task_count_.store(count, std::memory_order_relaxed);
    next_index_.store(0, std::memory_order_relaxed);
    completed_.store(0, std::memory_order_relaxed);

    // Odd generation marks the batch active and publishes task metadata to workers.
    generation_.fetch_add(1, std::memory_order_release);

    while (true) {
        const std::size_t idx = next_index_.fetch_add(1, std::memory_order_acq_rel);
        if (idx >= count) {
            break;
        }
        fn(idx, user_data);
        completed_.fetch_add(1, std::memory_order_release);
    }

    while (completed_.load(std::memory_order_acquire) < count) {
        std::this_thread::yield();
    }

    // Even generation closes the batch so late-waking workers cannot read stale task metadata.
    generation_.fetch_add(1, std::memory_order_release);

    while (active_workers_.load(std::memory_order_acquire) > 0) {
        std::this_thread::yield();
    }
}

void RtThreadPool::worker_loop() noexcept {
    std::uint64_t last_gen = 0;
    std::size_t idle_spins = 0;

    while (running_.load(std::memory_order_acquire)) {
        const std::uint64_t gen = generation_.load(std::memory_order_acquire);
        if ((gen & 1U) != 0U && gen != last_gen) {
            active_workers_.fetch_add(1, std::memory_order_acq_rel);
            if (generation_.load(std::memory_order_acquire) == gen) {
                last_gen = gen;
                const TaskFn fn = task_fn_.load(std::memory_order_relaxed);
                void* const user_data = task_user_data_.load(std::memory_order_relaxed);
                const std::size_t count = task_count_.load(std::memory_order_relaxed);

                while (true) {
                    const std::size_t idx = next_index_.fetch_add(1, std::memory_order_acq_rel);
                    if (idx >= count) {
                        break;
                    }
                    fn(idx, user_data);
                    completed_.fetch_add(1, std::memory_order_release);
                }
                idle_spins = 0;
            }
            active_workers_.fetch_sub(1, std::memory_order_release);
            continue;
        }

        if (idle_spins < kActiveSpinIterations) {
            ++idle_spins;
            std::this_thread::yield();
        } else {
            std::this_thread::sleep_for(std::chrono::microseconds(kIdleSleepUs));
        }
    }
}

} // namespace baccan::audio
