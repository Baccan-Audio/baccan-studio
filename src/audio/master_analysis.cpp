#include "audio/master_analysis.hpp"

#include <algorithm>
#include <cmath>
#include <complex>
#include <numbers>

namespace baccan::audio {

namespace {

/// In-place iterative radix-2 FFT (n must be a power of two).
void fft(std::vector<std::complex<double>>& a) {
    const std::size_t n = a.size();
    for (std::size_t i = 1, j = 0; i < n; ++i) {
        std::size_t bit = n >> 1U;
        for (; (j & bit) != 0U; bit >>= 1U) {
            j ^= bit;
        }
        j ^= bit;
        if (i < j) {
            std::swap(a[i], a[j]);
        }
    }
    for (std::size_t len = 2; len <= n; len <<= 1U) {
        const double ang = -2.0 * std::numbers::pi / static_cast<double>(len);
        const std::complex<double> wlen(std::cos(ang), std::sin(ang));
        for (std::size_t i = 0; i < n; i += len) {
            std::complex<double> w(1.0, 0.0);
            for (std::size_t k = 0; k < len / 2; ++k) {
                const std::complex<double> u = a[i + k];
                const std::complex<double> v = a[i + k + len / 2] * w;
                a[i + k] = u + v;
                a[i + k + len / 2] = u - v;
                w *= wlen;
            }
        }
    }
}

} // namespace

MasterAnalysis::MasterAnalysis(double sample_rate)
    : sample_rate_(sample_rate > 1000.0 ? sample_rate : 48000.0)
    , meter_(sample_rate)
    , scratch_l_(4096)
    , scratch_r_(4096) {
    spectrum_.fill(-120.0F);
}

void MasterAnalysis::push_rt(const float* left, const float* right, std::uint32_t frames) noexcept {
    if (left == nullptr || right == nullptr || frames == 0) {
        return;
    }
    const std::uint64_t w = written_.load(std::memory_order_relaxed);
    for (std::uint32_t i = 0; i < frames; ++i) {
        const std::size_t idx = static_cast<std::size_t>((w + i) & (kRingFrames - 1U));
        ring_l_[idx] = left[i];
        ring_r_[idx] = right[i];
    }
    written_.store(w + frames, std::memory_order_release);
}

void MasterAnalysis::pump() {
    const std::uint64_t head = written_.load(std::memory_order_acquire);
    if (head - read_ > kRingFrames) { // overrun: keep only what is still in the ring
        const std::uint64_t keep = kRingFrames / 2; // stay well clear of the producer
        dropped_ += (head - keep) - read_;
        read_ = head - keep;
    }
    while (read_ < head) {
        const std::size_t n = static_cast<std::size_t>(std::min<std::uint64_t>(scratch_l_.size(), head - read_));
        for (std::size_t i = 0; i < n; ++i) {
            const std::size_t idx = static_cast<std::size_t>((read_ + i) & (kRingFrames - 1U));
            scratch_l_[i] = ring_l_[idx];
            scratch_r_[i] = ring_r_[idx];
        }
        // The producer may have lapped us while copying: drop that block rather than analyse garbage.
        if (written_.load(std::memory_order_acquire) - read_ > kRingFrames) {
            dropped_ += n;
            read_ += n;
            continue;
        }
        meter_.process(scratch_l_.data(), scratch_r_.data(), n);
        // keep the newest kFftSize mono frames for the spectrum
        for (std::size_t i = 0; i < n; ++i) {
            if (tail_valid_ < kFftSize) {
                tail_[tail_valid_++] = 0.5F * (scratch_l_[i] + scratch_r_[i]);
            } else {
                std::copy(tail_.begin() + 1, tail_.end(), tail_.begin());
                tail_[kFftSize - 1] = 0.5F * (scratch_l_[i] + scratch_r_[i]);
            }
        }
        read_ += n;
    }
    update_spectrum();
}

void MasterAnalysis::reset_loudness() {
    meter_.reset();
}

void MasterAnalysis::set_sample_rate(double sample_rate) {
    sample_rate_ = sample_rate > 1000.0 ? sample_rate : 48000.0;
    meter_.set_sample_rate(sample_rate_);
}

double MasterAnalysis::band_frequency(std::size_t band) noexcept {
    // 64 bands, logarithmic from 20 Hz to 20 kHz (3 decades)
    const double t = (static_cast<double>(band) + 0.5) / static_cast<double>(kBands);
    return 20.0 * std::pow(1000.0, t);
}

void MasterAnalysis::update_spectrum() {
    if (tail_valid_ < kFftSize) {
        return;
    }
    std::vector<std::complex<double>> buf(kFftSize);
    double window_sum = 0.0;
    for (std::size_t i = 0; i < kFftSize; ++i) {
        const double w = 0.5 - 0.5 * std::cos(2.0 * std::numbers::pi * static_cast<double>(i) /
                                               static_cast<double>(kFftSize));
        window_sum += w;
        buf[i] = std::complex<double>(static_cast<double>(tail_[i]) * w, 0.0);
    }
    fft(buf);
    const double bin_hz = sample_rate_ / static_cast<double>(kFftSize);
    // amplitude of a full-scale sine reads 0 dBFS: |X| * 2 / sum(window)
    const double scale = 2.0 / window_sum;
    for (std::size_t b = 0; b < kBands; ++b) {
        const double lo = 20.0 * std::pow(1000.0, static_cast<double>(b) / static_cast<double>(kBands));
        const double hi = 20.0 * std::pow(1000.0, static_cast<double>(b + 1) / static_cast<double>(kBands));
        const auto first = static_cast<std::size_t>(std::max(1.0, std::floor(lo / bin_hz)));
        const auto last = std::min<std::size_t>(kFftSize / 2 - 1,
                                                std::max<std::size_t>(first, static_cast<std::size_t>(std::ceil(hi / bin_hz))));
        double peak = 0.0;
        for (std::size_t k = first; k <= last; ++k) {
            peak = std::max(peak, std::abs(buf[k]) * scale);
        }
        spectrum_[b] = peak <= 1e-6 ? -120.0F : static_cast<float>(std::max(-120.0, 20.0 * std::log10(peak)));
    }
}

} // namespace baccan::audio
