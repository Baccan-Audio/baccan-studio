// A synthetic sung phrase for the note-detection tests and tools/tune_detection_report.cpp: a low male
// voice with short (50-120 ms), quiet, breathy and half-spoken syllables, an "s" before a vowel and a
// very low syllable, each followed 40 ms later by a sustained note a fourth higher; then a breath and
// silence. 48 kHz, 11 s.
#pragma once

#include "render_metrics.hpp"
#include "signal_gen.hpp"

#include <cmath>
#include <numbers>
#include <utility>
#include <vector>

namespace baccan::tune::testing {

struct Syllable {
    const char* name;
    double start;
    double length;
    double hz;
    double level_db;    ///< relative to the sustained notes
    double noise_db;    ///< breath noise added over the syllable, relative to the notes (-200 = none)
    double fall_cents;  ///< pitch falls this far over the syllable (half-spoken)
    double consonant_s; ///< unvoiced noise burst before the vowel
};

struct Phrase {
    double sr = 48000.0;
    std::vector<float> x;
    std::vector<Syllable> syllables;
    std::vector<std::pair<double, double>> breaths;
};

inline Phrase make_phrase() {
    Phrase p;
    // Each syllable is followed 40 ms later by a sustained note a fourth higher (0.6 s).
    const std::vector<Syllable> s = {
        {"50 ms", 0.30, 0.050, 110.0, 0.0, -200.0, 0.0, 0.0},
        {"70 ms", 1.30, 0.070, 110.0, 0.0, -200.0, 0.0, 0.0},
        {"90 ms", 2.30, 0.090, 110.0, 0.0, -200.0, 0.0, 0.0},
        {"120 ms", 3.30, 0.120, 110.0, 0.0, -200.0, 0.0, 0.0},
        {"quiet -18 dB, 100 ms", 4.30, 0.100, 110.0, -18.0, -200.0, 0.0, 0.0},
        {"quiet -30 dB, 100 ms", 5.30, 0.100, 110.0, -30.0, -200.0, 0.0, 0.0},
        {"breathy 0 dB SNR, 100 ms", 6.30, 0.100, 110.0, -6.0, -6.0, 0.0, 0.0},
        {"half-spoken, falls 400 c, 140 ms", 7.30, 0.140, 120.0, -10.0, -16.0, -400.0, 0.0},
        {"\"s\" 90 ms + vowel 100 ms", 8.20, 0.100, 110.0, 0.0, -200.0, 0.0, 0.090},
        {"very low 82 Hz, 80 ms", 9.30, 0.080, 82.4, -6.0, -200.0, 0.0, 0.0},
    };
    p.syllables = s;
    const double total = 11.0;
    const double sr = p.sr;
    std::vector<float> x(static_cast<std::size_t>(total * sr), 0.0F);
    auto add = [&](const std::vector<float>& y, double at, double gain_db) {
        const auto a = static_cast<std::size_t>(at * sr);
        const double g = std::pow(10.0, gain_db / 20.0);
        for (std::size_t i = 0; i < y.size() && a + i < x.size(); ++i) x[a + i] += static_cast<float>(g * y[i]);
    };
    for (const Syllable& syl : s) {
        const double hz = syl.hz;
        const double len = syl.length;
        const double fall = syl.fall_cents;
        const auto v = voice(
            sr, len, [hz, len, fall](double t) { return hz * std::exp2(fall * (t / len) / 1200.0); },
            note_env({{0.0, len}}, 0.008));
        add(v, syl.start, syl.level_db);
        if (syl.noise_db > -100.0) {
            std::vector<float> n(static_cast<std::size_t>(len * sr));
            add_noise(n, sr, 0.0, len, 0.25, 99U);
            add(n, syl.start, syl.noise_db);
        }
        if (syl.consonant_s > 0.0) { // "s": high-passed noise just before the vowel
            std::vector<float> n(static_cast<std::size_t>(syl.consonant_s * sr));
            add_noise(n, sr, 0.0, syl.consonant_s, 0.3, 5U);
            float prev = 0.0F;
            for (float& v2 : n) {
                const float hp = v2 - prev;
                prev = v2;
                v2 = hp;
            }
            add(n, syl.start - syl.consonant_s, -6.0);
        }
        const double note_at = syl.start + len + 0.040;
        const auto sustained = voice(
            sr, 0.6, [hz](double t) { return vibrato_hz(hz * 4.0 / 3.0, t, 5.5, 20.0); }, note_env({{0.0, 0.6}}));
        add(sustained, note_at, 0.0);
    }
    // A breath (band-limited noise, 300 ms) and silence at the end.
    {
        std::vector<float> n(static_cast<std::size_t>(0.3 * sr));
        add_noise(n, sr, 0.0, 0.3, 0.2, 31U);
        float lp = 0.0F;
        for (std::size_t i = 0; i < n.size(); ++i) {
            lp += 0.15F * (n[i] - lp);
            const double t = static_cast<double>(i) / sr;
            n[i] = lp * static_cast<float>(std::sin(std::numbers::pi * t / 0.3));
        }
        add(n, 10.3, -12.0);
        p.breaths.emplace_back(10.3, 10.6);
    }
    p.x = std::move(x);
    return p;
}

} // namespace baccan::tune::testing
