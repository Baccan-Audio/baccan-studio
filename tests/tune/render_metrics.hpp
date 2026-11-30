// Baccan Tune renderer: synthetic voices and the quality measurements shared by the tests and the
// report tool (`baccan_tune_render_report`).
#pragma once

#include "signal_gen.hpp"
#include "tune/analysis.hpp"
#include "tune/render.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <memory>
#include <numbers>
#include <vector>

namespace baccan::tune::testing {

// ---- Signals -----------------------------------------------------------------------------------------

struct Formant {
    double hz = 500.0;
    double bandwidth = 80.0;
};
/// An open "a".
inline const std::vector<Formant> kVowelA{{700.0, 90.0}, {1220.0, 110.0}, {2600.0, 160.0}};

/// A source-filter voice: a band-limited pulse (harmonics falling 6 dB per octave) through formant
/// resonators, the same filter whatever the pitch. `f0` and `env` are functions of time.
inline std::vector<float> voice(double sr, double seconds, const std::function<double(double)>& f0,
                                const std::function<double(double)>& env = {},
                                const std::vector<Formant>& formants = kVowelA, double gain = 0.4) {
    const auto n = static_cast<std::size_t>(seconds * sr);
    std::vector<double> x(n, 0.0);
    double phase = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        const double t = static_cast<double>(i) / sr;
        const double f = f0(t);
        double v = 0.0;
        for (int h = 1; h * f < 5000.0; ++h) {
            v += std::sin(h * phase) / h;
        }
        x[i] = v * (env ? env(t) : 1.0);
        phase += 2.0 * std::numbers::pi * f / sr;
    }
    std::vector<double> y(n, 0.0);
    for (const Formant& fm : formants) { // parallel resonators
        const double r = std::exp(-std::numbers::pi * fm.bandwidth / sr);
        const double a1 = 2.0 * r * std::cos(2.0 * std::numbers::pi * fm.hz / sr);
        const double a2 = -r * r;
        const double g = 1.0 - r;
        double y1 = 0.0;
        double y2 = 0.0;
        for (std::size_t i = 0; i < n; ++i) {
            const double v = g * x[i] + a1 * y1 + a2 * y2;
            y2 = y1;
            y1 = v;
            y[i] += v;
        }
    }
    double peak = 1e-12;
    for (const double v : y) {
        peak = std::max(peak, std::fabs(v));
    }
    std::vector<float> out(n);
    for (std::size_t i = 0; i < n; ++i) {
        out[i] = static_cast<float>(gain * y[i] / peak);
    }
    return out;
}

/// Envelope of notes [start, end) with `ramp` second fades.
inline std::function<double(double)> note_env(std::vector<std::pair<double, double>> notes, double ramp = 0.012) {
    return [notes = std::move(notes), ramp](double t) {
        for (const auto& [a, b] : notes) {
            if (t >= a && t < b) {
                return std::min({1.0, (t - a) / ramp, (b - t) / ramp});
            }
        }
        return 0.0;
    };
}

// ---- Rendering ---------------------------------------------------------------------------------------

/// A mono recording with its analysis, ready to edit and render.
struct Take {
    double sr = 48000.0;
    std::shared_ptr<std::vector<float>> audio;
    std::shared_ptr<const Recording> recording;
    PitchEdit edit; ///< as analysed
};

inline Take make_take(std::vector<float> samples, double sr) {
    Take take;
    take.sr = sr;
    take.audio = std::make_shared<std::vector<float>>(std::move(samples));
    const AnalysisResult r = analyze(take.audio->data(), take.audio->size(), sr);
    auto contour = std::make_shared<PitchContour>();
    contour->hop_s = r.hop_seconds;
    contour->frames = r.frames;
    take.edit = make_pitch_edit(r.notes, r.duration_s);
    RenderAudio a;
    a.left = take.audio->data();
    a.frames = take.audio->size();
    a.sample_rate = sr;
    take.recording = std::make_shared<const Recording>(a, take.audio, contour);
    return take;
}

inline std::vector<float> render(const Take& take, const PitchEdit& edit) {
    const auto plan = RenderPlan::make(take.recording, edit);
    std::vector<float> l;
    std::vector<float> r;
    plan->render_all(l, r);
    return l;
}

// ---- Measurements ------------------------------------------------------------------------------------

struct PitchStat {
    double median_cents = 0.0; ///< median of (measured - expected)
    double mean_abs_cents = 0.0;
    double max_abs_cents = 0.0;
    double voiced_fraction = 0.0;
};

