#include "core/tempo_map.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace baccan::core {

namespace {

constexpr double kInf = std::numeric_limits<double>::infinity();
constexpr double kFlat = 1e-9; // |slope| below this is treated as a constant tempo

double clamp_bpm(double bpm) noexcept {
    return std::clamp(bpm, kMinTempoBpm, kMaxTempoBpm);
}

} // namespace

void TempoMap::build(double base_bpm, std::vector<TempoPoint> points, std::uint8_t base_num,
                     std::uint8_t base_den, std::vector<SignaturePoint> signatures) {
    // ---- tempo -------------------------------------------------------------------------------
    std::erase_if(points, [](const TempoPoint& p) { return !(p.beat > 0.0) || !std::isfinite(p.beat); });
    std::ranges::stable_sort(points, {}, &TempoPoint::beat);
    // one point per beat (the last one wins)
    for (std::size_t i = 0; i + 1 < points.size();) {
        if (points[i].beat == points[i + 1].beat) {
            points.erase(points.begin() + static_cast<std::ptrdiff_t>(i));
        } else {
            ++i;
        }
    }
    for (TempoPoint& p : points) {
        p.bpm = clamp_bpm(p.bpm);
    }
    points_ = points;

    segs_.clear();
    std::vector<TempoPoint> all;
    all.push_back({0.0, clamp_bpm(base_bpm), false});
    all.insert(all.end(), points.begin(), points.end());
    // The base point may also ramp when the first point asks for it: a point's `ramp` describes the
    // move from itself to the next, so the base never ramps (it has no flag of its own).
    double sec = 0.0;
    for (std::size_t i = 0; i < all.size(); ++i) {
        Seg s;
        s.beat0 = all[i].beat;
        s.bpm0 = all[i].bpm;
        s.sec0 = sec;
        const bool last = i + 1 == all.size();
        s.beat1 = last ? kInf : all[i + 1].beat;
        s.bpm1 = (!last && all[i].ramp) ? all[i + 1].bpm : s.bpm0;
        s.slope = (!last && all[i].ramp) ? (s.bpm1 - s.bpm0) / (s.beat1 - s.beat0) : 0.0;
        segs_.push_back(s);
        if (!last) {
            sec += seconds_in(s, s.beat1);
        }
    }

    // ---- signatures --------------------------------------------------------------------------
    sig_segs_.clear();
    sigs_.clear();
    std::ranges::stable_sort(signatures, {}, &SignaturePoint::beat);
    const auto bpb = [](std::uint8_t n, std::uint8_t d) {
        return static_cast<double>(std::max<std::uint8_t>(1, n)) * 4.0 / static_cast<double>(std::max<std::uint8_t>(1, d));
    };
    SigSeg first;
    first.beat0 = 0.0;
    first.bar0 = 1.0;
    first.num = std::max<std::uint8_t>(1, base_num);
    first.den = std::max<std::uint8_t>(1, base_den);
    first.beats_per_bar = bpb(first.num, first.den);
    sig_segs_.push_back(first);
    for (const SignaturePoint& sp : signatures) {
        if (!(sp.beat > 0.0) || !std::isfinite(sp.beat)) {
            continue;
        }
        const SigSeg& prev = sig_segs_.back();
        // snap to the start of the bar that contains the requested beat
        const double bars = std::floor((sp.beat - prev.beat0) / prev.beats_per_bar + 1e-9);
        const double beat = prev.beat0 + bars * prev.beats_per_bar;
        if (beat <= prev.beat0 + 1e-9) {
            continue; // would replace the previous segment's start: ignore
        }
        SigSeg s;
        s.beat0 = beat;
        s.bar0 = prev.bar0 + bars;
        s.num = std::max<std::uint8_t>(1, sp.num);
        s.den = std::max<std::uint8_t>(1, sp.den);
        s.beats_per_bar = bpb(s.num, s.den);
        sig_segs_.push_back(s);
        sigs_.push_back({beat, s.num, s.den});
    }
}

