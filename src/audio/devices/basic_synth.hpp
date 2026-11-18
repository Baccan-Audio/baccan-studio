#pragma once

#include "audio/devices/device.hpp"

#include <array>
#include <atomic>
#include <cstdint>

namespace baccan::audio {

/// Baccan Basic Synth — `builtin.basic_synth` (SPEC §7.1).
///
/// 16-voice polyphonic subtractive synthesizer with oldest-note voice stealing, band-limited
/// PolyBLEP oscillator (Sine / Saw / Square / Triangle), trapezoidal state-variable low-pass
/// filter with envelope modulation, and ADSR amplitude/filter envelope.
class BasicSynth final : public AudioDevice {
public:
    static constexpr std::size_t kMaxVoices = 16;

    enum ParamId : std::uint8_t {
        Waveform = 0,
        Octave = 1,
        FineTune = 2,
        Cutoff = 3,
        Resonance = 4,
        FilterEnvAmount = 5,
        Attack = 6,
        Decay = 7,
        Sustain = 8,
        Release = 9,
        Gain = 10,
        VelocitySens = 11,
        ParamCount = 12,
    };

    enum class OscWaveform : std::uint8_t {
        Sine = 0,
        Saw = 1,
        Square = 2,
        Triangle = 3,
    };

    BasicSynth() noexcept;
    ~BasicSynth() override = default;

    [[nodiscard]] const char* id() const noexcept override { return "builtin.basic_synth"; }
    [[nodiscard]] const char* name() const noexcept override { return "Baccan Basic Synth"; }
    [[nodiscard]] DeviceKind kind() const noexcept override { return DeviceKind::Instrument; }

    void activate(double sample_rate, std::uint32_t max_frames) noexcept override;
    void reset() noexcept override;
    void process(const ProcessContext& ctx) noexcept override;

    [[nodiscard]] std::uint32_t param_count() const noexcept override { return ParamCount; }
    [[nodiscard]] ParamInfo param_info(std::uint32_t index) const noexcept override;
    [[nodiscard]] float get_param_normalized(std::uint32_t param_id) const noexcept override;
    void set_param_normalized(std::uint32_t param_id, float value) noexcept override;
    void format_param(std::uint32_t param_id, float normalized, char* buf,
                      std::size_t buf_size) const noexcept override;

    [[nodiscard]] std::size_t active_voice_count() const noexcept;

private:
    enum class EnvStage : std::uint8_t {
        Idle = 0,
        Attack,
        Decay,
        Sustain,
        Release,
    };

    struct Voice {
        bool active = false;
        std::uint8_t key = 0;
        std::uint8_t channel = 0;
        float velocity = 0.0F;
        std::uint64_t start_order = 0;
        float phase = 0.0F;
        float tri_integrator = 0.0F;
        EnvStage env_stage = EnvStage::Idle;
        float env_level = 0.0F;
        float svf_ic1eq = 0.0F;
        float svf_ic2eq = 0.0F;
    };

    void handle_note_event(const NoteEvent& ev) noexcept;
    void note_on(std::uint8_t channel, std::uint8_t key, float velocity) noexcept;
    void note_off(std::uint8_t channel, std::uint8_t key) noexcept;
    void all_notes_off() noexcept;

    double sample_rate_ = 48000.0;
    std::uint64_t voice_counter_ = 0;
    std::array<Voice, kMaxVoices> voices_{};
    std::array<std::atomic<float>, ParamCount> params_{};

    OnePoleSmoother cutoff_smoother_;
    OnePoleSmoother res_smoother_;
    OnePoleSmoother env_amt_smoother_;
    OnePoleSmoother gain_smoother_;
    OnePoleSmoother fine_smoother_;
};

} // namespace baccan::audio