/// Tracks `x` and compares every frame in [from_s, to_s] with `expected_hz(t)`.
inline PitchStat pitch_stat(const std::vector<float>& x, double sr, const std::function<double(double)>& expected_hz,
                            double from_s, double to_s) {
    const AnalysisResult r = analyze(x.data(), x.size(), sr);
    std::vector<double> errors;
    std::size_t total = 0;
    for (const PitchFrame& f : r.frames) {
        if (f.time_s < from_s || f.time_s > to_s) {
            continue;
        }
        ++total;
        if (f.voiced) {
            errors.push_back(cents_between(f.hz, expected_hz(f.time_s)));
        }
    }
    PitchStat s;
    if (errors.empty()) {
        s.max_abs_cents = s.mean_abs_cents = s.median_cents = 1e9;
        return s;
    }
    s.voiced_fraction = static_cast<double>(errors.size()) / static_cast<double>(total);
    for (const double e : errors) {
        s.mean_abs_cents += std::fabs(e);
        s.max_abs_cents = std::max(s.max_abs_cents, std::fabs(e));
    }
    s.mean_abs_cents /= static_cast<double>(errors.size());
    std::sort(errors.begin(), errors.end());
    s.median_cents = errors[errors.size() / 2];
    return s;
}

inline double rms(const std::vector<float>& x, double sr, double from_s, double to_s) {
    double sum = 0.0;
    std::size_t n = 0;
    for (auto i = static_cast<std::size_t>(from_s * sr); i < static_cast<std::size_t>(to_s * sr) && i < x.size(); ++i) {
        sum += static_cast<double>(x[i]) * x[i];
        ++n;
    }
    return n > 0 ? std::sqrt(sum / static_cast<double>(n)) : 0.0;
}

/// Formant frequencies of [from_s, to_s]: peaks of an LPC spectrum fitted at about 10 kHz.
inline std::vector<double> formants(const std::vector<float>& x, double sr, double from_s, double to_s) {
    // Decimate (with a windowed-sinc low-pass) to about 10 kHz.
    const int step = std::max(1, static_cast<int>(std::lround(sr / 10000.0)));
    const double low_rate = sr / step;
    std::vector<double> h(static_cast<std::size_t>(32 * step + 1));
    const int mid = 16 * step;
    for (int i = 0; i < static_cast<int>(h.size()); ++i) {
        const double t = static_cast<double>(i - mid) / step;
        const double sinc = i == mid ? 1.0 : std::sin(std::numbers::pi * t * 0.9) / (std::numbers::pi * t * 0.9);
        const double w = 0.54 + 0.46 * std::cos(std::numbers::pi * static_cast<double>(i - mid) / mid);
        h[static_cast<std::size_t>(i)] = 0.9 * sinc * w / step;
    }
    std::vector<double> y;
    for (auto n = static_cast<std::ptrdiff_t>(from_s * sr); n < static_cast<std::ptrdiff_t>(to_s * sr); n += step) {
        double v = 0.0;
        for (int i = 0; i < static_cast<int>(h.size()); ++i) {
            const std::ptrdiff_t k = n + i - mid;
            if (k >= 0 && static_cast<std::size_t>(k) < x.size()) {
                v += h[static_cast<std::size_t>(i)] * x[static_cast<std::size_t>(k)];
            }
        }
        y.push_back(v);
    }
    // Average the autocorrelation of 30 ms frames (pre-emphasised, Hamming window).
    constexpr int kOrder = 10;
    std::array<double, kOrder + 1> r{};
    const auto frame = static_cast<std::size_t>(0.03 * low_rate);
    for (std::size_t start = 1; start + frame < y.size(); start += frame / 3) {
        std::vector<double> f(frame);
        for (std::size_t i = 0; i < frame; ++i) {
            const double w = 0.54 - 0.46 * std::cos(2.0 * std::numbers::pi * static_cast<double>(i) /
                                                    static_cast<double>(frame - 1));
            f[i] = w * (y[start + i] - 0.9 * y[start + i - 1]);
        }
        for (int lag = 0; lag <= kOrder; ++lag) {
            for (std::size_t i = static_cast<std::size_t>(lag); i < frame; ++i) {
                r[static_cast<std::size_t>(lag)] += f[i] * f[i - static_cast<std::size_t>(lag)];
            }
        }
    }
    std::array<double, kOrder + 1> a{};
    a[0] = 1.0;
    double error = r[0] > 0.0 ? r[0] : 1.0;
    for (int i = 1; i <= kOrder; ++i) { // Levinson-Durbin
        double acc = r[static_cast<std::size_t>(i)];
        for (int j = 1; j < i; ++j) {
            acc += a[static_cast<std::size_t>(j)] * r[static_cast<std::size_t>(i - j)];
        }
        const double k = -acc / error;
        auto next = a;
        for (int j = 1; j < i; ++j) {
            next[static_cast<std::size_t>(j)] = a[static_cast<std::size_t>(j)] + k * a[static_cast<std::size_t>(i - j)];
        }
        next[static_cast<std::size_t>(i)] = k;
        a = next;
        error *= 1.0 - k * k;
    }
    const auto magnitude = [&](double hz) {
        double re = 0.0;
        double im = 0.0;
        for (int j = 0; j <= kOrder; ++j) {
            const double phi = -2.0 * std::numbers::pi * hz * j / low_rate;
            re += a[static_cast<std::size_t>(j)] * std::cos(phi);
            im += a[static_cast<std::size_t>(j)] * std::sin(phi);
        }
        return 1.0 / std::sqrt(re * re + im * im);
    };
    std::vector<double> peaks;
    for (double hz = 250.0; hz < 0.46 * low_rate; hz += 2.0) {
        if (magnitude(hz) > magnitude(hz - 2.0) && magnitude(hz) >= magnitude(hz + 2.0)) {
            peaks.push_back(hz);
        }
    }
    return peaks;
}

