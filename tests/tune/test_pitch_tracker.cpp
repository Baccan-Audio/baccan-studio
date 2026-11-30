#include "accuracy.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cmath>

using namespace baccan::tune;
using namespace baccan::tune::testing;

namespace {
constexpr double kRates[] = {44100.0, 48000.0, 96000.0};
}

TEST_CASE("pitch tracker: pure sines are within 1 cent over the whole range and all sample rates", "[tune]") {
    for (double sr : kRates)
        for (double hz : {55.0, 110.0, 220.0, 261.63, 440.0, 880.0, 1318.51, 1568.0}) {
            CAPTURE(sr, hz);
            const auto x = tone(sr, 1.0, hz);
            const AnalysisResult r = analyze(x.data(), x.size(), sr);
            const FrameStat s = frame_error(r, [hz](double) { return hz; }, 0.1, 0.9);
            CHECK(s.voiced_fraction == 1.0);
            CHECK(s.max_abs < 1.0);
        }
}

TEST_CASE("pitch tracker: harmonic tones are within 3 cents", "[tune]") {
    for (double sr : kRates)
        for (double hz : {82.41, 196.0, 440.0, 987.77}) {
            CAPTURE(sr, hz);
            const auto x = tone(sr, 1.0, hz, {1.0, 0.5, 0.33, 0.25, 0.2, 0.16});
            const AnalysisResult r = analyze(x.data(), x.size(), sr);
            const FrameStat s = frame_error(r, [hz](double) { return hz; }, 0.1, 0.9);
            CHECK(s.voiced_fraction == 1.0);
            CHECK(s.max_abs < 3.0);
        }
}

TEST_CASE("pitch tracker: a strong 2nd harmonic does not cause octave errors", "[tune]") {
    for (double hz : {110.0, 220.0, 330.0, 523.25})
        for (double h2 : {2.0, 4.0}) {
            CAPTURE(hz, h2);
            const auto x = tone(48000.0, 1.0, hz, {1.0, h2, 0.5}, 0.2);
            const AnalysisResult r = analyze(x.data(), x.size(), 48000.0);
            const FrameStat s = frame_error(r, [hz](double) { return hz; }, 0.1, 0.9);
            CHECK(s.voiced_fraction == 1.0);
            CHECK(s.max_abs < 3.0);
        }
}

TEST_CASE("pitch tracker: follows glides", "[tune]") {
    for (double span : {400.0, 1200.0}) {
        const double dur = 1.0;
        const auto f = [=](double t) { return 220.0 * std::exp2(span * std::min(t / dur, 1.0) / 1200.0); };
        CAPTURE(span);
        const auto x = synth(48000.0, dur + 0.4, f, {1.0, 0.5, 0.25});
        const AnalysisResult r = analyze(x.data(), x.size(), 48000.0);
        const FrameStat s = frame_error(r, f, 0.05, dur + 0.3);
        CHECK(s.voiced_fraction == 1.0);
        CHECK(s.max_abs < 15.0);
    }
}

TEST_CASE("pitch tracker: vibrato of +-50 cents at 5.5 Hz is followed frame by frame", "[tune]") {
    for (double hz : {110.0, 220.0, 440.0, 880.0}) {
        CAPTURE(hz);
        const auto f = [=](double t) { return vibrato_hz(hz, t, 5.5, 50.0); };
        const auto x = synth(48000.0, 1.5, f, {1.0, 0.5, 0.25});
        const AnalysisResult r = analyze(x.data(), x.size(), 48000.0);
        const FrameStat s = frame_error(r, f, 0.15, 1.35);
        CHECK(s.voiced_fraction == 1.0);
        CHECK(s.rms < 15.0);
        CHECK(s.max_abs < 25.0);
        CHECK(std::abs(s.mean) < 2.0); // no bias: the vibrato is centred
    }
}

TEST_CASE("pitch tracker: low and high extremes of the range", "[tune]") {
    for (double sr : kRates)
        for (double hz : {50.0, 52.0, 1500.0, 1590.0}) {
            CAPTURE(sr, hz);
            const auto x = tone(sr, 1.0, hz, {1.0, 0.3});
            const AnalysisResult r = analyze(x.data(), x.size(), sr);
            const FrameStat s = frame_error(r, [hz](double) { return hz; }, 0.12, 0.88);
            CHECK(s.voiced_fraction > 0.98);
            CHECK(s.max_abs < 5.0);
        }
}

