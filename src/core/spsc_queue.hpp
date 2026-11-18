#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <utility>

namespace baccan::core {

/// Wait-free, lock-free single-producer / single-consumer ring buffer (SPEC RT-5, RT-6, RT-7).
///
/// - `Capacity` must be a power of two >= 2. All `Capacity` slots are usable (monotonic indices).
/// - Zero heap allocations: storage is embedded in `std::array<T, Capacity>`.
/// - Producer and consumer state live on separate 64-byte cache lines to prevent false sharing.
/// - Safe for real-time audio callbacks (`noexcept` throughout when `T` assignment is `noexcept`).
template <typename T, std::size_t Capacity>
class SpscQueue {
    static_assert(Capacity >= 2 && (Capacity & (Capacity - 1)) == 0,
                  "SpscQueue Capacity must be a power of two >= 2");

public:
    static constexpr std::size_t kCapacity = Capacity;
    static constexpr std::size_t kMask = Capacity - 1;
    static constexpr std::size_t kCacheLineSize = 64;

    constexpr SpscQueue() noexcept = default;
    SpscQueue(const SpscQueue&) = delete;
    SpscQueue& operator=(const SpscQueue&) = delete;
    SpscQueue(SpscQueue&&) = delete;
    SpscQueue& operator=(SpscQueue&&) = delete;
    ~SpscQueue() = default;

    /// Producer thread only: attempts to enqueue `item` by copy. Returns false if full.
    bool try_push(const T& item) noexcept(std::is_nothrow_copy_assignable_v<T>) {
        const std::size_t write = write_pos_.load(std::memory_order_relaxed);
        if (write - cached_read_pos_ == kCapacity) {
            cached_read_pos_ = read_pos_.load(std::memory_order_acquire);
            if (write - cached_read_pos_ == kCapacity) {
                return false;
            }
        }
        buffer_[write & kMask] = item;
        write_pos_.store(write + 1, std::memory_order_release);
        return true;
    }

    /// Producer thread only: attempts to enqueue `item` by move. Returns false if full.
    bool try_push(T&& item) noexcept(std::is_nothrow_move_assignable_v<T>) {
        const std::size_t write = write_pos_.load(std::memory_order_relaxed);
        if (write - cached_read_pos_ == kCapacity) {
            cached_read_pos_ = read_pos_.load(std::memory_order_acquire);
            if (write - cached_read_pos_ == kCapacity) {
                return false;
            }
        }
        buffer_[write & kMask] = std::move(item);
        write_pos_.store(write + 1, std::memory_order_release);
        return true;
    }

    /// Consumer thread only: attempts to dequeue into `out`. Returns false if empty.
    bool try_pop(T& out) noexcept(std::is_nothrow_move_assignable_v<T>) {
        const std::size_t read = read_pos_.load(std::memory_order_relaxed);
        if (read == cached_write_pos_) {
            cached_write_pos_ = write_pos_.load(std::memory_order_acquire);
            if (read == cached_write_pos_) {
                return false;
            }
        }
        out = std::move(buffer_[read & kMask]);
        read_pos_.store(read + 1, std::memory_order_release);
        return true;
    }

    /// Approximate number of elements currently in the queue (safe to call from either thread).
    [[nodiscard]] std::size_t size_approx() const noexcept {
        const std::size_t write = write_pos_.load(std::memory_order_acquire);
        const std::size_t read = read_pos_.load(std::memory_order_acquire);
        return write >= read ? (write - read) : 0;
    }

    [[nodiscard]] bool empty() const noexcept { return size_approx() == 0; }

    [[nodiscard]] static constexpr std::size_t capacity() noexcept { return kCapacity; }

    /// Clears the queue. Only call when no concurrent push/pop is occurring.
    void reset() noexcept {
        write_pos_.store(0, std::memory_order_relaxed);
        read_pos_.store(0, std::memory_order_relaxed);
        cached_read_pos_ = 0;
        cached_write_pos_ = 0;
    }

private:
    alignas(kCacheLineSize) std::atomic<std::size_t> write_pos_{0};
    std::size_t cached_read_pos_{0};

    alignas(kCacheLineSize) std::atomic<std::size_t> read_pos_{0};
    std::size_t cached_write_pos_{0};

    alignas(kCacheLineSize) std::array<T, Capacity> buffer_{};
};

} // namespace baccan::core
