#include "plugins/plugin_event_loop.hpp"

#include <poll.h>

#include <algorithm>
#include <mutex>
#include <utility>

namespace baccan::plugins {

PluginEventLoop& PluginEventLoop::instance() noexcept {
    static PluginEventLoop loop;
    return loop;
}

bool PluginEventLoop::register_fd(int fd, std::uint32_t flags, FdCallback callback) {
    if (fd < 0 || !callback) {
        return false;
    }
    const std::scoped_lock lock(mutex_);
    for (const FdEntry& e : fds_) {
        if (e.fd == fd) {
            return false;
        }
    }
    fds_.push_back(FdEntry{fd, flags, std::move(callback)});
    return true;
}

bool PluginEventLoop::modify_fd(int fd, std::uint32_t flags) noexcept {
    const std::scoped_lock lock(mutex_);
    for (FdEntry& e : fds_) {
        if (e.fd == fd) {
            e.flags = flags;
            return true;
        }
    }
    return false;
}

bool PluginEventLoop::unregister_fd(int fd) noexcept {
    const std::scoped_lock lock(mutex_);
    const auto erased =
        std::erase_if(fds_, [fd](const FdEntry& e) { return e.fd == fd; });
    return erased > 0;
}

bool PluginEventLoop::register_timer(std::uint32_t period_ms, TimerCallback callback,
                                     std::uint32_t& timer_id_out) {
    if (!callback) {
        return false;
    }
    const std::uint32_t clamped_ms = std::max(1U, period_ms);
    const std::scoped_lock lock(mutex_);
    const std::uint32_t id = next_timer_id_++;
    const auto period = std::chrono::milliseconds(clamped_ms);
    timers_.push_back(TimerEntry{
        id,
        period,
        std::chrono::steady_clock::now() + period,
        std::move(callback),
    });
    timer_id_out = id;
    return true;
}

bool PluginEventLoop::unregister_timer(std::uint32_t timer_id) noexcept {
    const std::scoped_lock lock(mutex_);
    const auto erased =
        std::erase_if(timers_, [timer_id](const TimerEntry& t) { return t.id == timer_id; });
    return erased > 0;
}

std::size_t PluginEventLoop::poll_once() {
    std::size_t fired = 0;

    // Plugins may (un)register handlers from loader threads (async VST3 instantiation, M15):
    // work on snapshots taken under the lock and invoke callbacks without holding it.
    std::vector<FdEntry> fds;
    {
        const std::scoped_lock lock(mutex_);
        fds = fds_;
    }

    // 1. Poll POSIX FDs with 0 ms timeout (non-blocking).
    if (!fds.empty()) {
        std::vector<pollfd> pfds;
        pfds.reserve(fds.size());
        for (const FdEntry& e : fds) {
            short events = 0;
            if ((e.flags & kPosixFdRead) != 0) {
                events = static_cast<short>(events | POLLIN);
            }
            if ((e.flags & kPosixFdWrite) != 0) {
                events = static_cast<short>(events | POLLOUT);
            }
            pfds.push_back(pollfd{e.fd, events, 0});
        }

        if (::poll(pfds.data(), static_cast<nfds_t>(pfds.size()), 0) > 0) {
            // Snapshot ready callbacks in case a callback modifies `fds_`.
            struct ReadyFd {
                int fd;
                std::uint32_t revents;
                FdCallback cb;
            };
            std::vector<ReadyFd> ready;
            for (std::size_t i = 0; i < pfds.size() && i < fds.size(); ++i) {
                if (pfds[i].revents == 0) {
                    continue;
                }
                std::uint32_t out_flags = 0;
                if ((pfds[i].revents & POLLIN) != 0) {
                    out_flags |= kPosixFdRead;
                }
                if ((pfds[i].revents & POLLOUT) != 0) {
                    out_flags |= kPosixFdWrite;
                }
                if ((pfds[i].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
                    out_flags |= kPosixFdError;
                }
                if (out_flags != 0 && fds[i].callback) {
                    ready.push_back(ReadyFd{fds[i].fd, out_flags, fds[i].callback});
                }
            }
            for (const ReadyFd& r : ready) {
                r.cb(r.fd, r.revents);
                ++fired;
            }
        }
    }

    // 2. Fire expired timers.
    {
        const auto now = std::chrono::steady_clock::now();
        struct ReadyTimer {
            std::uint32_t id;
            TimerCallback cb;
        };
        std::vector<ReadyTimer> ready;
        {
            const std::scoped_lock lock(mutex_);
            for (TimerEntry& t : timers_) {
                if (now >= t.next_fire) {
                    t.next_fire = now + t.period;
                    if (t.callback) {
                        ready.push_back(ReadyTimer{t.id, t.callback});
                    }
                }
            }
        }
        for (const ReadyTimer& rt : ready) {
            rt.cb(rt.id);
            ++fired;
        }
    }

    return fired;
}

} // namespace baccan::plugins
