#pragma once

#include <cstdint>

/// Marks an audio-thread entry point for RealtimeSanitizer (preset `rtsan`, Clang >= 20): everything
/// it calls is checked for allocations, locks and blocking system calls. Without the mark the
/// sanitizer checks nothing. It goes after `noexcept`, on the declaration and the definition.
#if defined(__clang__)
#if __has_cpp_attribute(clang::nonblocking)
#define BACCAN_NONBLOCKING [[clang::nonblocking]]
#endif
#endif
#if !defined(BACCAN_NONBLOCKING)
#define BACCAN_NONBLOCKING
#endif

namespace baccan::audio {

/// Marks the calling thread as executing inside the real-time audio callback (SPEC §4.1).
void enter_rt_audio_scope() noexcept;
void leave_rt_audio_scope() noexcept;
[[nodiscard]] bool is_in_rt_audio_scope() noexcept;

/// Called by the global operator new/delete hook if an allocation or free happens in RT scope.
void record_rt_alloc_violation() noexcept;
[[nodiscard]] std::uint64_t rt_alloc_violations() noexcept;
void reset_rt_alloc_violations() noexcept;

/// RAII scope guard instantiated at the top of `AudioEngine::process_block()`.
class ScopedRtAudioGuard {
public:
    ScopedRtAudioGuard() noexcept { enter_rt_audio_scope(); }
    ScopedRtAudioGuard(const ScopedRtAudioGuard&) = delete;
    ScopedRtAudioGuard& operator=(const ScopedRtAudioGuard&) = delete;
    ScopedRtAudioGuard(ScopedRtAudioGuard&&) = delete;
    ScopedRtAudioGuard& operator=(ScopedRtAudioGuard&&) = delete;
    ~ScopedRtAudioGuard() noexcept { leave_rt_audio_scope(); }
};

} // namespace baccan::audio
