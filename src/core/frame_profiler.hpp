#pragma once

#include <chrono>
#include <string>
#include <string_view>
#include <vector>

namespace baccan::core {

/// Finds what makes a UI frame slow. The UI loop marks the parts of a frame (`ScopedSection`);
/// a frame longer than the threshold (50 ms) is written to stderr and kept in
/// `JobRegistry::global()` (shown by `baccan://activity`), with the parts that took the time.
///
/// UI thread only. Sections opened while no frame runs, or on another thread, record nothing.
class FrameProfiler {
public:
    static constexpr double kDefaultThresholdMs = 50.0;

    explicit FrameProfiler(double threshold_ms = kDefaultThresholdMs);
    ~FrameProfiler();
    FrameProfiler(const FrameProfiler&) = delete;
    FrameProfiler& operator=(const FrameProfiler&) = delete;

    /// Starts a frame (call after waiting for events: idle time is not the frame's).
    void begin_frame();
    /// Ends it; returns the report ("" when the frame was fast enough).
    std::string end_frame();

    /// The profiler of the frame running on this thread, or null.
    [[nodiscard]] static FrameProfiler* current() noexcept;

    /// Write slow frames to stderr (default true; the environment variable
    /// `BACCAN_SLOW_FRAME_MS` changes the threshold, 0 turns the logger off).
    void set_log_to_stderr(bool enabled) noexcept { log_ = enabled; }
    [[nodiscard]] double threshold_ms() const noexcept { return threshold_ms_; }

    /// Times a part of the frame. Nested parts are reported inside their parent ("panels > Timeline").
    class ScopedSection {
    public:
        explicit ScopedSection(std::string_view name);
        ~ScopedSection();
        ScopedSection(const ScopedSection&) = delete;
        ScopedSection& operator=(const ScopedSection&) = delete;

    private:
        FrameProfiler* profiler_ = nullptr;
        std::size_t index_ = 0;
    };

private:
    using Clock = std::chrono::steady_clock;
    struct Part {
        std::string name;
        int depth = 0;
        Clock::time_point start;
        double ms = 0.0;
    };

    double threshold_ms_;
    bool log_ = true;
    bool in_frame_ = false;
    int depth_ = 0;
    Clock::time_point frame_start_;
    std::vector<Part> parts_;
};

} // namespace baccan::core
