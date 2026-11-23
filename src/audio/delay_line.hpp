#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace baccan::audio {

/// Fixed stereo delay used by plugin delay compensation (M24): `process()` returns its input
/// `delay_samples` frames late. All memory is allocated in the constructor (main thread); the
/// block processing is RT-safe. Delay 0 is a straight copy.
class DelayLine {
public:
    DelayLine(std::uint32_t delay_samples, std::uint32_t max_frames)
        : delay_(delay_samples)
        , ring_l_(delay_samples, 0.0F)
        , ring_r_(delay_samples, 0.0F)
        , out_l_(max_frames, 0.0F)
        , out_r_(max_frames, 0.0F) {}

    [[nodiscard]] std::uint32_t delay_samples() const noexcept { return delay_; }
    [[nodiscard]] std::uint32_t max_frames() const noexcept {
        return static_cast<std::uint32_t>(out_l_.size());
    }

    /// RT: delays `nframes` (<= max_frames) of `in_l/in_r`; the result stays valid until the next call.
    void process(const float* in_l, const float* in_r, std::uint32_t nframes) noexcept {
        nframes = std::min(nframes, max_frames());
        if (delay_ == 0U) {
            for (std::uint32_t i = 0; i < nframes; ++i) {
                out_l_[i] = in_l[i];
                out_r_[i] = in_r[i];
            }
            return;
        }
        std::size_t pos = pos_;
        for (std::uint32_t i = 0; i < nframes; ++i) {
            out_l_[i] = ring_l_[pos];
            out_r_[i] = ring_r_[pos];
            ring_l_[pos] = in_l[i];
            ring_r_[pos] = in_r[i];
            if (++pos == delay_) {
                pos = 0;
            }
        }
        pos_ = pos;
    }

    /// RT: same as `process()` with silent input (keeps the ring flowing while an edge is gated).
    void process_silence(std::uint32_t nframes) noexcept {
        nframes = std::min(nframes, max_frames());
        if (delay_ == 0U) {
            return;
        }
        std::size_t pos = pos_;
        for (std::uint32_t i = 0; i < nframes; ++i) {
            ring_l_[pos] = 0.0F;
            ring_r_[pos] = 0.0F;
            if (++pos == delay_) {
                pos = 0;
            }
        }
        pos_ = pos;
    }

    [[nodiscard]] const float* out_l() const noexcept { return out_l_.data(); }
    [[nodiscard]] const float* out_r() const noexcept { return out_r_.data(); }

private:
    std::uint32_t delay_;
    std::size_t pos_ = 0;
    std::vector<float> ring_l_;
    std::vector<float> ring_r_;
    std::vector<float> out_l_;
    std::vector<float> out_r_;
};

} // namespace baccan::audio
