// Synthetic speech-like material for the voice processor tests: vowels (harmonics shaped by
// formants), sibilants (band-limited noise) and plosive pops (a short low-frequency air burst), each
// at a known place, so that what a stage removes and what it leaves alone can be measured.
#pragma once

#include "audio/devices/device.hpp"
#include "baccan_fx/spectrum.hpp"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <vector>

namespace voice_test {

inline constexpr double kPi = std::numbers::pi;

struct Span {
    std::size_t begin = 0;
    std::size_t end = 0;
    [[nodiscard]] std::size_t size() const { return end - begin; }
};

/// Deterministic white noise in [-1, 1].
class Noise {
public:
    explicit Noise(std::uint32_t seed = 0x1234567U) : state_(seed) {}
    double next() {
        state_ ^= state_ << 13U;
        state_ ^= state_ >> 17U;
        state_ ^= state_ << 5U;
        return static_cast<double>(state_) / 2147483648.0 - 1.0;
    }

private:
    std::uint32_t state_;
};

inline double db(double power_ratio) { return 10.0 * std::log10(power_ratio + 1e-30); }

inline double rms_db(const std::vector<float>& x, Span s) {
    double sum = 0.0;
    for (std::size_t i = s.begin; i < s.end; ++i) {
        sum += static_cast<double>(x[i]) * x[i];
    }
    return db(sum / static_cast<double>(std::max<std::size_t>(1, s.size())));
}

/// Gain that brings the span to `target_db` RMS.
inline void set_level(std::vector<float>& x, Span s, double target_db) {
    const auto g = static_cast<float>(std::pow(10.0, (target_db - rms_db(x, s)) / 20.0));
    for (std::size_t i = s.begin; i < s.end; ++i) {
        x[i] *= g;
    }
}

inline void fade(std::vector<float>& x, double rate, double ms = 8.0) {
    const auto n = std::min(x.size() / 2, static_cast<std::size_t>(rate * ms * 0.001));
    for (std::size_t i = 0; i < n; ++i) {
        const auto g = static_cast<float>(0.5 - 0.5 * std::cos(kPi * static_cast<double>(i) / static_cast<double>(n)));
        x[i] *= g;
        x[x.size() - 1 - i] *= g;
    }
}

/// A vowel: harmonics of `f0` with a -6 dB/octave source and three formants.
inline std::vector<float> vowel(double rate, double seconds, double f0, double level_db, double f1 = 700.0,
                                double f2 = 1220.0, double f3 = 2600.0) {
    std::vector<float> x(static_cast<std::size_t>(rate * seconds), 0.0F);
    const auto resonance = [](double f, double centre, double bandwidth) {
        const double d = (f - centre) / bandwidth;
        return 1.0 / (1.0 + d * d);
    };
    for (int h = 1; h * f0 < 4500.0; ++h) {
        const double f = h * f0;
        const double amplitude =
            (1.0 / h) * (0.12 + resonance(f, f1, 110.0) + 0.7 * resonance(f, f2, 140.0) + 0.35 * resonance(f, f3, 200.0));
        const double phase = 1.7 * h * h;
        for (std::size_t i = 0; i < x.size(); ++i) {
            x[i] += static_cast<float>(amplitude * std::sin(2.0 * kPi * f * static_cast<double>(i) / rate + phase));
        }
    }
    set_level(x, {0, x.size()}, level_db);
    fade(x, rate);
    return x;
}

/// RBJ biquad, only used to shape the test signals (independent of the filters under test).
struct Biquad {
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
    static Biquad make(bool high_pass, double rate, double hz, double q = 0.7071) {
        const double w = 2.0 * kPi * hz / rate;
        const double alpha = std::sin(w) / (2.0 * q);
        const double cw = std::cos(w);
        const double a0 = 1.0 + alpha;
        Biquad f;
        f.b0 = (high_pass ? (1.0 + cw) : (1.0 - cw)) / 2.0 / a0;
        f.b1 = (high_pass ? -(1.0 + cw) : (1.0 - cw)) / a0;
        f.b2 = f.b0;
        f.a1 = -2.0 * cw / a0;
        f.a2 = (1.0 - alpha) / a0;
        return f;
    }
    double tick(double x) {
        const double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
};

/// A sibilant: noise between `low_hz` and `high_hz` ("s": 5-9 kHz, "sh": 2.8-6 kHz).
inline std::vector<float> sibilant(double rate, double seconds, double low_hz, double high_hz, double level_db,
                                   std::uint32_t seed = 99) {
    std::vector<float> x(static_cast<std::size_t>(rate * seconds), 0.0F);
    Noise noise(seed);
    Biquad hp1 = Biquad::make(true, rate, low_hz, 0.5412);
    Biquad hp2 = Biquad::make(true, rate, low_hz, 1.3066);
    Biquad lp1 = Biquad::make(false, rate, high_hz, 0.5412);
    Biquad lp2 = Biquad::make(false, rate, high_hz, 1.3066);
    for (float& v : x) {
        v = static_cast<float>(lp2.tick(lp1.tick(hp2.tick(hp1.tick(noise.next())))));
    }
    set_level(x, {0, x.size()}, level_db);
    fade(x, rate);
    return x;
}

/// A pop: air hitting the capsule. Fast onset, energy around 40-90 Hz, gone in ~80 ms.
inline std::vector<float> plosive(double rate, double peak_db, double seconds = 0.08, std::uint32_t seed = 5) {
    std::vector<float> x(static_cast<std::size_t>(rate * seconds), 0.0F);
    Noise noise(seed);
    Biquad lp1 = Biquad::make(false, rate, 80.0, 0.7071);
    Biquad lp2 = Biquad::make(false, rate, 80.0, 0.7071);
    double peak = 0.0;
    for (std::size_t i = 0; i < x.size(); ++i) {
        const double t = static_cast<double>(i) / rate;
        const double envelope = (1.0 - std::exp(-t / 0.0015)) * std::exp(-t / 0.022);
        const double v = envelope * (std::sin(2.0 * kPi * 58.0 * t) + 8.0 * lp2.tick(lp1.tick(noise.next())));
        x[i] = static_cast<float>(v);
        peak = std::max(peak, std::fabs(v));
    }
    const auto g = static_cast<float>(std::pow(10.0, peak_db / 20.0) / peak);
    for (float& v : x) {
        v *= g;
    }
    fade(x, rate, 1.0);
    return x;
}

/// Builds a take from pieces and remembers where each one is.
class Take {
public:
    explicit Take(double rate) : rate_(rate) {}
    Span add(const std::vector<float>& piece) {
        const Span s{samples.size(), samples.size() + piece.size()};
        samples.insert(samples.end(), piece.begin(), piece.end());
        return s;
    }
    void silence(double seconds) { samples.insert(samples.end(), static_cast<std::size_t>(rate_ * seconds), 0.0F); }
    std::vector<float> samples;

private:
    double rate_;
};

/// Energy of the span between `low_hz` and `high_hz`, from an FFT of the zero padded span.
inline double band_energy(const std::vector<float>& x, Span s, double rate, double low_hz, double high_hz) {
    std::size_t n = 1;
    while (n < s.size()) {
        n <<= 1U;
    }
    std::vector<std::complex<float>> buf(n);
    for (std::size_t i = 0; i < s.size(); ++i) {
        buf[i] = x[s.begin + i];
    }
    baccan::fx::fft_inplace(buf);
    double sum = 0.0;
    for (std::size_t k = 0; k <= n / 2; ++k) {
        const double f = static_cast<double>(k) * rate / static_cast<double>(n);
        if (f >= low_hz && f < high_hz) {
            sum += std::norm(std::complex<double>(buf[k].real(), buf[k].imag()));
        }
    }
    return sum;
}

/// Change of a band's energy from `before` to `after`, in dB (negative = removed).
inline double band_change_db(const std::vector<float>& before, const std::vector<float>& after, Span s, double rate,
                             double low_hz, double high_hz) {
    return db(band_energy(after, s, rate, low_hz, high_hz) / (band_energy(before, s, rate, low_hz, high_hz) + 1e-30));
}

/// How far `after` is from `before` in the span: energy of the difference relative to the original.
inline double residual_db(const std::vector<float>& before, const std::vector<float>& after, Span s) {
    double diff = 0.0;
    double ref = 0.0;
    for (std::size_t i = s.begin; i < s.end; ++i) {
        const double d = static_cast<double>(after[i]) - before[i];
        diff += d * d;
        ref += static_cast<double>(before[i]) * before[i];
    }
    return db(diff / (ref + 1e-30));
}

/// Activates the device at `rate` and runs a mono signal through it in blocks of `block` frames (in
/// place, both channels); pads the end by the device's latency and removes it, so that the result
/// lines up with the input.
inline std::vector<float> run(baccan::audio::AudioDevice& device, const std::vector<float>& in, double rate,
                              std::size_t block = 256) {
    device.activate(rate, static_cast<std::uint32_t>(block));
    const std::size_t latency = device.latency_samples();
    std::vector<float> l = in;
    l.insert(l.end(), latency, 0.0F);
    std::vector<float> r = l;
    for (std::size_t pos = 0; pos < l.size(); pos += block) {
        baccan::audio::ProcessContext ctx{};
        ctx.nframes = static_cast<std::uint32_t>(std::min(block, l.size() - pos));
        ctx.sample_rate = rate;
        ctx.in_l = l.data() + pos;
        ctx.in_r = r.data() + pos;
        ctx.out_l = l.data() + pos;
        ctx.out_r = r.data() + pos;
        device.process(ctx);
    }
    l.erase(l.begin(), l.begin() + static_cast<std::ptrdiff_t>(latency));
    return l;
}

} // namespace voice_test
