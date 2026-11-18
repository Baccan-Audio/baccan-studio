#pragma once

#include "audio/devices/device.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace baccan::audio {

/// Baccan Reverb Pro — `builtin.reverb` / `baccan.reverb` (Freeverb + Pre-Delay + Low/High Cut, SPEC §7.2).
class BuiltinReverb final : public AudioDevice {
public:
    enum ParamId : std::uint8_t {
        Size       = 0,
        Damping    = 1,
        Width      = 2,
        Mix        = 3,
        PreDelay   = 4,
        LowCut     = 5,
        HighCut    = 6,
        ParamCount = 7,
    };

    explicit BuiltinReverb(bool default_full_wet = false,
                           const char* device_id = "builtin.reverb",
                           const char* device_name = "Baccan Reverb Pro") noexcept;
    ~BuiltinReverb() override = default;

    [[nodiscard]] const char* id() const noexcept override { return device_id_; }
    [[nodiscard]] const char* name() const noexcept override { return device_name_; }
    [[nodiscard]] DeviceKind kind() const noexcept override { return DeviceKind::AudioEffect; }

    void activate(double sample_rate, std::uint32_t max_frames) noexcept override;
    void reset() noexcept override;
    void process(const ProcessContext& ctx) noexcept override;

    [[nodiscard]] std::uint32_t param_count() const noexcept override { return ParamCount; }
    [[nodiscard]] ParamInfo param_info(std::uint32_t index) const noexcept override;
    [[nodiscard]] float get_param_normalized(std::uint32_t param_id) const noexcept override;
    void set_param_normalized(std::uint32_t param_id, float value) noexcept override;
    void format_param(std::uint32_t param_id, float normalized, char* buf,
                      std::size_t buf_size) const noexcept override;

    [[nodiscard]] std::uint32_t preset_count() const noexcept override;
    [[nodiscard]] const char* preset_name(std::uint32_t index) const noexcept override;
    bool load_preset(std::uint32_t index) noexcept override;

private:
    static constexpr std::size_t kNumCombs        = 8;
    static constexpr std::size_t kNumAllpasses    = 4;
    static constexpr std::size_t kMaxCombLen      = 2048;
    static constexpr std::size_t kMaxAllpassLen   = 1024;
    static constexpr std::size_t kMaxPreDelayLen  = 32768;

    struct CombFilter {
        std::array<float, kMaxCombLen> buffer{};
        std::size_t length = 1116;
        std::size_t pos    = 0;
        float filter_store = 0.0F;

        float process(float input, float feedback, float damp1, float damp2) noexcept {
            const float output = buffer[pos];
            filter_store       = (output * damp2) + (filter_store * damp1);
            buffer[pos]        = input + (filter_store * feedback);
            if (++pos >= length) {
                pos = 0;
            }
            return output;
        }
    };

    struct AllpassFilter {
        std::array<float, kMaxAllpassLen> buffer{};
        std::size_t length = 556;
        std::size_t pos    = 0;

        float process(float input) noexcept {
            const float buf_out = buffer[pos];
            const float output  = -input + buf_out;
            buffer[pos]         = input + (buf_out * 0.5F);
            if (++pos >= length) {
                pos = 0;
            }
            return output;
        }
    };

    const char*                                device_id_;
    const char*                                device_name_;
    double                                     sample_rate_{48000.0};
    std::array<float, kMaxPreDelayLen>         predelay_buf_{};
    std::size_t                                predelay_write_{0};
    float                                      hp_state_{0.0F};
    float                                      lp_state_{0.0F};
    std::array<CombFilter, kNumCombs>          combs_l_{};
    std::array<CombFilter, kNumCombs>          combs_r_{};
    std::array<AllpassFilter, kNumAllpasses>   allpass_l_{};
    std::array<AllpassFilter, kNumAllpasses>   allpass_r_{};
    std::array<std::atomic<float>, ParamCount> params_{};

    OnePoleSmoother size_smoother_;
    OnePoleSmoother damp_smoother_;
    OnePoleSmoother width_smoother_;
    OnePoleSmoother mix_smoother_;
};

} // namespace baccan::audio
