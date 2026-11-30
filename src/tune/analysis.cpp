#include "tune/analysis.hpp"

namespace baccan::tune {

AnalysisResult analyze(const float* mono, std::size_t frames, double sample_rate, const AnalysisSettings& settings,
                       const AnalysisHooks& hooks) {
    AnalysisResult result;
    result.sample_rate = sample_rate;
    if (sample_rate > 0.0) result.duration_s = static_cast<double>(frames) / sample_rate;
    hooks.report(0.0f);

    PitchTrackResult track = PitchTracker(settings.pitch).track(mono, frames, sample_rate, hooks);
    result.hop_seconds = track.hop_seconds;
    if (track.cancelled) {
        result.cancelled = true;
        return result;
    }
    result.frames = std::move(track.frames);
    if (hooks.cancelled()) {
        result.cancelled = true;
        result.frames.clear();
        return result;
    }
    result.notes = NoteSegmenter(settings.notes).segment(result.frames, result.hop_seconds);
    hooks.report(1.0f);
    return result;
}

AnalysisResult analyze_stereo(const float* left, const float* right, std::size_t frames, double sample_rate,
                              const AnalysisSettings& settings, const AnalysisHooks& hooks) {
    if (left == nullptr || right == nullptr || frames == 0) return analyze(nullptr, 0, sample_rate, settings, hooks);
    std::vector<float> mono(frames);
    for (std::size_t i = 0; i < frames; ++i) mono[i] = 0.5f * (left[i] + right[i]);
    return analyze(mono.data(), frames, sample_rate, settings, hooks);
}

std::vector<float> downmix_to_mono(const float* interleaved, std::size_t frames, int channels) {
    std::vector<float> mono;
    if (interleaved == nullptr || channels < 1 || frames == 0) return mono;
    mono.resize(frames);
    const std::size_t ch = static_cast<std::size_t>(channels);
    const float inv = 1.0f / static_cast<float>(channels);
    for (std::size_t i = 0; i < frames; ++i) {
        float acc = 0.0f;
        for (std::size_t c = 0; c < ch; ++c) acc += interleaved[i * ch + c];
        mono[i] = acc * inv;
    }
    return mono;
}

AnalysisResult analyze_interleaved(const float* interleaved, std::size_t frames, int channels, double sample_rate,
                                   const AnalysisSettings& settings, const AnalysisHooks& hooks) {
    if (channels == 1) return analyze(interleaved, frames, sample_rate, settings, hooks);
    const std::vector<float> mono = downmix_to_mono(interleaved, frames, channels);
    return analyze(mono.data(), mono.size(), sample_rate, settings, hooks);
}

} // namespace baccan::tune