double TempoMap::seconds_in(const Seg& s, double beat) const noexcept {
    const double x = beat - s.beat0;
    if (std::fabs(s.slope) < kFlat) {
        return x * 60.0 / s.bpm0;
    }
    const double bpm = s.bpm0 + s.slope * x;
    return (60.0 / s.slope) * std::log(bpm / s.bpm0);
}

std::size_t TempoMap::seg_for_beat(double beat) const noexcept {
    std::size_t lo = 0;
    std::size_t hi = segs_.size();
    while (hi - lo > 1) {
        const std::size_t mid = (lo + hi) / 2;
        if (beat >= segs_[mid].beat0) {
            lo = mid;
        } else {
            hi = mid;
        }
    }
    return lo;
}

double TempoMap::bpm_at(double beat) const noexcept {
    const Seg& s = segs_[seg_for_beat(std::max(0.0, beat))];
    return s.bpm0 + s.slope * (std::max(0.0, beat) - s.beat0);
}

double TempoMap::seconds_at(double beat) const noexcept {
    if (!(beat > 0.0)) {
        return beat * 60.0 / segs_.front().bpm0; // before 0 keeps the base tempo (negative beats)
    }
    const Seg& s = segs_[seg_for_beat(beat)];
    return s.sec0 + seconds_in(s, beat);
}

double TempoMap::beat_at_seconds(double seconds, std::size_t& hint) const noexcept {
    if (!(seconds > 0.0)) {
        return seconds * segs_.front().bpm0 / 60.0;
    }
    std::size_t i = std::min(hint, segs_.size() - 1);
    while (i > 0 && seconds < segs_[i].sec0) {
        --i;
    }
    while (i + 1 < segs_.size() && seconds >= segs_[i + 1].sec0) {
        ++i;
    }
    hint = i;
    const Seg& s = segs_[i];
    const double t = seconds - s.sec0;
    if (std::fabs(s.slope) < kFlat) {
        return s.beat0 + t * s.bpm0 / 60.0;
    }
    const double bpm = s.bpm0 * std::exp(s.slope * t / 60.0);
    return s.beat0 + (bpm - s.bpm0) / s.slope;
}

double TempoMap::beat_at_seconds(double seconds) const noexcept {
    std::size_t hint = 0;
    return beat_at_seconds(seconds, hint);
}

std::uint64_t TempoMap::samples_at(double beat, double sample_rate) const noexcept {
    if (!(beat > 0.0) || !(sample_rate > 0.0)) {
        return 0;
    }
    return static_cast<std::uint64_t>(std::llround(seconds_at(beat) * sample_rate));
}

double TempoMap::beat_at_samples(std::uint64_t samples, double sample_rate) const noexcept {
    if (!(sample_rate > 0.0)) {
        return 0.0;
    }
    return beat_at_seconds(static_cast<double>(samples) / sample_rate);
}

TempoMap::BarPosition TempoMap::bar_at(double beat) const noexcept {
    const double b = std::max(0.0, beat);
    std::size_t i = sig_segs_.size() - 1;
    while (i > 0 && b < sig_segs_[i].beat0) {
        --i;
    }
    const SigSeg& s = sig_segs_[i];
    const double bars = std::floor((b - s.beat0) / s.beats_per_bar + 1e-9);
    BarPosition pos;
    pos.bar = static_cast<int>(s.bar0 + bars);
    pos.beat_in_bar = std::max(0.0, b - (s.beat0 + bars * s.beats_per_bar));
    pos.beats_per_bar = s.beats_per_bar;
    pos.num = s.num;
    pos.den = s.den;
    return pos;
}

double TempoMap::beat_of_bar(int bar) const noexcept {
    std::size_t i = sig_segs_.size() - 1;
    while (i > 0 && static_cast<double>(bar) < sig_segs_[i].bar0) {
        --i;
    }
    const SigSeg& s = sig_segs_[i];
    return s.beat0 + (static_cast<double>(bar) - s.bar0) * s.beats_per_bar;
}

} // namespace baccan::core
