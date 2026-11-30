#include "core/frame_profiler.hpp"

#include "core/job_registry.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>

namespace baccan::core {

namespace {

thread_local FrameProfiler* t_current = nullptr;

/// Parts shorter than this are left out of the report (they do not explain a slow frame).
constexpr double kReportPartMs = 5.0;

} // namespace

FrameProfiler::FrameProfiler(double threshold_ms)
    : threshold_ms_(threshold_ms) {
    if (const char* env = std::getenv("BACCAN_SLOW_FRAME_MS"); env != nullptr && *env != '\0') {
        threshold_ms_ = std::atof(env);
    }
}

FrameProfiler::~FrameProfiler() {
    if (t_current == this) {
        t_current = nullptr;
    }
}

FrameProfiler* FrameProfiler::current() noexcept {
    return t_current;
}

void FrameProfiler::begin_frame() {
    in_frame_ = threshold_ms_ > 0.0;
    depth_ = 0;
    parts_.clear();
    frame_start_ = Clock::now();
    t_current = in_frame_ ? this : nullptr;
}

std::string FrameProfiler::end_frame() {
    if (!in_frame_) {
        return {};
    }
    in_frame_ = false;
    t_current = nullptr;
    const double total = std::chrono::duration<double, std::milli>(Clock::now() - frame_start_).count();
    if (total < threshold_ms_) {
        return {};
    }
    // The longest parts first, each with its parents ("panels > Timeline").
    std::vector<std::size_t> order(parts_.size());
    for (std::size_t i = 0; i < order.size(); ++i) {
        order[i] = i;
    }
    std::ranges::stable_sort(order, [this](std::size_t a, std::size_t b) { return parts_[a].ms > parts_[b].ms; });
    std::string report;
    std::size_t listed = 0;
    double accounted = 0.0;
    for (const Part& p : parts_) {
        accounted += p.depth == 0 ? p.ms : 0.0;
    }
    for (const std::size_t i : order) {
        const Part& p = parts_[i];
        if (p.ms < kReportPartMs || listed >= 6) {
            break;
        }
        std::string name = p.name;
        for (std::size_t j = i, depth = static_cast<std::size_t>(p.depth); depth > 0 && j-- > 0;) {
            if (parts_[j].depth == static_cast<int>(depth) - 1) {
                name = parts_[j].name + " > " + name;
                --depth;
            }
        }
        char ms[32];
        std::snprintf(ms, sizeof(ms), " %.1f ms", p.ms);
        report += (report.empty() ? "" : ", ") + name + ms;
        ++listed;
    }
    if (total - accounted >= kReportPartMs) {
        char other[48];
        std::snprintf(other, sizeof(other), "%sother %.1f ms", report.empty() ? "" : ", ", total - accounted);
        report += other;
    }
    if (report.empty()) {
        report = "no single part over 5 ms";
    }
    if (log_) {
        std::fprintf(stderr, "baccan: slow frame %.1f ms: %s\n", total, report.c_str());
    }
    JobRegistry::global().record_slow_frame(total, report);
    return report;
}

FrameProfiler::ScopedSection::ScopedSection(std::string_view name) {
    FrameProfiler* p = t_current;
    if (p == nullptr || !p->in_frame_) {
        return;
    }
    profiler_ = p;
    index_ = p->parts_.size();
    p->parts_.push_back({std::string(name), p->depth_, Clock::now(), 0.0});
    ++p->depth_;
}

FrameProfiler::ScopedSection::~ScopedSection() {
    if (profiler_ == nullptr || t_current != profiler_ || index_ >= profiler_->parts_.size()) {
        return;
    }
    Part& part = profiler_->parts_[index_];
    part.ms = std::chrono::duration<double, std::milli>(Clock::now() - part.start).count();
    --profiler_->depth_;
}

} // namespace baccan::core
