#include "audio/graveyard.hpp"

#include <chrono>

namespace baccan::audio {

Graveyard::~Graveyard() {
    stop_maintenance_thread();
}

std::size_t Graveyard::drain() noexcept { return drain_queue(queue_); }

std::size_t Graveyard::drain_owner() noexcept { return drain_queue(owner_queue_); }

std::size_t Graveyard::drain_queue(Queue& queue) noexcept {
    std::size_t count = 0;
    GarbageItem item;
    while (queue.try_pop(item)) {
        if (item.ptr != nullptr && item.destroy != nullptr) {
            item.destroy(item.ptr);
            ++count;
        }
    }
    if (count > 0) {
        total_destroyed_.fetch_add(count, std::memory_order_release);
    }
    return count;
}

void Graveyard::start_maintenance_thread() {
    bool expected = false;
    if (!running_.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return;
    }
    worker_ = std::thread([this]() {
        while (running_.load(std::memory_order_acquire)) {
            drain();
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
        }
        drain();
    });
}

void Graveyard::stop_maintenance_thread() noexcept {
    running_.store(false, std::memory_order_release);
    if (worker_.joinable()) {
        worker_.join();
    }
    drain();
    drain_owner();
}

} // namespace baccan::audio
