#include "audio/rt_alloc_guard.hpp"

#include <atomic>
#include <cstdlib>
#include <new>

namespace baccan::audio {

namespace {

thread_local int g_rt_scope_depth = 0;
std::atomic<std::uint64_t> g_rt_violations{0};

} // namespace

void enter_rt_audio_scope() noexcept {
    ++g_rt_scope_depth;
}

void leave_rt_audio_scope() noexcept {
    --g_rt_scope_depth;
}

bool is_in_rt_audio_scope() noexcept {
    return g_rt_scope_depth > 0;
}

void record_rt_alloc_violation() noexcept {
    g_rt_violations.fetch_add(1, std::memory_order_relaxed);
}

std::uint64_t rt_alloc_violations() noexcept {
    return g_rt_violations.load(std::memory_order_relaxed);
}

void reset_rt_alloc_violations() noexcept {
    g_rt_violations.store(0, std::memory_order_relaxed);
}

} // namespace baccan::audio

// Global allocation hooks to verify RT-1 (zero heap activity inside AudioEngine::process_block).
// Disabled when compiled under AddressSanitizer or RealtimeSanitizer, which provide their own
// interceptors.
#if defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(realtime_sanitizer) ||                       \
    __has_feature(thread_sanitizer)
#define BACCAN_SANITIZER_ACTIVE 1
#endif
#endif
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define BACCAN_SANITIZER_ACTIVE 1
#endif

#if !defined(BACCAN_SANITIZER_ACTIVE)

void* operator new(std::size_t size) {
    if (baccan::audio::is_in_rt_audio_scope()) {
        baccan::audio::record_rt_alloc_violation();
    }
    // NOLINTNEXTLINE(misc-const-correctness)
    if (void* ptr = std::malloc(size == 0 ? 1 : size); ptr != nullptr) {
        return ptr;
    }
    std::abort();
}

void* operator new[](std::size_t size) {
    if (baccan::audio::is_in_rt_audio_scope()) {
        baccan::audio::record_rt_alloc_violation();
    }
    // NOLINTNEXTLINE(misc-const-correctness)
    if (void* ptr = std::malloc(size == 0 ? 1 : size); ptr != nullptr) {
        return ptr;
    }
    std::abort();
}

void operator delete(void* ptr) noexcept {
    if (ptr != nullptr && baccan::audio::is_in_rt_audio_scope()) {
        baccan::audio::record_rt_alloc_violation();
    }
    std::free(ptr);
}

void operator delete[](void* ptr) noexcept {
    if (ptr != nullptr && baccan::audio::is_in_rt_audio_scope()) {
        baccan::audio::record_rt_alloc_violation();
    }
    std::free(ptr);
}

void operator delete(void* ptr, std::size_t /*size*/) noexcept {
    if (ptr != nullptr && baccan::audio::is_in_rt_audio_scope()) {
        baccan::audio::record_rt_alloc_violation();
    }
    std::free(ptr);
}

void operator delete[](void* ptr, std::size_t /*size*/) noexcept {
    if (ptr != nullptr && baccan::audio::is_in_rt_audio_scope()) {
        baccan::audio::record_rt_alloc_violation();
    }
    std::free(ptr);
}

#endif