/// Relative distance (%) from each of the expected formants to the nearest measured one; the worst.
inline double formant_error_percent(const std::vector<double>& measured, const std::vector<double>& expected) {
    double worst = 0.0;
    for (const double e : expected) {
        double best = 1e9;
        for (const double m : measured) {
            best = std::min(best, std::fabs(m - e) / e * 100.0);
        }
        worst = std::max(worst, best);
    }
    return worst;
}

/// Largest sample of `x` above about 9 kHz in [from_s, to_s]: clicks and seams show up here when the
/// material itself stays below 6 kHz.
inline double high_band_peak(const std::vector<float>& x, double sr, double from_s, double to_s) {
    const double cutoff = 9000.0;
    const int half = 96;
    std::vector<double> h(2 * half + 1);
    double sum = 0.0;
    for (int i = -half; i <= half; ++i) {
        const double fc = cutoff / sr;
        const double sinc = i == 0 ? 2.0 * fc : std::sin(2.0 * std::numbers::pi * fc * i) / (std::numbers::pi * i);
        const double w = 0.42 + 0.5 * std::cos(std::numbers::pi * i / half) +
                         0.08 * std::cos(2.0 * std::numbers::pi * i / half);
        h[static_cast<std::size_t>(i + half)] = sinc * w;
        sum += sinc * w;
    }
    for (double& v : h) {
        v = -v / sum;
    }
    h[half] += 1.0; // spectral inversion: high-pass
    double peak = 0.0;
    const auto from = static_cast<std::ptrdiff_t>(std::max(0.0, from_s * sr));
    const auto to = static_cast<std::ptrdiff_t>(std::min(static_cast<double>(x.size()), to_s * sr));
    for (std::ptrdiff_t n = from; n < to; ++n) {
        double v = 0.0;
        for (int i = -half; i <= half; ++i) {
            const std::ptrdiff_t k = n - i;
            if (k >= 0 && static_cast<std::size_t>(k) < x.size()) {
                v += h[static_cast<std::size_t>(i + half)] * x[static_cast<std::size_t>(k)];
            }
        }
        peak = std::max(peak, std::fabs(v));
    }
    return peak;
}

/// The shortest span (ms) that holds 90 % of the energy of [from_s, to_s].
inline double energy_width_ms(const std::vector<float>& x, double sr, double from_s, double to_s) {
    const auto a = static_cast<std::size_t>(from_s * sr);
    const auto b = std::min(x.size(), static_cast<std::size_t>(to_s * sr));
    double total = 0.0;
    for (std::size_t i = a; i < b; ++i) {
        total += static_cast<double>(x[i]) * x[i];
    }
    double sum = 0.0;
    std::size_t lo = a;
    std::size_t best = b - a;
    for (std::size_t hi = a; hi < b; ++hi) {
        sum += static_cast<double>(x[hi]) * x[hi];
        while (sum >= 0.9 * total && lo <= hi) {
            best = std::min(best, hi - lo + 1);
            sum -= static_cast<double>(x[lo]) * x[lo];
            ++lo;
        }
    }
    return static_cast<double>(best) / sr * 1000.0;
}

/// First time in [from_s, to_s] the 2 ms level passes `threshold` (RMS); -1 when it never does.
inline double onset_s(const std::vector<float>& x, double sr, double from_s, double to_s, double threshold) {
    const double block = 0.002;
    for (double t = from_s; t + block <= to_s; t += 0.0005) {
        if (rms(x, sr, t, t + block) > threshold) {
            return t;
        }
    }
    return -1.0;
}

} // namespace baccan::tune::testing
