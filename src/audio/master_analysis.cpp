#include "audio/master_analysis.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <mutex>
#include <numbers>

namespace baccan::audio {

namespace {

/// In-place iterative radix-2 FFT on split real / imaginary arrays (n must be a power of two).
void fft(std::vector<double>& re, std::vector<double>& im) {
    const std::size_t n = re.size();
    for (std::size_t i = 1, j = 0; i < n; ++i) {
        std::size_t bit = n >> 1U;
        for (; (j & bit) != 0U; bit >>= 1U) {
            j ^= bit;
        }
        j ^= bit;
        if (i < j) {
            std::swap(re[i], re[j]);
            std::swap(im[i], im[j]);
        }
    }
    for (std::size_t len = 2; len <= n; len <<= 1U) {
        const double ang = -2.0 * std::numbers::pi / static_cast<double>(len);
        const double wr = std::cos(ang);
        const double wi = std::sin(ang);
        for (std::size_t i = 0; i < n; i += len) {
            double cr = 1.0;
            double ci = 0.0;
            for (std::size_t k = 0; k < len / 2; ++k) {
                const std::size_t a = i + k;
                const std::size_t b = a + len / 2;
                const double vr = re[b] * cr - im[b] * ci;
                const double vi = re[b] * ci + im[b] * cr;
                re[b] = re[a] - vr;
                im[b] = im[a] - vi;
                re[a] += vr;
                im[a] += vi;
                const double next = cr * wr - ci * wi;
                ci = cr * wi + ci * wr;
                cr = next;
            }
        }
    }
}

} // namespace

MasterAnalysis::MasterAnalysis(double sample_rate)
    : sample_rate_(sample_rate > 1000.0 ? sample_rate : 48000.0)
    , meter_(sample_rate)
    , scratch_l_(4096)
    , scratch_r_(4096)
    , window_(kFftSize)
    , fft_re_(kFftSize)
    , fft_im_(kFftSize)
    , requested_rate_(sample_rate_) {
    spectrum_.fill(-120.0F);
    for (std::size_t i = 0; i < kFftSize; ++i) {
        window_[i] = 0.5 - 0.5 * std::cos(2.0 * std::numbers::pi * static_cast<double>(i) /
                                          static_cast<double>(kFftSize));
        window_sum_ += window_[i];
    }
    publish();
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

MasterAnalysis::~MasterAnalysis() {
    stop_worker();
}

void MasterAnalysis::start_worker() {
    if (worker_.joinable()) {
        return;
    }
    worker_ = std::jthread([this](const std::stop_token& stop) {
        std::mutex mutex; // only for the timed wait: nothing else takes it
        std::condition_variable_any wake;
        std::unique_lock lock(mutex);
        while (!stop.stop_requested()) {
            apply_requests();
            pump_now();
            publish();
            // ~30 updates a second, like the screen; a stop request wakes it at once.
            (void)wake.wait_for(lock, stop, std::chrono::milliseconds(33), [] { return false; });
        }
    });
}

void MasterAnalysis::stop_worker() {
    if (worker_.joinable()) {
        worker_.request_stop();
        worker_.join();
    }
}

void MasterAnalysis::pump() {
    if (worker_.joinable()) {
        return; // the worker pumps
    }
    apply_requests();
    pump_now();
    publish();
}

void MasterAnalysis::apply_requests() {
    const double rate = requested_rate_.load(std::memory_order_relaxed);
    if (rate != sample_rate_) {
        sample_rate_ = rate;
        meter_.set_sample_rate(sample_rate_);
    }
    if (reset_requested_.exchange(false, std::memory_order_acq_rel)) {
        meter_.reset();
    }
}

void MasterAnalysis::publish() {
    const std::array<double, 6> values{meter_.momentary(), meter_.short_term(), meter_.integrated(),
                                       meter_.loudness_range(), meter_.true_peak_db(),
                                       meter_.sample_peak_db()};
    seq_.fetch_add(1, std::memory_order_relaxed); // odd: an update is in progress
    std::atomic_thread_fence(std::memory_order_release);
    for (std::size_t i = 0; i < values.size(); ++i) {
        pub_values_[i].store(values[i], std::memory_order_relaxed);
    }
    for (std::size_t b = 0; b < kBands; ++b) {
        pub_spectrum_[b].store(spectrum_[b], std::memory_order_relaxed);
    }
    pub_dropped_.store(dropped_, std::memory_order_relaxed);
    seq_.fetch_add(1, std::memory_order_release); // even: done
}

MasterAnalysis::Results MasterAnalysis::results() const noexcept {
    Results r;
    for (;;) {
        const std::uint32_t before = seq_.load(std::memory_order_acquire);
        if ((before & 1U) != 0U) {
            std::this_thread::yield();
            continue;
        }
        r.momentary = pub_values_[0].load(std::memory_order_relaxed);
        r.short_term = pub_values_[1].load(std::memory_order_relaxed);
        r.integrated = pub_values_[2].load(std::memory_order_relaxed);
        r.loudness_range = pub_values_[3].load(std::memory_order_relaxed);
        r.true_peak_db = pub_values_[4].load(std::memory_order_relaxed);
        r.sample_peak_db = pub_values_[5].load(std::memory_order_relaxed);
        for (std::size_t b = 0; b < kBands; ++b) {
            r.spectrum_db[b] = pub_spectrum_[b].load(std::memory_order_relaxed);
        }
        r.dropped_frames = pub_dropped_.load(std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (seq_.load(std::memory_order_relaxed) == before) {
            return r;
        }
    }
}

void MasterAnalysis::pump_now() {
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
        // keep the newest kFftSize mono frames for the spectrum (circular: O(1) per frame)
        for (std::size_t i = 0; i < n; ++i) {
            tail_[tail_pos_] = 0.5F * (scratch_l_[i] + scratch_r_[i]);
            tail_pos_ = (tail_pos_ + 1) & (kFftSize - 1U);
        }
        tail_valid_ = std::min(kFftSize, tail_valid_ + n);
        tail_changed_ = true;
        read_ += n;
    }
    update_spectrum();
}

void MasterAnalysis::reset_loudness() {
    reset_requested_.store(true, std::memory_order_release);
    if (!worker_.joinable()) { // the caller is the consumer: at once
        apply_requests();
        publish();
    }
}

void MasterAnalysis::set_sample_rate(double sample_rate) {
    requested_rate_.store(sample_rate > 1000.0 ? sample_rate : 48000.0, std::memory_order_relaxed);
    if (!worker_.joinable()) {
        apply_requests();
    }
}

double MasterAnalysis::band_frequency(std::size_t band) noexcept {
    // 64 bands, logarithmic from 20 Hz to 20 kHz (3 decades)
    const double t = (static_cast<double>(band) + 0.5) / static_cast<double>(kBands);
    return 20.0 * std::pow(1000.0, t);
}

void MasterAnalysis::update_spectrum() {
    if (tail_valid_ < kFftSize || !tail_changed_) {
        return; // nothing new since the last spectrum
    }
    tail_changed_ = false;
    bool silent = true;
    for (std::size_t i = 0; i < kFftSize; ++i) {
        // oldest first: the circular tail starts at tail_pos_
        const float v = tail_[(tail_pos_ + i) & (kFftSize - 1U)];
        silent = silent && v == 0.0F;
        fft_re_[i] = static_cast<double>(v) * window_[i];
        fft_im_[i] = 0.0;
    }
    if (silent) { // digital silence (e.g. stopped): no FFT needed
        spectrum_.fill(-120.0F);
        return;
    }
    fft(fft_re_, fft_im_);
    const double bin_hz = sample_rate_ / static_cast<double>(kFftSize);
    // amplitude of a full-scale sine reads 0 dBFS: |X| * 2 / sum(window)
    const double scale = 2.0 / window_sum_;
    for (std::size_t b = 0; b < kBands; ++b) {
        const double lo = 20.0 * std::pow(1000.0, static_cast<double>(b) / static_cast<double>(kBands));
        const double hi = 20.0 * std::pow(1000.0, static_cast<double>(b + 1) / static_cast<double>(kBands));
        const auto first = static_cast<std::size_t>(std::max(1.0, std::floor(lo / bin_hz)));
        const auto last = std::min<std::size_t>(kFftSize / 2 - 1,
                                                std::max<std::size_t>(first, static_cast<std::size_t>(std::ceil(hi / bin_hz))));
        double peak_sq = 0.0;
        for (std::size_t k = first; k <= last; ++k) {
            peak_sq = std::max(peak_sq, fft_re_[k] * fft_re_[k] + fft_im_[k] * fft_im_[k]);
        }
        const double peak = std::sqrt(peak_sq) * scale;
        spectrum_[b] = peak <= 1e-6 ? -120.0F : static_cast<float>(std::max(-120.0, 20.0 * std::log10(peak)));
    }
}

} // namespace baccan::audio
