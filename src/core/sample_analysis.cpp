#include "core/sample_analysis.hpp"

#include "core/sampler_zones.hpp"
#include "tune/fft.hpp"
#include "tune/pitch_tracker.hpp"

#include <algorithm>
#include <cmath>
#include <complex>
#include <numbers>
#include <utility>

namespace baccan::core {
namespace {

std::vector<float> mono_of(const AudioClipBuffer& buffer, std::uint64_t from, std::uint64_t to) {
    std::vector<float> mono(static_cast<std::size_t>(to - from));
    for (std::uint64_t i = from; i < to; ++i) {
        mono[static_cast<std::size_t>(i - from)] = 0.5F * (buffer.samples_l[i] + buffer.samples_r[i]);
    }
    return mono;
}

struct Onset {
    std::size_t at = 0;
    float strength = 0.0F;
};

/// How strongly something starts at each hop, 0 .. 1: the larger of the spectral flux (new energy on a
/// log magnitude spectrum, which follows hats, snares and notes) and the rise of the low band (which
/// follows kicks: a handful of bins that the flux over all of them would drown). Empty when nothing
/// ever starts. `low_bins`: how many bins the low band spans.
std::vector<float> onset_strength(const std::vector<float>& mono, std::size_t window, std::size_t hop,
                                  std::size_t low_bins) {
    const tune::detail::Fft fft(window);
    std::vector<std::complex<double>> frame(window);
    std::vector<double> hann(window);
    for (std::size_t i = 0; i < window; ++i) {
        hann[i] = 0.5 - 0.5 * std::cos(2.0 * std::numbers::pi * static_cast<double>(i) / static_cast<double>(window));
    }
    // Frame k is centred on sample k * hop (silence outside the audio), so a hit at the very
    // beginning is seen too.
    const std::size_t frames = mono.size() / hop + 1;
    std::vector<float> flux(frames, 0.0F);
    std::vector<float> low(frames, 0.0F);
    std::vector<double> low_levels(frames, 0.0);
    std::vector<double> previous(window / 2 + 1, 0.0);
    // Magnitudes as of a 1024-point window, so that reduced rates read the same.
    const double scale = 1024.0 / static_cast<double>(window);
    for (std::size_t k = 0; k < frames; ++k) {
        const auto first = static_cast<long long>(k * hop) - static_cast<long long>(window / 2);
        for (std::size_t i = 0; i < window; ++i) {
            const long long at = first + static_cast<long long>(i);
            const double v = at >= 0 && at < static_cast<long long>(mono.size()) ? mono[static_cast<std::size_t>(at)] : 0.0;
            frame[i] = {v * hann[i], 0.0};
        }
        fft.forward(frame.data());
        double rise = 0.0;
        double low_energy = 0.0;
        for (std::size_t b = 0; b <= window / 2; ++b) {
            const double magnitude = std::abs(frame[b]) * scale;
            const double level = std::log1p(10.0 * magnitude);
            rise += std::max(0.0, level - previous[b]);
            previous[b] = level;
            if (b <= low_bins) {
                low_energy += magnitude * magnitude;
            }
        }
        flux[k] = static_cast<float>(rise);
        low_levels[k] = std::log1p(std::sqrt(low_energy));
        // A low tone shorter windows cannot hold ripples while it decays: only a level above all of
        // the last 16 frames (85 ms) is a new hit.
        double recent = 0.0;
        for (std::size_t j = k > 16 ? k - 16 : 0; j + 1 < k; ++j) {
            recent = std::max(recent, low_levels[j]);
        }
        if (low_levels[k] > recent) {
            low[k] = static_cast<float>(std::max(0.0, low_levels[k] - (k > 0 ? low_levels[k - 1] : 0.0)));
        }
    }
    const float top = *std::ranges::max_element(flux);
    if (top <= 1.0e-3F) {
        return {};
    }
    // The low band counts against a rise of at least 2 (about seven times the level), so that its
    // ripples in material without bass hits stay small.
    const float low_top = std::max(2.0F, *std::ranges::max_element(low));
    for (std::size_t k = 0; k < frames; ++k) {
        flux[k] = std::max(flux[k] / top, low[k] / low_top);
    }
    return flux;
}

/// The sample where the sound that peaks around `centre` starts: the steepest rise of the level in
/// short blocks, then back to the quiet before it.
std::size_t refine_onset(const std::vector<float>& mono, std::size_t centre, std::size_t reach) {
    constexpr std::size_t kStep = 32;
    const std::size_t lo = centre > reach ? centre - reach : 0;
    const std::size_t hi = std::min(mono.size(), centre + reach);
    if (hi <= lo + kStep) {
        return std::min(centre, mono.size() - 1);
    }
    std::vector<float> level;
    for (std::size_t at = lo; at < hi; at += kStep) {
        float peak = 0.0F;
        for (std::size_t i = at; i < std::min(hi, at + kStep); ++i) {
            peak = std::max(peak, std::fabs(mono[i]));
        }
        level.push_back(peak);
    }
    std::size_t best = 0;
    float best_rise = level[0] - (lo >= 1 ? std::fabs(mono[lo - 1]) : 0.0F);
    for (std::size_t b = 1; b < level.size(); ++b) {
        const float rise = level[b] - level[b - 1];
        if (rise > best_rise) {
            best_rise = rise;
            best = b;
        }
    }
    const float quiet = level[best] * 0.1F;
    while (best > 0 && level[best - 1] > quiet && level[best - 1] < level[best]) {
        --best;
    }
    std::size_t at = lo + best * kStep;
    // The first sample of that block that stands out, then the zero crossing just before it.
    const std::size_t block_end = std::min(hi, at + kStep);
    while (at + 1 < block_end && std::fabs(mono[at]) <= quiet) {
        ++at;
    }
    for (std::size_t back = 0; back < 3 * kStep && at > 0; ++back, --at) {
        if (std::fabs(mono[at - 1]) <= quiet * 0.2F || (mono[at - 1] < 0.0F) != (mono[at] < 0.0F)) {
            break;
        }
    }
    return at;
}

std::vector<Onset> find_onsets(const std::vector<float>& mono, double sample_rate, double sensitivity,
                               std::size_t min_gap) {
    // Long takes are searched at half or a quarter of their rate (same time steps, much faster); the
    // exact start of each hit is then found in the full-rate audio.
    const double seconds = static_cast<double>(mono.size()) / sample_rate;
    const std::size_t factor = seconds > 120.0 ? 4 : seconds > 20.0 ? 2 : 1;
    std::vector<float> reduced;
    if (factor > 1) {
        reduced.resize(mono.size() / factor);
        for (std::size_t i = 0; i < reduced.size(); ++i) {
            float sum = 0.0F;
            for (std::size_t k = 0; k < factor; ++k) {
                sum += mono[i * factor + k];
            }
            reduced[i] = sum / static_cast<float>(factor);
        }
    }
    constexpr std::size_t kWindow = 1024;
    constexpr std::size_t kHop = 256;
    const auto low_bins = static_cast<std::size_t>(250.0 * kWindow / sample_rate) + 1;
    const std::vector<float> flux =
        onset_strength(factor > 1 ? reduced : mono, kWindow / factor, kHop / factor, low_bins);
    std::vector<Onset> onsets;
    if (flux.empty()) {
        return onsets;
    }
    constexpr float top = 1.0F;
    const auto around = static_cast<std::ptrdiff_t>(std::max(1.0, 0.15 * sample_rate / kHop));
    const auto n = static_cast<std::ptrdiff_t>(flux.size());
    const double s = std::clamp(sensitivity, 0.0, 1.0);
    const auto floor = static_cast<float>((1.0 - s) * (1.0 - s) * 0.45 + 0.03) * top;
    for (std::ptrdiff_t k = 0; k < n; ++k) {
        const float value = flux[static_cast<std::size_t>(k)];
        bool peak = value >= floor;
        for (std::ptrdiff_t j = std::max<std::ptrdiff_t>(0, k - 4); peak && j <= std::min(n - 1, k + 4); ++j) {
            const float other = flux[static_cast<std::size_t>(j)];
            peak = j == k || (j < k ? value > other : value >= other);
        }
        if (!peak) {
            continue;
        }
        double sum = 0.0;
        std::ptrdiff_t count = 0;
        for (std::ptrdiff_t j = std::max<std::ptrdiff_t>(0, k - around); j <= std::min(n - 1, k + around); ++j) {
            sum += flux[static_cast<std::size_t>(j)];
            ++count;
        }
        if (value < static_cast<float>(sum / static_cast<double>(count)) * (1.0F + static_cast<float>(1.0 - s)) + floor * 0.5F) {
            continue;
        }
        const std::size_t at = refine_onset(mono, static_cast<std::size_t>(k) * kHop, kWindow / 2);
        if (!onsets.empty() && at < onsets.back().at + min_gap) {
            // One hit seen twice: keep where it began, unless the later sign is far stronger (a
            // ripple before the hit).
            if (value > onsets.back().strength * 2.0F) {
                onsets.back().at = at;
            }
            onsets.back().strength = std::max(onsets.back().strength, value);
            continue;
        }
        onsets.push_back({at, value});
    }
    return onsets;
}

} // namespace

std::optional<RootEstimate> detect_root_key(const AudioClipBuffer& buffer, std::uint64_t from, std::uint64_t to) {
    to = std::min<std::uint64_t>(to, buffer.frame_count());
    to = std::min(to, from + static_cast<std::uint64_t>(kRootDetectSeconds * buffer.sample_rate));
    if (from >= to || buffer.sample_rate == 0) {
        return std::nullopt;
    }
    const std::vector<float> mono = mono_of(buffer, from, to);
    tune::PitchTrackerSettings settings;
    settings.min_hz = 30.0F;
    settings.max_hz = 2100.0F;
    settings.min_level_db = -70.0F;
    const tune::PitchTrackResult track =
        tune::PitchTracker(settings).track(mono.data(), mono.size(), buffer.sample_rate);

    float loudest = -120.0F;
    for (const tune::PitchFrame& f : track.frames) {
        loudest = std::max(loudest, f.rms_db);
    }
    // Weighted median of the voiced frames: confident, loud frames count most.
    std::vector<std::pair<float, float>> votes; // (midi, weight)
    float total = 0.0F;
    std::size_t sounding = 0;
    for (const tune::PitchFrame& f : track.frames) {
        if (f.rms_db < loudest - 36.0F) {
            continue;
        }
        ++sounding;
        if (f.voiced && f.midi > 0.0F) {
            const float weight = f.voiced_prob * std::pow(10.0F, (f.rms_db - loudest) / 40.0F);
            votes.emplace_back(f.midi, weight);
            total += weight;
        }
    }
    if (votes.size() < 5 || total <= 0.0F || votes.size() * 3 < sounding) {
        return std::nullopt;
    }
    std::ranges::sort(votes);
    float seen = 0.0F;
    float median = votes.back().first;
    for (const auto& [midi, weight] : votes) {
        seen += weight;
        if (seen >= total * 0.5F) {
            median = midi;
            break;
        }
    }
    float agreeing = 0.0F;
    float centre = 0.0F;
    for (const auto& [midi, weight] : votes) {
        if (std::fabs(midi - median) <= 0.5F) {
            agreeing += weight;
            centre += midi * weight;
        }
    }
    if (agreeing < total * 0.6F) {
        return std::nullopt; // the pitch moves or jumps: no single root
    }
    const float midi = centre / agreeing;
    RootEstimate estimate;
    estimate.key = std::clamp(static_cast<int>(std::lround(midi)), 0, 127);
    estimate.cents = (midi - static_cast<float>(estimate.key)) * 100.0F;
    estimate.confidence = (agreeing / total) *
                          std::min(1.0F, static_cast<float>(votes.size()) / static_cast<float>(sounding));
    return estimate;
}

bool apply_detected_root(SampleSlotModel& zone) {
    if (zone.buffer == nullptr) {
        return false;
    }
    const ZonePoints points = resolve_zone_points(zone.zone, zone.buffer->frame_count());
    const auto root = detect_root_key(*zone.buffer, points.start, points.end);
    if (!root.has_value()) {
        return false;
    }
    zone.zone.root_key = static_cast<std::uint8_t>(root->key);
    zone.zone.tune_cents = 0.0F - std::round(root->cents); // never "-0"
    return true;
}

const char* slice_method_slug(SliceMethod method) noexcept {
    switch (method) {
    case SliceMethod::Transients: return "transients";
    case SliceMethod::Beats: return "beats";
    case SliceMethod::Equal: return "equal";
    }
    return "";
}

std::optional<SliceMethod> parse_slice_method(std::string_view slug) noexcept {
    for (const SliceMethod m : {SliceMethod::Transients, SliceMethod::Beats, SliceMethod::Equal}) {
        if (slug == slice_method_slug(m)) {
            return m;
        }
    }
    return std::nullopt;
}

std::vector<std::uint64_t> find_slices(const AudioClipBuffer& buffer, std::uint64_t from, std::uint64_t to,
                                       const SliceOptions& options, std::size_t max_slices) {
    to = std::min<std::uint64_t>(to, buffer.frame_count());
    if (from >= to || max_slices == 0 || buffer.sample_rate == 0) {
        return {};
    }
    const double rate = buffer.sample_rate;
    const std::uint64_t length = to - from;
    const auto shortest = static_cast<std::uint64_t>(std::max(1.0, std::max(1.0, options.min_ms) * 0.001 * rate));
    std::vector<std::uint64_t> starts{from};
    switch (options.method) {
    case SliceMethod::Beats: {
        if (!(options.bpm > 0.0) || !(options.beats_per_slice > 0.0)) {
            return {};
        }
        const double step = std::max(static_cast<double>(shortest), 60.0 / options.bpm * options.beats_per_slice * rate);
        // A last piece much shorter than a step belongs to the slice before it.
        for (std::size_t i = 1; starts.size() < max_slices; ++i) {
            const auto at = static_cast<std::uint64_t>(std::llround(static_cast<double>(i) * step));
            if (static_cast<double>(at) > static_cast<double>(length) - step * 0.25) {
                break;
            }
            starts.push_back(from + at);
        }
        break;
    }
    case SliceMethod::Equal: {
        const auto count = std::min<std::uint64_t>(
            {static_cast<std::uint64_t>(std::max(1, options.count)), static_cast<std::uint64_t>(max_slices), length});
        for (std::uint64_t i = 1; i < count; ++i) {
            starts.push_back(from + length * i / count);
        }
        break;
    }
    case SliceMethod::Transients: {
        std::vector<Onset> onsets = find_onsets(mono_of(buffer, from, to), rate, options.sensitivity,
                                                static_cast<std::size_t>(shortest));
        std::erase_if(onsets, [&](const Onset& o) { return o.at < shortest || o.at + shortest > length; });
        if (onsets.size() + 1 > max_slices) {
            std::ranges::sort(onsets, std::greater<>{}, &Onset::strength);
            onsets.resize(max_slices - 1);
            std::ranges::sort(onsets, {}, &Onset::at);
        }
        for (const Onset& o : onsets) {
            starts.push_back(from + o.at);
        }
        break;
    }
    }
    return starts;
}

std::vector<SampleSlotModel> make_slice_zones(const SampleSlotModel& source,
                                              const std::vector<std::uint64_t>& starts, std::uint64_t end,
                                              const SliceZoneOptions& options) {
    std::vector<SampleSlotModel> zones;
    if (source.buffer == nullptr) {
        return zones;
    }
    const std::uint64_t frames = source.buffer->frame_count();
    end = end == 0 ? frames : std::min(end, frames);
    const int base = std::clamp(options.base_key, 0, 127);
    for (std::size_t i = 0; i < starts.size() && base + static_cast<int>(i) <= 127; ++i) {
        const std::uint64_t slice_end = i + 1 < starts.size() ? std::min(starts[i + 1], end) : end;
        if (starts[i] >= slice_end) {
            continue;
        }
        SampleSlotModel zone = source;
        zone.slot = kNewZone;
        const auto key = static_cast<std::uint8_t>(base + static_cast<int>(i));
        SampleZone& z = zone.zone;
        z.key_low = z.key_high = z.root_key = key;
        z.velocity_low = 1;
        z.velocity_high = 127;
        z.start = starts[i];
        z.end = slice_end >= frames ? 0 : slice_end;
        z.loop = ZoneLoop::Off;
        z.loop_start = 0;
        z.loop_end = 0;
        z.crossfade_ms = 0.0F;
        z.reverse = false;
        z.one_shot = options.one_shot;
        z.choke_group = options.cut_self ? 1 : 0;
        z.rr_group = 0;
        sanitize_zone(z, frames);
        zones.push_back(std::move(zone));
    }
    return zones;
}

SamplerMidiClip make_slice_clip(const std::vector<SampleSlotModel>& zones, double source_bpm, double start_beat,
                                const std::string& name) {
    SamplerMidiClip clip;
    clip.name = name;
    clip.start_beat = std::max(0.0, start_beat);
    if (zones.empty() || zones.front().buffer == nullptr || !(source_bpm > 0.0)) {
        return clip;
    }
    const double beats_per_frame = source_bpm / 60.0 / zones.front().buffer->sample_rate;
    const std::uint64_t origin = zones.front().zone.start;
    double length = 0.0;
    for (const SampleSlotModel& zone : zones) {
        const ZonePoints p = resolve_zone_points(zone.zone, zone.buffer->frame_count());
        MidiNote note;
        note.pitch = zone.zone.root_key;
        note.velocity = 127; // the slices at their recorded level, whatever the velocity setting
        note.start_beat = static_cast<double>(p.start - origin) * beats_per_frame;
        note.length_beats = std::max(1.0 / 64.0, static_cast<double>(p.end - p.start) * beats_per_frame);
        length = std::max(length, note.start_beat + note.length_beats);
        clip.notes.push_back(note);
    }
    // A loop that ends a hair off a beat is meant to end on it.
    const double nearest = std::round(length);
    clip.length_beats = std::fabs(length - nearest) < 0.05 && nearest > 0.0 ? nearest : std::ceil(length * 4.0) / 4.0;
    return clip;
}

} // namespace baccan::core
