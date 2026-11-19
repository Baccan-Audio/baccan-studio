#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <mutex>
#include <vector>

namespace baccan::plugins {

/// Bitmask flags for POSIX file descriptor readiness (matches CLAP `clap_posix_fd_flags_t`).
inline constexpr std::uint32_t kPosixFdRead = 1U << 0U;
inline constexpr std::uint32_t kPosixFdWrite = 1U << 1U;
inline constexpr std::uint32_t kPosixFdError = 1U << 2U;

/// Main-thread event loop integrator for plugin POSIX file descriptors and timers
/// (`clap_host_posix_fd_support`, `clap_host_timer_support`, VST3 `Steinberg::Linux::IRunLoop`,
/// SPEC PL-5, Issue #47).
class PluginEventLoop {
public:
    using FdCallback = std::function<void(int fd, std::uint32_t flags)>;
    using TimerCallback = std::function<void(std::uint32_t timer_id)>;

    PluginEventLoop() = default;
    PluginEventLoop(const PluginEventLoop&) = delete;
    PluginEventLoop& operator=(const PluginEventLoop&) = delete;
    PluginEventLoop(PluginEventLoop&&) = delete;
    PluginEventLoop& operator=(PluginEventLoop&&) = delete;
    ~PluginEventLoop() = default;

    /// Global singleton used by hosted plugins on the main/UI thread.
    static PluginEventLoop& instance() noexcept;

    bool register_fd(int fd, std::uint32_t flags, FdCallback callback);
    bool modify_fd(int fd, std::uint32_t flags) noexcept;
    bool unregister_fd(int fd) noexcept;

    /// Registers a repeating timer with period `period_ms` (>= 1 ms). Writes the new ID to
    /// `timer_id_out` and returns true.
    bool register_timer(std::uint32_t period_ms, TimerCallback callback,
                        std::uint32_t& timer_id_out);
    bool unregister_timer(std::uint32_t timer_id) noexcept;

    /// Non-blocking poll of all registered POSIX FDs (`poll(..., 0)`) and expired timers.
    /// Returns the total number of FD and timer callbacks fired in this pass.
    std::size_t poll_once();

    [[nodiscard]] std::size_t registered_fd_count() const noexcept { return fds_.size(); }
    [[nodiscard]] std::size_t registered_timer_count() const noexcept { return timers_.size(); }

private:
    struct FdEntry {
        int fd = -1;
        std::uint32_t flags = 0;
        FdCallback callback;
    };

    struct TimerEntry {
        std::uint32_t id = 0;
        std::chrono::milliseconds period{10};
        std::chrono::steady_clock::time_point next_fire;
        TimerCallback callback;
    };

    std::mutex mutex_; ///< guards fds_ / timers_ / next_timer_id_ (callbacks run unlocked)
    std::uint32_t next_timer_id_ = 1;
    std::vector<FdEntry> fds_;
    std::vector<TimerEntry> timers_;
};

} // namespace baccan::plugins
