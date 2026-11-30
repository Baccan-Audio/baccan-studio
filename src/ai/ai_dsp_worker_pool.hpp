#pragma once

#include "audio/audio_graph.hpp"
#include "core/project_model.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace baccan::ai {

/// Output of 3-band heuristic stem separation (`separate_audio_stems`, M11 AI Layer 2).
struct StemSeparationResult {
    std::shared_ptr<core::AudioClipBuffer> bass;
    std::shared_ptr<core::AudioClipBuffer> mid_harmonic;
    std::shared_ptr<core::AudioClipBuffer> high_percussive;
};

/// Proposed gain and optional 3-band EQ adjustment for a single Source Track (`compute_auto_mix_plan`).
struct AutoMixStripAdjustment {
    std::uint32_t track_id = 0;
    std::string track_name;
    float measured_lufs = -70.0F;
    float old_gain_db = 0.0F;
    float new_gain_db = 0.0F;
    bool apply_eq = false;
    /// Gain changes for the equalizer's low and high shelves, in dB; a band left empty is not
    /// touched (the track's own setting stays).
    std::optional<float> eq_low_db;
    std::optional<float> eq_high_db;
};

/// Whole-mix gain-staging and spectral balance recommendation across Source Tracks.
struct AutoMixPlan {
    float target_lufs = -14.0F;
    std::vector<AutoMixStripAdjustment> adjustments;
};

/// Non-RT DSP analysis toolkit (M11): synchronous, model-free helpers behind the MCP tools
/// `ai_audio_to_midi`, `ai_separate_stems` and `ai_auto_mix`. Cheap enough to run inside a request;
/// they never touch the real-time audio thread.
class AiDspWorkerPool {
public:
    AiDspWorkerPool() = delete;

    /// Monophonic YIN pitch tracker converting a stereo `AudioClipBuffer` to `MidiNote` events.
    [[nodiscard]] static std::vector<core::MidiNote>
    analyze_audio_to_midi(const core::AudioClipBuffer& buffer, double bpm,
                          double min_note_beats = 0.125);

    /// Splits a stereo `AudioClipBuffer` into `bass` (< 250 Hz), `mid_harmonic` (residual), and
    /// `high_percussive` (> 3500 Hz + subtle transient emphasis) such that their sum equals input.
    [[nodiscard]] static StemSeparationResult
    separate_audio_stems(const core::AudioClipBuffer& buffer);

    /// Computes per-track gain-staging and optional 3-band EQ suggestions toward `target_lufs`.
    [[nodiscard]] static AutoMixPlan compute_auto_mix_plan(const core::ProjectModel& model,
                                                             const audio::AudioGraph& graph,
                                                             float target_lufs = -14.0F,
                                                             bool suggest_eq = true);
};

} // namespace baccan::ai
