#include "core/audio_stretch.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <mutex>
#include <numbers>
#include <utility>
#include <vector>

namespace baccan::core {

namespace {

constexpr double kMinRate = 0.25;
constexpr double kMaxRate = 4.0;

bool is_unity(double rate) noexcept {
    return std::fabs(rate - 1.0) < 1e-4;
}

} // namespace

namespace {

/// A sudden rise in the input (a drum hit, a consonant) and where it belongs in the output.
struct Attack {
    long in = 0;  ///< input frame it starts at
    long out = 0; ///< output frame the warp puts it at
    double strength = 0.0;
};

/// Attacks of the summed channels: short hops whose high-passed energy jumps above the recent past,
/// at most one every 50 ms.
std::vector<Attack> find_attacks(const std::vector<float>& sum, std::uint32_t sample_rate) {
    const long hop = std::max<long>(32, static_cast<long>(sample_rate) / 375);
    const auto n = static_cast<long>(sum.size());
    const auto rise = [&sum](long i) {
        return std::fabs(static_cast<double>(sum[static_cast<std::size_t>(i)]) -
                         static_cast<double>(sum[static_cast<std::size_t>(i - 1)]));
    };
    std::vector<double> energy(static_cast<std::size_t>(n / hop) + 1U, 0.0);
    for (long i = 1; i < n; ++i) {
        energy[static_cast<std::size_t>(i / hop)] += rise(i) * rise(i);
    }
    const double floor = 1e-3 * *std::ranges::max_element(energy);
    std::vector<Attack> out;
    long last = -static_cast<long>(sample_rate);
    for (long j = 0; j < static_cast<long>(energy.size()); ++j) {
        double past = 0.0;
        long count = 0;
        for (long k = std::max<long>(0, j - 16); k < j - 1; ++k, ++count) {
            past += energy[static_cast<std::size_t>(k)];
        }
        past = count > 0 ? past / static_cast<double>(count) : 0.0;
        if (!(energy[static_cast<std::size_t>(j)] > 6.0 * past + floor) ||
            j * hop - last <= static_cast<long>(sample_rate) / 20) {
            continue;
        }
        const long from = std::max<long>(1, (j - 1) * hop);
        const long to = std::min(n, (j + 1) * hop);
        double steepest = 0.0;
        for (long i = from; i < to; ++i) {
            steepest = std::max(steepest, rise(i));
        }
        long at = from;
        while (at + 1 < to && !(rise(at) > 0.2 * steepest)) {
            ++at;
        }
        out.push_back({at, 0, energy[static_cast<std::size_t>(j)]});
        last = at;
    }
    return out;
}

/// WSOLA: ~46 ms Hann windows at 50 % overlap; each analysis segment is shifted within ±tolerance of
/// `nominal(k)` (the input frame output segment k should come from) to best continue the previously
/// copied segment (waveform similarity). Fills `out` (already sized); false when abandoned.
///
/// With `output_of` (input frame -> output frame) attacks are kept whole: the two segments over the
/// place an attack belongs copy it one to one, and no other segment may take it along, which would
/// move it, double it or fade it out.
template <typename Nominal>
bool wsola(const AudioClipBuffer& in, AudioClipBuffer& out, const Nominal& nominal_at,
           const std::function<bool(float)>& keep_going, const std::function<long(long)>& output_of = {}) {
    const std::size_t in_len = in.frame_count();
    const std::size_t out_len = out.frame_count();
    const std::size_t frame = std::clamp<std::size_t>(
        static_cast<std::size_t>(in.sample_rate) / 22U, 256U, 4096U) & ~std::size_t{1};
    const std::size_t hop_out = frame / 2U;
    const auto tolerance = static_cast<long>(frame / 4U);

    std::vector<float> window(frame);
    for (std::size_t i = 0; i < frame; ++i) {
        window[i] = 0.5F - 0.5F * static_cast<float>(std::cos(
                                     2.0 * std::numbers::pi * static_cast<double>(i) /
                                     static_cast<double>(frame)));
    }
    std::vector<float> norm(out_len, 0.0F);
    std::vector<float> sum(in_len); // the search compares the sum of the channels
    for (std::size_t i = 0; i < in_len; ++i) {
        sum[i] = in.samples_l[i] + in.samples_r[i];
    }
    const auto mono = [&sum, in_len](long i) -> float {
        if (i < 0 || static_cast<std::size_t>(i) >= in_len) {
            return 0.0F;
        }
        return sum[static_cast<std::size_t>(i)];
    };

    // The segments that carry an attack (-1: none); the stronger attack wins a segment.
    std::vector<Attack> attacks;
    std::vector<long> carries(output_of ? out_len / hop_out + 2U : 0U, -1);
    if (output_of) {
        attacks = find_attacks(sum, in.sample_rate);
        for (std::size_t a = 0; a < attacks.size(); ++a) {
            attacks[a].out = output_of(attacks[a].in);
            const long over = attacks[a].out / static_cast<long>(hop_out);
            for (long k = std::max<long>(0, over - 1); k <= over && k < static_cast<long>(carries.size()); ++k) {
                long& slot = carries[static_cast<std::size_t>(k)];
                if (slot < 0 || attacks[static_cast<std::size_t>(slot)].strength < attacks[a].strength) {
                    slot = static_cast<long>(a);
                }
            }
        }
    }
    const auto carried_at = [&](std::size_t k) -> long { // input start of a segment that carries one
        const Attack& a = attacks[static_cast<std::size_t>(carries[k])];
        return a.in + static_cast<long>(k * hop_out) - a.out;
    };
    const auto lead = static_cast<long>(in.sample_rate) / 500;  // 2 ms before an attack
    const auto tail = static_cast<long>(in.sample_rate) / 83;   // 12 ms from its start
    std::vector<std::pair<long, long>> barred; // input starts that would take an attack along

    long prev_in = 0; // where the previous segment started in the input
    for (std::size_t k = 0;; ++k) {
        const std::size_t out_pos = k * hop_out;
        if (out_pos >= out_len) {
            break;
        }
        if (keep_going && k % 32U == 0U &&
            !keep_going(static_cast<float>(out_pos) / static_cast<float>(out_len))) {
            return false;
        }
        long nominal = nominal_at(k, hop_out);
        const bool carrier = k < carries.size() && carries[k] >= 0;
        barred.clear();
        const auto is_barred = [&barred](long start) {
            return std::ranges::any_of(barred, [start](const auto& b) { return start > b.first && start < b.second; });
        };
        if (!carrier && !attacks.empty()) {
            const auto reach = static_cast<long>(frame);
            auto it = std::ranges::lower_bound(attacks, nominal - 3 * reach, {}, &Attack::in);
            for (; it != attacks.end() && it->in < nominal + 4 * reach; ++it) {
                barred.emplace_back(it->in - lead - reach, it->in + tail);
            }
            if (is_barred(nominal)) { // move to the nearest start that takes none along, if one is near
                long found = nominal;
                long distance = 2 * reach;
                for (const auto& b : barred) {
                    for (const long edge : {b.first, b.second}) {
                        if (edge >= 0 && std::labs(edge - nominal) < distance && !is_barred(edge)) {
                            found = edge;
                            distance = std::labs(edge - nominal);
                        }
                    }
                }
                if (found == nominal) {
                    barred.clear(); // attacks all around: as if there were none
                }
                nominal = found;
            }
        }
        long best = carrier ? carried_at(k) : nominal;
        if (k > 0 && !carrier) {
            // Natural continuation of the previous segment, compared on the overlap region.
            const long target = prev_in + static_cast<long>(hop_out);
            double best_score = -1e300;
            for (long d = -tolerance; d <= tolerance; d += 2) {
                const long cand = nominal + d;
                if (cand < 0 || is_barred(cand)) {
                    continue;
                }
                double score = 0.0;
                for (std::size_t j = 0; j < hop_out; j += 4) {
                    score += static_cast<double>(mono(target + static_cast<long>(j))) *
                             static_cast<double>(mono(cand + static_cast<long>(j)));
                }
                if (k + 1 < carries.size() && carries[k + 1] >= 0) {
                    // the next segment's place is fixed: join up with it too
                    const long next = carried_at(k + 1);
                    for (std::size_t j = 0; j < hop_out; j += 4) {
                        score += static_cast<double>(mono(next + static_cast<long>(j))) *
                                 static_cast<double>(mono(cand + static_cast<long>(hop_out + j)));
                    }
                }
                if (score > best_score) {
                    best_score = score;
                    best = cand;
                }
            }
        }
        prev_in = best;
        for (std::size_t j = 0; j < frame; ++j) {
            const std::size_t o = out_pos + j;
            const long i = best + static_cast<long>(j);
            if (o >= out_len) {
                break;
            }
            if (i < 0 || static_cast<std::size_t>(i) >= in_len) {
                continue;
            }
            const auto u = static_cast<std::size_t>(i);
            out.samples_l[o] += in.samples_l[u] * window[j];
            out.samples_r[o] += in.samples_r[u] * window[j];
            norm[o] += window[j];
        }
    }
    for (std::size_t o = 0; o < out_len; ++o) {
        if (norm[o] > 1e-3F) {
            out.samples_l[o] /= norm[o];
            out.samples_r[o] /= norm[o];
        }
    }
    return true;
}

std::shared_ptr<AudioClipBuffer> silent_buffer(std::uint32_t sample_rate, std::size_t frames) {
    auto out = std::make_shared<AudioClipBuffer>();
    out->sample_rate = sample_rate;
    out->samples_l.assign(frames, 0.0F);
    out->samples_r.assign(frames, 0.0F);
    return out;
}

} // namespace

std::shared_ptr<AudioClipBuffer> time_stretch(const AudioClipBuffer& in, double rate) {
    rate = std::clamp(rate, kMinRate, kMaxRate);
    const std::size_t in_len = in.frame_count();
    if (in_len == 0U) {
        return silent_buffer(in.sample_rate, 0U);
    }
    auto out = silent_buffer(in.sample_rate, static_cast<std::size_t>(static_cast<double>(in_len) / rate));
    const auto nominal = [rate](std::size_t k, std::size_t hop_out) {
        const double hop_in = static_cast<double>(hop_out) * rate;
        return static_cast<long>(std::llround(static_cast<double>(k) * hop_in));
    };
    (void)wsola(in, *out, nominal, {});
    return out;
}

std::shared_ptr<AudioClipBuffer> time_warp(const AudioClipBuffer& in, double output_seconds,
                                           const std::function<double(double)>& source_at_output,
                                           const std::function<bool(float)>& keep_going) {
    if (in.frame_count() == 0U || in.sample_rate == 0U || !(output_seconds > 0.0)) {
        return silent_buffer(in.sample_rate, 0U);
    }
    if (output_seconds > kMaxStretchedSeconds) {
        return nullptr;
    }
    const auto rate = static_cast<double>(in.sample_rate);
    auto out = silent_buffer(in.sample_rate, static_cast<std::size_t>(std::llround(output_seconds * rate)));
    const auto nominal = [&source_at_output, rate](std::size_t k, std::size_t hop_out) {
        const double at = static_cast<double>(k * hop_out) / rate;
        return static_cast<long>(std::llround(std::max(0.0, source_at_output(at)) * rate));
    };
    // Where an input frame lands: the warp the other way round (it increases, so bisect).
    const auto output_of = [&source_at_output, rate, output_seconds](long frame) {
        const double wanted = static_cast<double>(frame) / rate;
        double low = 0.0;
        double high = output_seconds;
        for (int i = 0; i < 48; ++i) {
            const double middle = 0.5 * (low + high);
            (source_at_output(middle) < wanted ? low : high) = middle;
        }
        return static_cast<long>(std::llround(high * rate));
    };
    return wsola(in, *out, nominal, keep_going, output_of) ? out : nullptr;
}

std::shared_ptr<const AudioClipBuffer> playable_audio_buffer(
    const std::shared_ptr<const AudioClipBuffer>& source, const std::string& cache_key,
    double rate, bool preserve_pitch) {
    if (source == nullptr || !preserve_pitch || is_unity(rate)) {
        return source;
    }
    static std::mutex mutex;
    static std::map<std::pair<std::string, long>, std::weak_ptr<const AudioClipBuffer>> cache;
    const std::pair<std::string, long> key{cache_key, std::lround(rate * 1e6)};
    {
        const std::scoped_lock lock(mutex);
        if (const auto it = cache.find(key); it != cache.end()) {
            if (auto alive = it->second.lock(); alive != nullptr) {
                return alive;
            }
        }
    }
    std::shared_ptr<const AudioClipBuffer> stretched = time_stretch(*source, rate);
    const std::scoped_lock lock(mutex);
    if (!cache_key.empty()) {
        cache[key] = stretched;
    }
    return stretched;
}

void prepare_clip_audio(ClipModel& clip, const std::shared_ptr<const AudioClipBuffer>& source) {
    clip.unstretched_audio = source;
    if (clip.follow_tempo) { // D-022: the stretch depends on the project tempo and is made elsewhere
        clip.playback_rate = 1.0;
        clip.audio_buffer = source;
        return;
    }
    clip.playback_rate = std::clamp(clip.playback_rate, kMinRate, kMaxRate);
    clip.audio_buffer =
        playable_audio_buffer(source, clip.audio_path, clip.playback_rate, clip.preserve_pitch);
}

ClipReadParams clip_read_params(const ClipModel& clip) noexcept {
    const double rate = std::clamp(clip.playback_rate, kMinRate, kMaxRate);
    if (is_unity(rate)) {
        return {1.0, clip.source_offset_beats};
    }
    if (clip.preserve_pitch) {
        return {1.0, clip.source_offset_beats / rate}; // buffer already time-stretched
    }
    return {rate, clip.source_offset_beats}; // varispeed
}

} // namespace baccan::core
