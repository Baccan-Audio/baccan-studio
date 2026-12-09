#pragma once

#include "core/spsc_queue.hpp"

#include <atomic>
#include <cstddef>
#include <thread>
#include <type_traits>

namespace baccan::audio {

/// Trivial pointer + deleter pair pushed by the RT thread onto the graveyard queue (SPEC RT-7).
struct GarbageItem {
    void* ptr = nullptr;
    void (*destroy)(void*) noexcept = nullptr;
    bool on_owner_thread = false; ///< plugin objects whose destruction can call main-thread APIs
};
static_assert(std::is_trivially_copyable_v<GarbageItem>);

/// Lock-free SPSC graveyard queue drained by a non-RT maintenance thread (SPEC RT-7, §5.1).
///
/// The RT audio thread calls `retire(ptr)` when an old execution plan, device or node is swapped
/// out; the maintenance thread periodically calls `drain()` to run destructors and free memory
/// safely off the audio thread.
class Graveyard {
public:
    static constexpr std::size_t kCapacity = 512;

    Graveyard() noexcept = default;
    Graveyard(const Graveyard&) = delete;
    Graveyard& operator=(const Graveyard&) = delete;
    Graveyard(Graveyard&&) = delete;
    Graveyard& operator=(Graveyard&&) = delete;
    ~Graveyard();

    /// RT-safe: enqueues a pre-packaged `GarbageItem` for destruction on the maintenance thread.
    bool retire_item(GarbageItem item) noexcept {
        if (item.ptr == nullptr || item.destroy == nullptr) {
            return true;
        }
        return item.on_owner_thread ? owner_queue_.try_push(item) : queue_.try_push(item);
    }

    /// RT-safe: enqueues `ptr` for destruction on the maintenance thread.
    /// Returns false only if the queue is full (caller should not leak if false in non-RT setup).
    template <typename T>
    bool retire(T* ptr) noexcept {
        if (ptr == nullptr) {
            return true;
        }
        GarbageItem item;
        item.ptr = static_cast<void*>(ptr);
        item.destroy = [](void* raw) noexcept { delete static_cast<T*>(raw); };
        return queue_.try_push(item);
    }

    /// Non-RT: drains the maintenance lane (only when the worker is stopped or from the worker).
    std::size_t drain() noexcept;

    /// Graph owner thread only: finalizes plugins after the audio callback gives them back.
    std::size_t drain_owner() noexcept;

    /// Non-RT: starts the background maintenance thread that drains the queue every ~15 ms.
    void start_maintenance_thread();

    /// Non-RT: stops the background maintenance thread and performs a final drain.
    void stop_maintenance_thread() noexcept;

    [[nodiscard]] std::size_t pending_count() const noexcept {
        return queue_.size_approx() + owner_queue_.size_approx();
    }
    [[nodiscard]] std::size_t total_destroyed() const noexcept {
        return total_destroyed_.load(std::memory_order_acquire);
    }

private:
    using Queue = core::SpscQueue<GarbageItem, kCapacity>;
    std::size_t drain_queue(Queue& queue) noexcept;
    Queue queue_;
    Queue owner_queue_;
    std::atomic<bool> running_{false};
    std::atomic<std::size_t> total_destroyed_{0};
    std::thread worker_;
};

} // namespace baccan::audio
