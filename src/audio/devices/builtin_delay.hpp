#pragma once

#include "audio/devices/device.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <vector>

namespace baccan::audio {

/// Baccan Delay Pro — `builtin.delay` / `baccan.delay` (SPEC §7.2).
///
/// Pre-allocated circular stereo buffer (up to 2 seconds at 192 kHz) with Low-Cut/High-Cut feedback
/// filters, Ping-Pong Stereo cross-feedback, Tape LFO modulation, and 5 factory presets.
class BuiltinDelay final : public AudioDevice {
public:
    static constexpr std::size_t kMaxDelaySamples = 384000; // 2.0 s @ 192 kHz

    enum ParamId : std::uint8_t {
        Time       = 0,
        Feedback   = 1,
        HighCut    = 2,
        Mix        = 3,
        LowCut     = 4,
        PingPong   = 5,
        Modulation = 6,
        ParamCount = 7,
    };

    explicit BuiltinDelay(bool default_full_wet = false,
                          const char* device_id = "builtin.delay",
                          const char* device_name = "Baccan Delay Pro");
    ~BuiltinDelay() override = default;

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
    const char*                                device_id_;
    const char*                                device_name_;
    double                                     sample_rate_{48000.0};
    std::vector<float>                         buf_l_;
    std::vector<float>                         buf_r_;
    std::size_t                                write_pos_{0};
    float                                      lp_state_l_{0.0F};
    float                                      lp_state_r_{0.0F};
    float                                      hp_state_l_{0.0F};
    float                                      hp_state_r_{0.0F};
    float                                      mod_phase_{0.0F};
    std::array<std::atomic<float>, ParamCount> params_{};

    OnePoleSmoother time_smoother_;
    OnePoleSmoother fb_smoother_;
    OnePoleSmoother mix_smoother_;
};

} // namespace baccan::audio
