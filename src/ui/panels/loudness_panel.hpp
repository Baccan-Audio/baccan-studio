#pragma once

#include "audio/audio_engine.hpp"
#include "ui/panel.hpp"

#include <array>
#include <chrono>
#include <deque>

namespace baccan::ui {

/// Loudness (momentary / short-term / integrated LUFS, range, true peak) and spectrum of the
/// Master output (M24). The numbers come from `audio::MasterAnalysis`, pumped once per frame.
class LoudnessPanel final : public Panel {
public:
    explicit LoudnessPanel(audio::AudioEngine& engine) noexcept : engine_(engine) {}

    [[nodiscard]] const char* id() const override { return "loudness"; }
    [[nodiscard]] const char* title() const override { return "Loudness"; }
    [[nodiscard]] ImVec2 default_detached_size() const override { return {560.0F, 420.0F}; }
    void draw() override;

private:
    audio::AudioEngine& engine_;
    bool reset_on_play_ = true;
    bool was_playing_ = false;
    std::deque<std::pair<float, float>> history_; ///< (momentary, short-term) every ~100 ms
    std::chrono::steady_clock::time_point last_sample_{};
    std::array<float, audio::MasterAnalysis::kBands> shown_{}; ///< smoothed spectrum, dBFS
};

} // namespace baccan::ui
