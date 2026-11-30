#pragma once

#include "audio/rt_alloc_guard.hpp"

#include <thread>

namespace baccan::plugins {

/// Initialized while the program starts, before any other thread exists.
inline const std::thread::id kMainThreadId = std::this_thread::get_id();

/// True where a plugin's main-thread-only functions (VST3 edit controller, CLAP `on_main_thread`)
/// may be called: on the main thread and not while it renders audio (offline export).
[[nodiscard]] inline bool on_main_thread_outside_audio() noexcept {
    return std::this_thread::get_id() == kMainThreadId && !audio::is_in_rt_audio_scope();
}

} // namespace baccan::plugins