TEST_CASE("pitch tracker: silence, noise and quiet signals are unvoiced", "[tune]") {
    const double sr = 48000.0;
    SECTION("digital silence") {
        const std::vector<float> x(static_cast<std::size_t>(sr), 0.0f);
        const AnalysisResult r = analyze(x.data(), x.size(), sr);
        REQUIRE_FALSE(r.frames.empty());
        CHECK(voiced_fraction(r, 0.0, 10.0) == 0.0);
        CHECK(r.notes.empty());
    }
    SECTION("white noise") {
        std::vector<float> x(static_cast<std::size_t>(2 * sr), 0.0f);
        add_noise(x, sr, 0, 0, 0.3);
        const AnalysisResult r = analyze(x.data(), x.size(), sr);
        CHECK(voiced_fraction(r, 0.0, 10.0) < 0.05);
        CHECK(r.notes.empty());
    }
    SECTION("a tone below the level floor") {
        const auto x = tone(sr, 1.0, 220.0, {1.0}, 1e-4); // -80 dBFS
        const AnalysisResult r = analyze(x.data(), x.size(), sr);
        CHECK(voiced_fraction(r, 0.0, 10.0) == 0.0);
    }
    SECTION("a tone in moderate noise keeps its pitch") {
        auto x = tone(sr, 1.0, 220.0, {1.0, 0.5, 0.25}, 0.4);
        add_noise(x, sr, 0, 0, 0.03); // roughly 20 dB signal-to-noise
        const AnalysisResult r = analyze(x.data(), x.size(), sr);
        const FrameStat s = frame_error(r, [](double) { return 220.0; }, 0.1, 0.9);
        CHECK(s.voiced_fraction > 0.95);
        CHECK(s.max_abs < 5.0);
    }
}

TEST_CASE("pitch tracker: a loud noise burst between two tones is unvoiced", "[tune]") {
    const double sr = 44100.0;
    auto x = note_sequence(sr, 1.6, {{0.1, 0.5, 57}, {0.9, 0.5, 57}}, {1.0, 0.5});
    add_noise(x, sr, 0.62, 0.88, 0.35);
    const AnalysisResult r = analyze(x.data(), x.size(), sr);
    CHECK(voiced_fraction(r, 0.66, 0.84) < 0.1);
    CHECK(voiced_fraction(r, 0.15, 0.55) > 0.97);
    CHECK(voiced_fraction(r, 0.95, 1.35) > 0.97);
}

TEST_CASE("pitch tracker: candidates are probabilities and contain the true pitch", "[tune]") {
    const auto x = tone(48000.0, 0.6, 330.0, {1.0, 0.5});
    const AnalysisResult r = analyze(x.data(), x.size(), 48000.0);
    for (const PitchFrame& f : r.frames) {
        float sum = 0;
        for (int i = 0; i < f.candidate_count; ++i) {
            sum += f.candidates[static_cast<std::size_t>(i)].prob;
            CHECK(f.candidates[static_cast<std::size_t>(i)].hz > 0.0f);
        }
        CHECK(sum <= 1.0001f);
        CHECK(f.voiced_prob <= 1.0f);
        if (f.time_s > 0.1 && f.time_s < 0.5) {
            REQUIRE(f.candidate_count > 0);
            CHECK(std::abs(cents_between(f.candidates[0].hz, 330.0)) < 2.0);
            CHECK(f.voiced_prob > 0.8f);
        }
    }
}

TEST_CASE("pitch tracker: frame grid and result are deterministic", "[tune]") {
    const auto x = tone(44100.0, 0.5, 200.0, {1.0, 0.4});
    const AnalysisResult a = analyze(x.data(), x.size(), 44100.0);
    const AnalysisResult b = analyze(x.data(), x.size(), 44100.0);
    REQUIRE(a.frames.size() == b.frames.size());
    REQUIRE(a.frames.size() > 90);
    CHECK(a.hop_seconds > 0.004);
    CHECK(a.hop_seconds < 0.011);
    CHECK(a.frames.front().time_s == 0.0);
    CHECK(a.frames[1].time_s == a.hop_seconds);
    CHECK(a.frames.back().time_s <= 0.5);
    for (std::size_t i = 0; i < a.frames.size(); ++i) {
        CHECK(a.frames[i].hz == b.frames[i].hz);
        CHECK(a.frames[i].voiced == b.frames[i].voiced);
        CHECK(a.frames[i].voiced_prob == b.frames[i].voiced_prob);
    }
}

TEST_CASE("pitch tracker: very short and degenerate buffers do not crash", "[tune]") {
    const double sr = 44100.0;
    const auto big = tone(sr, 1.0, 220.0);
    for (std::size_t n : {std::size_t{0}, std::size_t{1}, std::size_t{2}, std::size_t{10}, std::size_t{100},
                          std::size_t{1000}, std::size_t{2000}, std::size_t{5000}}) {
        CAPTURE(n);
        const AnalysisResult r = analyze(big.data(), n, sr);
        if (n == 0)
            CHECK(r.frames.empty());
        else
            CHECK_FALSE(r.frames.empty());
        for (const PitchFrame& f : r.frames) CHECK(std::isfinite(f.hz));
    }
    CHECK(analyze(nullptr, 100, sr).frames.empty());
    CHECK(analyze(big.data(), big.size(), 0.0).frames.empty());
    CHECK(analyze(big.data(), big.size(), -44100.0).frames.empty());
    // A buffer one frame long is analysed (the grid starts at sample 0).
    CHECK(analyze(big.data(), 1, sr).frames.size() == 1);
}

TEST_CASE("pitch tracker: other sample rates", "[tune]") {
    for (double sr : {16000.0, 22050.0, 32000.0, 88200.0, 192000.0}) {
        CAPTURE(sr);
        const auto x = tone(sr, 0.8, 300.0, {1.0, 0.4});
        const AnalysisResult r = analyze(x.data(), x.size(), sr);
        const FrameStat s = frame_error(r, [](double) { return 300.0; }, 0.1, 0.7);
        CHECK(s.voiced_fraction > 0.98);
        CHECK(s.max_abs < 3.0);
    }
}
