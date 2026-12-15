#include "tune/detection.hpp"

#include <algorithm>
#include <array>
#include <cmath>

namespace baccan::tune {

namespace {

constexpr std::array<DetectionRange, kDetectionFieldCount> kRanges{{
    {0.02F, 0.5F},   // min_note_seconds
    {0.005F, 4.0F},  // unvoiced_bias
    {-90.0F, -20.0F}, // min_level_db
    {20.0F, 300.0F}, // split_cents
    {10.0F, 290.0F}, // merge_cents
    {0.0F, 0.2F},    // edge_extend_seconds
    {3.0F, 40.0F},   // edge_level_db
}};

constexpr std::array<const char*, kDetectionFieldCount> kSlugs{
    "min_note_seconds", "unvoiced_bias", "min_level_db", "split_cents",
    "merge_cents",      "edge_extend_seconds", "edge_level_db",
};

float clamp_field(float v, int field) noexcept {
    const DetectionRange r = kRanges[static_cast<std::size_t>(field)];
    if (!std::isfinite(v)) return r.min;
    return std::clamp(v, r.min, r.max);
}

} // namespace

const char* detection_preset_name(DetectionPreset preset) noexcept {
    switch (preset) {
    case DetectionPreset::Strict: return "Strict";
    case DetectionPreset::Normal: return "Normal";
    case DetectionPreset::Sensitive: return "Sensitive";
    case DetectionPreset::Custom: return "Custom";
    }
    return "Normal";
}

const char* detection_preset_slug(DetectionPreset preset) noexcept {
    switch (preset) {
    case DetectionPreset::Strict: return "strict";
    case DetectionPreset::Normal: return "normal";
    case DetectionPreset::Sensitive: return "sensitive";
    case DetectionPreset::Custom: return "custom";
    }
    return "normal";
}

const char* detection_preset_help(DetectionPreset preset) noexcept {
    switch (preset) {
    case DetectionPreset::Strict:
        return "Only clear, sustained singing becomes a note. Fewer false notes on breaths and noise.";
    case DetectionPreset::Normal:
        return "The detection Baccan Tune has always used.";
    case DetectionPreset::Sensitive:
        return "Short, quiet and half-spoken words become notes too, and notes reach further into their "
               "consonants. May turn some noise into notes.";
    case DetectionPreset::Custom:
        return "Your own values (Advanced).";
    }
    return "";
}

std::optional<DetectionPreset> parse_detection_preset(std::string_view slug) noexcept {
    for (int i = 0; i < kDetectionPresetCount; ++i) {
        const auto p = static_cast<DetectionPreset>(i);
        if (slug == detection_preset_slug(p)) return p;
    }
    return std::nullopt;
}

DetectionRange detection_range(int field) noexcept {
    if (field < 0 || field >= kDetectionFieldCount) return {0.0F, 0.0F};
    return kRanges[static_cast<std::size_t>(field)];
}

const char* detection_field_slug(int field) noexcept {
    if (field < 0 || field >= kDetectionFieldCount) return "";
    return kSlugs[static_cast<std::size_t>(field)];
}

DetectionSettings clamp(DetectionSettings s) noexcept {
    s.min_note_seconds = clamp_field(s.min_note_seconds, 0);
    s.unvoiced_bias = clamp_field(s.unvoiced_bias, 1);
    s.min_level_db = clamp_field(s.min_level_db, 2);
    s.split_cents = clamp_field(s.split_cents, 3);
    s.merge_cents = clamp_field(s.merge_cents, 4);
    s.edge_extend_seconds = clamp_field(s.edge_extend_seconds, 5);
    s.edge_level_db = clamp_field(s.edge_level_db, 6);
    s.merge_cents = std::min(s.merge_cents, s.split_cents - 10.0F);
    return s;
}

DetectionSettings detection_preset(DetectionPreset preset) noexcept {
    DetectionSettings s;
    switch (preset) {
    case DetectionPreset::Strict:
        s.min_note_seconds = 0.1F;
        s.unvoiced_bias = 2.0F;
        s.min_level_db = -50.0F;
        s.edge_extend_seconds = 0.03F;
        break;
    case DetectionPreset::Sensitive:
        s.min_note_seconds = 0.03F;
        s.unvoiced_bias = 0.01F;
        s.min_level_db = -70.0F;
        s.edge_extend_seconds = 0.1F;
        s.edge_level_db = 24.0F;
        break;
    case DetectionPreset::Normal:
    case DetectionPreset::Custom:
        break;
    }
    return s;
}

DetectionPreset preset_of(const DetectionSettings& settings) noexcept {
    for (int i = 0; i < kDetectionPresetCount - 1; ++i) {
        const auto p = static_cast<DetectionPreset>(i);
        if (settings == detection_preset(p)) return p;
    }
    return DetectionPreset::Custom;
}

AnalysisSettings to_analysis_settings(const DetectionSettings& d) noexcept {
    AnalysisSettings a;
    a.pitch.unvoiced_bias = d.unvoiced_bias;
    a.pitch.min_level_db = d.min_level_db;
    a.notes.min_note_seconds = d.min_note_seconds;
    a.notes.split_cents = d.split_cents;
    a.notes.merge_cents = d.merge_cents;
    a.notes.edge_extend_seconds = d.edge_extend_seconds;
    a.notes.edge_level_db = d.edge_level_db;
    return a;
}

DetectionSettings detection_from(const AnalysisSettings& a) noexcept {
    DetectionSettings d;
    d.unvoiced_bias = a.pitch.unvoiced_bias;
    d.min_level_db = a.pitch.min_level_db;
    d.min_note_seconds = a.notes.min_note_seconds;
    d.split_cents = a.notes.split_cents;
    d.merge_cents = a.notes.merge_cents;
    d.edge_extend_seconds = a.notes.edge_extend_seconds;
    d.edge_level_db = a.notes.edge_level_db;
    return d;
}

std::vector<std::pair<double, double>> find_unpitched_regions(const std::vector<PitchFrame>& frames,
                                                              double hop_seconds, const std::vector<Note>& notes,
                                                              const DetectionSettings& settings) {
    std::vector<std::pair<double, double>> covered;
    covered.reserve(notes.size());
    for (const Note& n : notes) covered.emplace_back(n.start_s, n.end_s);
    return find_unpitched_regions(frames, hop_seconds, covered, settings);
}

std::vector<std::pair<double, double>> find_unpitched_regions(const std::vector<PitchFrame>& frames,
                                                              double hop_seconds,
                                                              const std::vector<std::pair<double, double>>& covered,
                                                              const DetectionSettings& settings) {
    std::vector<std::pair<double, double>> out;
    const std::size_t n = frames.size();
    if (n == 0 || !(hop_seconds > 0.0)) return out;

    // The loud parts of the recording: 95th percentile of the frame levels above -100 dBFS.
    std::vector<float> levels;
    levels.reserve(n);
    for (const PitchFrame& f : frames)
        if (f.rms_db > -100.0F) levels.push_back(f.rms_db);
    if (levels.empty()) return out;
    const std::size_t k = std::min(levels.size() - 1, levels.size() * 95 / 100);
    std::nth_element(levels.begin(), levels.begin() + static_cast<std::ptrdiff_t>(k), levels.end());
    const float loud = levels[k];
    const float gate = std::max(settings.min_level_db, loud - 45.0F);

    // Frames whose centre lies in a covered span.
    std::vector<char> is_covered(n, 0);
    for (const auto& [from, to] : covered) {
        const auto a = static_cast<std::ptrdiff_t>(std::ceil(from / hop_seconds - 1e-9));
        for (std::ptrdiff_t i = std::max<std::ptrdiff_t>(0, a);
             i < static_cast<std::ptrdiff_t>(n) && static_cast<double>(i) * hop_seconds < to - 1e-9; ++i)
            is_covered[static_cast<std::size_t>(i)] = 1;
    }

    const auto max_gap = static_cast<std::size_t>(std::lround(0.04 / hop_seconds));
    constexpr double kMinLength = 0.03;
    std::size_t i = 0;
    while (i < n) {
        if (is_covered[i] || frames[i].rms_db < gate) {
            ++i;
            continue;
        }
        std::size_t last = i; // last audible, uncovered frame of the run
        std::size_t j = i + 1;
        while (j < n && !is_covered[j]) {
            if (frames[j].rms_db >= gate) {
                last = j;
            } else if (j - last > max_gap) {
                break;
            }
            ++j;
        }
        double a = std::max(0.0, (static_cast<double>(i) - 0.5) * hop_seconds);
        double b = (static_cast<double>(last) + 0.5) * hop_seconds;
        // Never into a covered span; snap to a covered edge within a frame and a half.
        for (const auto& [from, to] : covered) {
            if (std::fabs(to - a) < 1.5 * hop_seconds) a = to;
            if (std::fabs(from - b) < 1.5 * hop_seconds) b = from;
        }
        for (const auto& [from, to] : covered) {
            if (from < a && to > a) a = to;
            if (from < b && to > b) b = from;
        }
        if (b - a >= kMinLength) out.emplace_back(a, b);
        i = j;
    }
    return out;
}

} // namespace baccan::tune
