#include "core/spsc_queue.hpp"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <cstdint>
#include <thread>

using baccan::core::SpscQueue;

TEST_CASE("SpscQueue basic push/pop and capacity boundaries", "[core][spsc]") {
    SpscQueue<int, 4> q;
    REQUIRE(q.empty());
    REQUIRE(q.capacity() == 4);
    REQUIRE(q.size_approx() == 0);

    int out = -1;
    REQUIRE_FALSE(q.try_pop(out));

    REQUIRE(q.try_push(10));
    REQUIRE(q.try_push(20));
    REQUIRE(q.try_push(30));
    REQUIRE(q.try_push(40));
    REQUIRE(q.size_approx() == 4);

    // Queue is at full capacity (4 items).
    REQUIRE_FALSE(q.try_push(50));

    REQUIRE(q.try_pop(out));
    REQUIRE(out == 10);
    REQUIRE(q.size_approx() == 3);

    // Wrap-around push after popping one slot.
    REQUIRE(q.try_push(50));
    REQUIRE_FALSE(q.try_push(60));

    REQUIRE(q.try_pop(out));
    REQUIRE(out == 20);
    REQUIRE(q.try_pop(out));
    REQUIRE(out == 30);
    REQUIRE(q.try_pop(out));
    REQUIRE(out == 40);
    REQUIRE(q.try_pop(out));
    REQUIRE(out == 50);
    REQUIRE(q.empty());
    REQUIRE_FALSE(q.try_pop(out));
}

TEST_CASE("SpscQueue concurrent producer and consumer preserve FIFO order", "[core][spsc]") {
    constexpr std::uint64_t kItemCount = 200'000;
    SpscQueue<std::uint64_t, 256> q;

    std::atomic<bool> start{false};
    std::atomic<bool> order_valid{true};
    std::atomic<std::uint64_t> popped_count{0};

    std::thread producer([&]() {
        while (!start.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }
        for (std::uint64_t i = 0; i < kItemCount; ++i) {
            while (!q.try_push(i)) {
                std::this_thread::yield();
            }
        }
    });

    std::thread consumer([&]() {
        while (!start.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }
        std::uint64_t expected = 0;
        while (expected < kItemCount) {
            std::uint64_t val = 0;
            if (q.try_pop(val)) {
                if (val != expected) {
                    order_valid.store(false, std::memory_order_relaxed);
                }
                ++expected;
            } else {
                std::this_thread::yield();
            }
        }
        popped_count.store(expected, std::memory_order_release);
    });

    start.store(true, std::memory_order_release);
    producer.join();
    consumer.join();

    REQUIRE(order_valid.load());
    REQUIRE(popped_count.load() == kItemCount);
    REQUIRE(q.empty());
}
