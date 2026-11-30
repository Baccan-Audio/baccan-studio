// Synthetic test signals for Baccan Tune with exactly known pitch (shared by the tests and the report tool).
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <numbers>
#include <vector>

namespace baccan::tune::testing {

inline double cents_between(double hz, double ref_hz) { return 1200.0 * std::log2(hz / ref_hz); }
inline double midi_of(double hz) { return 69.0 + 12.0 * std::log2(hz / 440.0); }
inline double hz_of_midi(double midi) { return 440.0 * std::exp2((midi - 69.0) / 12.0); }

/// Deterministic white noise in [-1, 1) (xorshift32, independent of the standard library's distributions).
class Noise {
public:
    explicit Noise(std::uint32_t seed = 12345u) : s_(seed) {}
    float next() {
        s_ ^= s_ << 13;
        s_ ^= s_ >> 17;
        s_ ^= s_ << 5;
        return static_cast<float>(s_) / 2147483648.0f - 1.0f;
    }

private:
    std::uint32_t s_;
};

/// Harmonic amplitudes, index 0 = fundamental.
using Harmonics = std::vector<double>;

/// A tone whose fundamental follows `f0_of_t(seconds)`; the phase is integrated so glides and vibrato
/// have exactly the requested instantaneous frequency. `env_of_t` is the amplitude envelope (0..1).
inline std::vector<float> synth(double sr, double seconds, const std::function<double(double)>& f0_of_t,
                                const Harmonics& harmonics = {1.0}, double gain = 0.5,
                                const std::function<double(double)>& env_of_t = {}) {
    const std::size_t n = static_cast<std::size_t>(seconds * sr);
    std::vector<float> out(n);
    double phase = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        const double t = static_cast<double>(i) / sr;
        const double f = f0_of_t(t);
        double v = 0.0;
        for (std::size_t h = 0; h < harmonics.size(); ++h) {
            const double fh = f * static_cast<double>(h + 1);
            if (fh < 0.45 * sr) v += harmonics[h] * std::sin(static_cast<double>(h + 1) * phase);
        }
        const double e = env_of_t ? env_of_t(t) : 1.0;
        out[i] = static_cast<float>(gain * e * v);
        phase += 2.0 * std::numbers::pi * f / sr;
    }
    return out;
}

inline std::vector<float> tone(double sr, double seconds, double hz, const Harmonics& harmonics = {1.0},
                               double gain = 0.5) {
    return synth(sr, seconds, [hz](double) { return hz; }, harmonics, gain);
}

inline double vibrato_hz(double centre_hz, double t, double rate_hz, double depth_cents) {
    return centre_hz * std::exp2(depth_cents * std::sin(2.0 * std::numbers::pi * rate_hz * t) / 1200.0);
}

struct NoteSpec {
    double start_s = 0.0;
    double duration_s = 0.0;
    double midi = 69.0;
};

/// Several notes with a short attack and release, silence in between (`legato` joins them with a
/// continuous phase and no gain dip, the pitch jumping at each boundary).
inline std::vector<float> note_sequence(double sr, double total_seconds, const std::vector<NoteSpec>& notes,
                                        const Harmonics& harmonics = {1.0, 0.5, 0.25}, double gain = 0.5,
                                        double ramp_s = 0.01) {
    const std::size_t n = static_cast<std::size_t>(total_seconds * sr);
    std::vector<float> out(n, 0.0f);
    for (const NoteSpec& note : notes) {
        const double hz = hz_of_midi(note.midi);
        double phase = 0.0;
        const std::size_t a = static_cast<std::size_t>(note.start_s * sr);
        const std::size_t b = std::min(n, static_cast<std::size_t>((note.start_s + note.duration_s) * sr));
        for (std::size_t i = a; i < b; ++i) {
            const double t = static_cast<double>(i - a) / sr;
            const double to_end = note.duration_s - t;
            const double env = std::min({1.0, t / ramp_s, to_end / ramp_s});
            double v = 0.0;
            for (std::size_t h = 0; h < harmonics.size(); ++h)
                v += harmonics[h] * std::sin(static_cast<double>(h + 1) * phase);
            out[i] += static_cast<float>(gain * env * v);
            phase += 2.0 * std::numbers::pi * hz / sr;
        }
    }
    return out;
}

/// Adds `noise_gain` * white noise on [from_s, to_s) (or everywhere when from_s >= to_s).
inline void add_noise(std::vector<float>& x, double sr, double from_s, double to_s, double noise_gain,
                      std::uint32_t seed = 777u) {
    Noise noise(seed);
    std::size_t a = static_cast<std::size_t>(from_s * sr);
    std::size_t b = static_cast<std::size_t>(to_s * sr);
    if (from_s >= to_s) {
        a = 0;
        b = x.size();
    }
    for (std::size_t i = a; i < std::min(b, x.size()); ++i) x[i] += static_cast<float>(noise_gain) * noise.next();
}

} // namespace baccan::tune::testing
