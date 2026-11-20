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

std::shared_ptr<AudioClipBuffer> time_stretch(const AudioClipBuffer& in, double rate) {
    rate = std::clamp(rate, kMinRate, kMaxRate);
    const std::size_t in_len = in.frame_count();
    auto out = std::make_shared<AudioClipBuffer>();
    out->sample_rate = in.sample_rate;
    if (in_len == 0U) {
        return out;
    }
    const auto out_len = static_cast<std::size_t>(static_cast<double>(in_len) / rate);
    out->samples_l.assign(out_len, 0.0F);
    out->samples_r.assign(out_len, 0.0F);

    // WSOLA: ~46 ms Hann windows at 50 % overlap; each analysis segment is shifted within
    // ±tolerance to best continue the previously copied segment (waveform similarity).
    const std::size_t frame = std::clamp<std::size_t>(
        static_cast<std::size_t>(in.sample_rate) / 22U, 256U, 4096U) & ~std::size_t{1};
    const std::size_t hop_out = frame / 2U;
    const auto tolerance = static_cast<long>(frame / 4U);
    const double hop_in = static_cast<double>(hop_out) * rate;

    std::vector<float> window(frame);
    for (std::size_t i = 0; i < frame; ++i) {
        window[i] = 0.5F - 0.5F * static_cast<float>(std::cos(
                                     2.0 * std::numbers::pi * static_cast<double>(i) /
                                     static_cast<double>(frame)));
    }
    std::vector<float> norm(out_len, 0.0F);
    const auto mono = [&in, in_len](long i) -> float {
        if (i < 0 || static_cast<std::size_t>(i) >= in_len) {
            return 0.0F;
        }
        const auto u = static_cast<std::size_t>(i);
        return in.samples_l[u] + in.samples_r[u];
    };

    long prev_in = 0; // where the previous segment started in the input
    for (std::size_t k = 0;; ++k) {
        const std::size_t out_pos = k * hop_out;
        if (out_pos >= out_len) {
            break;
        }
        const auto nominal = static_cast<long>(std::llround(static_cast<double>(k) * hop_in));
        long best = nominal;
        if (k > 0) {
            // Natural continuation of the previous segment, compared on the overlap region.
            const long target = prev_in + static_cast<long>(hop_out);
            double best_score = -1e300;
            for (long d = -tolerance; d <= tolerance; d += 2) {
                const long cand = nominal + d;
                if (cand < 0) {
                    continue;
                }
                double score = 0.0;
                for (std::size_t j = 0; j < hop_out; j += 4) {
                    score += static_cast<double>(mono(target + static_cast<long>(j))) *
                             static_cast<double>(mono(cand + static_cast<long>(j)));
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
            out->samples_l[o] += in.samples_l[u] * window[j];
            out->samples_r[o] += in.samples_r[u] * window[j];
            norm[o] += window[j];
        }
    }
    for (std::size_t o = 0; o < out_len; ++o) {
        if (norm[o] > 1e-3F) {
            out->samples_l[o] /= norm[o];
            out->samples_r[o] /= norm[o];
        }
    }
    return out;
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
