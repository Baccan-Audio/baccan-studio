#include "tune/pitch_tracker.hpp"

#include "tune/fft.hpp"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <numbers>

namespace baccan::tune {

namespace {

constexpr int kThresholdCount = 100;
constexpr float kLogFloor = -1.0e30f;

/// Low-pass + decimate by `factor` with a symmetric (zero-phase) windowed-sinc FIR; sample k of
/// the result is the filtered source sample k * factor, so times stay aligned.
std::vector<float> decimate(const float* x, std::size_t n, int factor) {
    if (factor <= 1) return std::vector<float>(x, x + n);
    const int half = 8 * factor;
    std::vector<double> h(static_cast<std::size_t>(2 * half + 1));
    const double fc = 0.42 / factor;
    double sum = 0.0;
    for (int m = -half; m <= half; ++m) {
        const double t = static_cast<double>(m);
        const double sinc = (m == 0) ? 2.0 * fc : std::sin(2.0 * std::numbers::pi * fc * t) / (std::numbers::pi * t);
        const double w = 0.42 + 0.5 * std::cos(std::numbers::pi * t / (half + 1)) +
                         0.08 * std::cos(2.0 * std::numbers::pi * t / (half + 1));
        h[static_cast<std::size_t>(m + half)] = sinc * w;
        sum += sinc * w;
    }
    for (double& v : h) v /= sum;
    const std::size_t out_n = (n + static_cast<std::size_t>(factor) - 1) / static_cast<std::size_t>(factor);
    std::vector<float> out(out_n);
    for (std::size_t k = 0; k < out_n; ++k) {
        const long long centre = static_cast<long long>(k) * factor;
        double acc = 0.0;
        for (int m = -half; m <= half; ++m) {
            const long long idx = centre + m;
            if (idx < 0 || idx >= static_cast<long long>(n)) continue;
            acc += h[static_cast<std::size_t>(m + half)] * static_cast<double>(x[idx]);
        }
        out[k] = static_cast<float>(acc);
    }
    return out;
}

struct RawCandidate {
    double tau = 0.0; // fractional lag in decimated samples
    float prob = 0.0f;
};

} // namespace

PitchTracker::PitchTracker(PitchTrackerSettings settings) : settings_(settings) {}

PitchTrackResult PitchTracker::track(const float* mono, std::size_t frames, double sample_rate,
                                     const AnalysisHooks& hooks) const {
    PitchTrackResult result;
    result.sample_rate = sample_rate;
    const PitchTrackerSettings& cfg = settings_;
    if (mono == nullptr || frames == 0 || !(sample_rate > 1000.0) || !(cfg.min_hz > 0.0f) ||
        !(cfg.max_hz > cfg.min_hz) || !(cfg.hop_seconds > 0.0f))
        return result;

    // ---- decimation, geometry --------------------------------------------------------------
    const int factor = std::max(1, static_cast<int>(std::lround(sample_rate / cfg.max_analysis_rate_hz)));
    const double sr_eff = sample_rate / factor;
    const std::vector<float> xd = decimate(mono, frames, factor);
    const long long n_dec = static_cast<long long>(xd.size());

    const int tau_max = static_cast<int>(std::ceil(sr_eff / cfg.min_hz)) + 1;
    const int tau_min = std::max(2, static_cast<int>(std::floor(sr_eff / cfg.max_hz)));
    const int win = tau_max; // integration window: one period of the lowest pitch
    const int span = win + tau_max + 2;
    const std::size_t fft_n = detail::next_pow2(static_cast<std::size_t>(span));
    const long long hop_d = std::max<long long>(1, std::llround(cfg.hop_seconds * sr_eff));
    const long long hop_src = hop_d * factor;
    result.hop_seconds = static_cast<double>(hop_src) / sample_rate;
    const std::size_t n_frames = static_cast<std::size_t>((static_cast<long long>(frames) - 1) / hop_src) + 1;

    // Short-window RMS from a running sum of squares.
    std::vector<double> sq_prefix(xd.size() + 1, 0.0);
    for (std::size_t i = 0; i < xd.size(); ++i)
        sq_prefix[i + 1] = sq_prefix[i] + static_cast<double>(xd[i]) * static_cast<double>(xd[i]);
    const long long rms_len = std::max<long long>(2 * hop_d, std::llround(0.010 * sr_eff));

    // ---- HMM geometry ----------------------------------------------------------------------
    const double bin_cents = cfg.bin_cents;
    const int n_bins =
        static_cast<int>(std::floor(1200.0 * std::log2(static_cast<double>(cfg.max_hz) / cfg.min_hz) / bin_cents)) + 1;
    const double log2_ref = std::log2(static_cast<double>(cfg.min_hz));
    auto bin_of_hz = [&](double hz) {
        return static_cast<int>(std::lround(1200.0 * (std::log2(hz) - log2_ref) / bin_cents));
    };
    auto hz_of_bin = [&](int b) { return static_cast<double>(cfg.min_hz) * std::exp2(b * bin_cents / 1200.0); };

    // Beta prior over the YIN threshold.
    std::vector<double> threshold_weight(kThresholdCount);
    {
        double total = 0.0;
        for (int k = 0; k < kThresholdCount; ++k) {
            const double s = (k + 1) / static_cast<double>(kThresholdCount);
            const double w = std::pow(s, cfg.threshold_prior_a - 1.0) * std::pow(1.0 - s, cfg.threshold_prior_b - 1.0);
            threshold_weight[static_cast<std::size_t>(k)] = std::isfinite(w) ? w : 0.0;
            total += threshold_weight[static_cast<std::size_t>(k)];
        }
        for (double& w : threshold_weight) w /= (total > 0.0 ? total : 1.0);
    }

    // ---- per-frame YIN candidates ----------------------------------------------------------
    result.frames.assign(n_frames, PitchFrame{});
    std::vector<std::vector<RawCandidate>> cand(n_frames);

    detail::Fft fft(fft_n);
    std::vector<std::complex<double>> buf(fft_n), rbuf(fft_n);
    std::vector<double> b_sig(static_cast<std::size_t>(span)), prefix(static_cast<std::size_t>(span) + 1);
    std::vector<double> diff(static_cast<std::size_t>(tau_max) + 2), cmnd(static_cast<std::size_t>(tau_max) + 2);
    std::vector<int> minima;
    std::vector<double> minima_tau;
    std::vector<float> minima_prob;

    for (std::size_t k = 0; k < n_frames; ++k) {
        if ((k & 63u) == 0) {
            if (hooks.cancelled()) {
                result.cancelled = true;
                result.frames.clear();
                return result;
            }
            hooks.report(0.7f * static_cast<float>(k) / static_cast<float>(n_frames));
        }
        PitchFrame& fr = result.frames[k];
        const long long centre = static_cast<long long>(k) * hop_d;
        fr.time_s = static_cast<double>(static_cast<long long>(k) * hop_src) / sample_rate;

        // Level (short rectangular window around the centre).
        {
            const long long a = std::clamp<long long>(centre - rms_len / 2, 0, n_dec);
            const long long b = std::clamp<long long>(centre + (rms_len - rms_len / 2), 0, n_dec);
            const double e = (b > a) ? (sq_prefix[static_cast<std::size_t>(b)] - sq_prefix[static_cast<std::size_t>(a)]) /
                                           static_cast<double>(rms_len)
                                     : 0.0;
            fr.rms_db = e > 1e-12 ? static_cast<float>(10.0 * std::log10(e)) : -120.0f;
        }
        if (fr.rms_db < cfg.min_level_db) continue; // unvoiced by level

        // Difference function through FFT cross-correlation (two real FFTs packed into one).
        const long long start = centre - span / 2;
        for (int i = 0; i < span; ++i) {
            const long long idx = start + i;
            b_sig[static_cast<std::size_t>(i)] =
                (idx >= 0 && idx < n_dec) ? static_cast<double>(xd[static_cast<std::size_t>(idx)]) : 0.0;
        }
        prefix[0] = 0.0;
        for (int i = 0; i < span; ++i)
            prefix[static_cast<std::size_t>(i) + 1] =
                prefix[static_cast<std::size_t>(i)] + b_sig[static_cast<std::size_t>(i)] * b_sig[static_cast<std::size_t>(i)];
        for (std::size_t i = 0; i < fft_n; ++i) {
            const double re = (i < static_cast<std::size_t>(win)) ? b_sig[i] : 0.0;
            const double im = (i < static_cast<std::size_t>(span)) ? b_sig[i] : 0.0;
            buf[i] = {re, im};
        }
        fft.forward(buf.data());
        // Split into the spectra of a (real part) and b (imaginary part); R = conj(A) * B.
        for (std::size_t i = 0; i < fft_n; ++i) { // second buffer: the pairwise reads need the untouched spectrum
            const std::complex<double> zk = buf[i];
            const std::complex<double> zn = std::conj(buf[(fft_n - i) & (fft_n - 1)]);
            const std::complex<double> a_k = 0.5 * (zk + zn);
            const std::complex<double> b_k = (zk - zn) * std::complex<double>(0.0, -0.5);
            rbuf[i] = std::conj(a_k) * b_k;
        }
        fft.inverse(rbuf.data());
        const double e0 = prefix[static_cast<std::size_t>(win)];
        for (int t = 0; t <= tau_max + 1; ++t) {
            const double et = prefix[static_cast<std::size_t>(t + win)] - prefix[static_cast<std::size_t>(t)];
            diff[static_cast<std::size_t>(t)] = std::max(0.0, e0 + et - 2.0 * rbuf[static_cast<std::size_t>(t)].real());
        }
        diff[0] = 0.0;
        // Cumulative-mean-normalised difference.
        cmnd[0] = 1.0;
        double running = 0.0;
        for (int t = 1; t <= tau_max + 1; ++t) {
            running += diff[static_cast<std::size_t>(t)];
            cmnd[static_cast<std::size_t>(t)] =
                running > 1e-30 ? diff[static_cast<std::size_t>(t)] * t / running : 1.0;
        }

        // Local minima of the CMND inside the search range.
        minima.clear();
        for (int t = tau_min; t < tau_max; ++t) {
            const double v = cmnd[static_cast<std::size_t>(t)];
            if (v < cmnd[static_cast<std::size_t>(t - 1)] && v <= cmnd[static_cast<std::size_t>(t + 1)] && v < 1.0)
                minima.push_back(t);
        }
        if (minima.empty()) continue;
        minima_tau.assign(minima.size(), 0.0);
        minima_prob.assign(minima.size(), 0.0f);
        for (std::size_t m = 0; m < minima.size(); ++m) {
            const int t = minima[m];
            const double y0 = diff[static_cast<std::size_t>(t - 1)];
            const double y1 = diff[static_cast<std::size_t>(t)];
            const double y2 = diff[static_cast<std::size_t>(t + 1)];
            const double den = y0 - 2.0 * y1 + y2;
            double off = (std::abs(den) > 1e-30) ? 0.5 * (y0 - y2) / den : 0.0;
            off = std::clamp(off, -1.0, 1.0);
            minima_tau[m] = t + off;
        }

        // pYIN: for every threshold the first dip below it takes that threshold's prior mass.
        double assigned = 0.0;
        for (int th = 0; th < kThresholdCount; ++th) {
            const double s = (th + 1) / static_cast<double>(kThresholdCount);
            for (std::size_t m = 0; m < minima.size(); ++m) {
                if (cmnd[static_cast<std::size_t>(minima[m])] < s) {
                    minima_prob[m] += static_cast<float>(threshold_weight[static_cast<std::size_t>(th)]);
                    assigned += threshold_weight[static_cast<std::size_t>(th)];
                    break;
                }
            }
        }
        // The deepest dip keeps a little mass even when no threshold reached it.
        {
            std::size_t best = 0;
            for (std::size_t m = 1; m < minima.size(); ++m)
                if (cmnd[static_cast<std::size_t>(minima[m])] < cmnd[static_cast<std::size_t>(minima[best])]) best = m;
            minima_prob[best] += static_cast<float>(0.01 * std::max(0.0, 1.0 - assigned));
        }
        for (std::size_t m = 0; m < minima.size(); ++m) {
            if (minima_prob[m] <= 0.0f) continue;
            const double hz = sr_eff / minima_tau[m];
            if (hz < cfg.min_hz * 0.97 || hz > cfg.max_hz * 1.03) continue;
            cand[k].push_back({minima_tau[m], minima_prob[m]});
        }
        std::sort(cand[k].begin(), cand[k].end(), [](const RawCandidate& a, const RawCandidate& b) {
            return a.prob > b.prob || (a.prob == b.prob && a.tau < b.tau);
        });
        float total = 0.0f;
        for (const RawCandidate& c : cand[k]) total += c.prob;
        fr.voiced_prob = std::min(1.0f, total);
    }

    // ---- Viterbi over pitch bins + one unvoiced state --------------------------------------
    const int max_jump = std::clamp(
        static_cast<int>(std::ceil(cfg.max_glide_cents_per_second * result.hop_seconds / bin_cents)), 1, 120);
    const float p_sw = std::clamp(cfg.switch_probability, 1e-6f, 0.5f);
    std::vector<float> log_tri(static_cast<std::size_t>(max_jump) + 1);
    {
        double norm = 0.0;
        for (int d = -max_jump; d <= max_jump; ++d) norm += 1.0 - std::abs(d) / static_cast<double>(max_jump + 1);
        for (int d = 0; d <= max_jump; ++d)
            log_tri[static_cast<std::size_t>(d)] = static_cast<float>(
                std::log((1.0 - std::abs(d) / static_cast<double>(max_jump + 1)) / norm) + std::log(1.0 - p_sw));
    }
    const float log_vu = std::log(p_sw);                                   // voiced -> unvoiced
    const float log_uu = std::log(1.0f - p_sw);                            // stay unvoiced
    const float log_uv = std::log(p_sw / static_cast<float>(n_bins));      // unvoiced -> one voiced bin
    const float obs_floor = 1.0e-3f;

    std::vector<float> delta_v(static_cast<std::size_t>(n_bins), -std::log(static_cast<float>(n_bins)) + std::log(0.5f));
    std::vector<float> next_v(static_cast<std::size_t>(n_bins));
    std::vector<float> obs(static_cast<std::size_t>(n_bins));
    float delta_u = std::log(0.5f);
    std::vector<std::int8_t> back_v(n_frames * static_cast<std::size_t>(n_bins));
    std::vector<std::int32_t> back_u(n_frames); // best voiced bin feeding the unvoiced state, or -1 = from unvoiced
    constexpr std::int8_t kFromUnvoiced = -128;
    const float spread[3] = {1.0f, 0.5f, 0.1f};

    for (std::size_t k = 0; k < n_frames; ++k) {
        if ((k & 255u) == 0) {
            if (hooks.cancelled()) {
                result.cancelled = true;
                result.frames.clear();
                return result;
            }
            hooks.report(0.7f + 0.2f * static_cast<float>(k) / static_cast<float>(n_frames));
        }
        std::fill(obs.begin(), obs.end(), 0.0f);
        for (const RawCandidate& c : cand[k]) {
            const int b0 = bin_of_hz(sr_eff / c.tau);
            for (int d = -2; d <= 2; ++d) {
                const int b = b0 + d;
                if (b < 0 || b >= n_bins) continue;
                obs[static_cast<std::size_t>(b)] = std::max(obs[static_cast<std::size_t>(b)], c.prob * spread[std::abs(d)]);
            }
        }
        const float p_voiced = result.frames[k].voiced_prob;
        const float obs_u = std::max(1.0f - p_voiced, obs_floor) * cfg.unvoiced_bias;
        const bool level_ok = result.frames[k].rms_db >= cfg.min_level_db;

        // Best voiced predecessor for the unvoiced state.
        float best_v = kLogFloor;
        int best_v_bin = 0;
        for (int b = 0; b < n_bins; ++b) {
            if (delta_v[static_cast<std::size_t>(b)] > best_v) {
                best_v = delta_v[static_cast<std::size_t>(b)];
                best_v_bin = b;
            }
        }
        const float from_u = delta_u + log_uv;
        for (int j = 0; j < n_bins; ++j) {
            float best = kLogFloor;
            int best_off = 0;
            const int lo = std::max(0, j - max_jump), hi = std::min(n_bins - 1, j + max_jump);
            for (int i = lo; i <= hi; ++i) {
                const float v = delta_v[static_cast<std::size_t>(i)] + log_tri[static_cast<std::size_t>(std::abs(i - j))];
                if (v > best) {
                    best = v;
                    best_off = i - j;
                }
            }
            std::int8_t code = static_cast<std::int8_t>(best_off);
            if (from_u > best) {
                best = from_u;
                code = kFromUnvoiced;
            }
            back_v[k * static_cast<std::size_t>(n_bins) + static_cast<std::size_t>(j)] = code;
            const float o = level_ok ? std::max(obs[static_cast<std::size_t>(j)], obs_floor) : 1.0e-12f;
            next_v[static_cast<std::size_t>(j)] = best + std::log(o);
        }
        const float u_from_u = delta_u + log_uu;
        const float u_from_v = best_v + log_vu;
        float next_u;
        if (u_from_u >= u_from_v) {
            next_u = u_from_u;
            back_u[k] = -1;
        } else {
            next_u = u_from_v;
            back_u[k] = best_v_bin;
        }
        next_u += std::log(obs_u);
        // Normalise to avoid drifting to -inf.
        float mx = next_u;
        for (float v : next_v) mx = std::max(mx, v);
        for (float& v : next_v) v -= mx;
        next_u -= mx;
        delta_v.swap(next_v);
        delta_u = next_u;
    }

    // Backtrack.
    std::vector<int> path(n_frames, -1); // bin or -1 for unvoiced
    {
        float best = delta_u;
        int state = -1;
        for (int b = 0; b < n_bins; ++b)
            if (delta_v[static_cast<std::size_t>(b)] > best) {
                best = delta_v[static_cast<std::size_t>(b)];
                state = b;
            }
        for (std::size_t kk = n_frames; kk-- > 0;) {
            path[kk] = state;
            if (state < 0) {
                state = back_u[kk];
            } else {
                const std::int8_t code = back_v[kk * static_cast<std::size_t>(n_bins) + static_cast<std::size_t>(state)];
                state = (code == kFromUnvoiced) ? -1 : state + code;
            }
        }
    }

    // ---- fill frames -----------------------------------------------------------------------
    const double log2_a4 = std::log2(static_cast<double>(cfg.reference_hz));
    for (std::size_t k = 0; k < n_frames; ++k) {
        PitchFrame& fr = result.frames[k];
        std::size_t n_out = 0;
        for (const RawCandidate& c : cand[k]) {
            if (n_out >= static_cast<std::size_t>(kMaxPitchCandidates)) break;
            fr.candidates[n_out++] = {static_cast<float>(sr_eff / c.tau), c.prob};
        }
        fr.candidate_count = static_cast<std::uint8_t>(n_out);
        const int bin = path[k];
        if (bin < 0) continue;
        double hz = hz_of_bin(bin);
        float best_prob = -1.0f;
        for (const RawCandidate& c : cand[k]) {
            const int cb = bin_of_hz(sr_eff / c.tau);
            if (std::abs(cb - bin) <= 3 && c.prob > best_prob) {
                best_prob = c.prob;
                hz = sr_eff / c.tau;
            }
        }
        fr.voiced = true;
        fr.hz = static_cast<float>(hz);
        fr.midi = static_cast<float>(69.0 + 12.0 * (std::log2(hz) - log2_a4));
    }
    hooks.report(0.9f);
    return result;
}

} // namespace baccan::tune
