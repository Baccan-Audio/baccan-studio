#pragma once

#include "audio/devices/device.hpp"

#include <array>
#include <atomic>
#include <cstdint>

namespace baccan::audio {

/// Baccan Multi-Wave Polysynth — `builtin.basic_synth` / `baccan.synth` (SPEC §7.1).
///
/// 16-voice polyphonic subtractive & unison synthesizer with:
/// - Dual band-limited PolyBLEP oscillators (Osc 1 + Osc 2: Sine / Saw / Pulse-PWM / Triangle)
/// - Up to 7-voice stereo Unison / SuperSaw detune stack per oscillator with stereo spread
/// - Sub-oscillator (-1 octave) and white noise generator
/// - Multi-mode Cytomic trapezoidal SVF stereo filter (LP / HP / BP / Notch) with saturation drive
/// - ADSR envelope, LFO (Cutoff + Vibrato/PWM modulation), Portamento Glide, and 8 factory presets.
class BasicSynth final : public AudioDevice {
public:
    static constexpr std::size_t kMaxVoices       = 16;
    static constexpr std::size_t kMaxUnisonVoices = 7;

    enum ParamId : std::uint8_t {
        Waveform        = 0,
        Octave          = 1,
        FineTune        = 2,
        Cutoff          = 3,
        Resonance       = 4,
        FilterEnvAmount = 5,
        Attack          = 6,
        Decay           = 7,
        Sustain         = 8,
        Release         = 9,
        Gain            = 10,
        VelocitySens    = 11,
        PulseWidth      = 12,
        Osc2Waveform    = 13,
        Osc2Octave      = 14,
        Osc2Detune      = 15,
        Osc2Mix         = 16,
        UnisonVoices    = 17,
        UnisonDetune    = 18,
        StereoSpread    = 19,
        SubLevel        = 20,
        NoiseLevel      = 21,
        FilterMode      = 22,
        FilterDrive     = 23,
        LfoRate         = 24,
        LfoDepth        = 25,
        GlideTime       = 26,
        ParamCount      = 27,
    };

    enum class OscWaveform : std::uint8_t {
        Sine     = 0,
        Saw      = 1,
        Square   = 2,
        Triangle = 3,
    };

    enum class FilterModeKind : std::uint8_t {
        LowPass  = 0,
        HighPass = 1,
        BandPass = 2,
        Notch    = 3,
    };

    explicit BasicSynth(const char* device_id = "builtin.basic_synth",
                        const char* device_name = "Baccan Multi-Wave Synth") noexcept;
    ~BasicSynth() override = default;

    [[nodiscard]] const char* id() const noexcept override { return device_id_; }
    [[nodiscard]] const char* name() const noexcept override { return device_name_; }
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

    [[nodiscard]] std::uint32_t preset_count() const noexcept override;
    [[nodiscard]] const char* preset_name(std::uint32_t index) const noexcept override;
    bool load_preset(std::uint32_t index) noexcept override;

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
        bool                                  active{false};
        std::uint8_t                          key{0};
        std::uint8_t                          channel{0};
        float                                 velocity{0.0F};
        float                                 current_key{60.0F};
        float                                 tuning{0.0F};        ///< M23 glide offset in semitones (smoothed)
        float                                 tuning_target{0.0F};
        bool                                  tuning_fresh{true};
        std::uint64_t                         start_order{0};
        std::array<float, kMaxUnisonVoices>   osc1_phases{};
        std::array<float, kMaxUnisonVoices>   osc2_phases{};
        float                                 sub_phase{0.0F};
        float                                 tri_integrator1{0.0F};
        float                                 tri_integrator2{0.0F};
        EnvStage                              env_stage{EnvStage::Idle};
        float                                 env_level{0.0F};
        float                                 svf_l_ic1eq{0.0F};
        float                                 svf_l_ic2eq{0.0F};
        float                                 svf_r_ic1eq{0.0F};
        float                                 svf_r_ic2eq{0.0F};
        bool                                  held_by_pedal{false}; ///< note-off arrived while sustain was down
    };

    // M22 performance controllers (RT thread only)
    float bend_semitones_{0.0F};  ///< pitch bend, +-kBendRangeSemitones
    float mod_wheel_{0.0F};       ///< CC1: adds vibrato depth
    float pressure_{0.0F};        ///< M26 channel pressure: adds vibrato depth like the mod wheel (the larger wins)
    bool  sustain_down_{false};   ///< CC64
    static constexpr float kBendRangeSemitones = 2.0F;

    void handle_note_event(const NoteEvent& ev) noexcept;
    void note_on(std::uint8_t channel, std::uint8_t key, float velocity) noexcept;
    void note_off(std::uint8_t channel, std::uint8_t key) noexcept;
    void all_notes_off() noexcept;
    [[nodiscard]] float next_noise_sample() noexcept;

    const char*                                device_id_;
    const char*                                device_name_;
    double                                     sample_rate_{48000.0};
    std::uint64_t                              voice_counter_{0};
    float                                      last_triggered_key_{60.0F};
    float                                      lfo_phase_{0.0F};
    std::uint32_t                              noise_state_{0x12345678U};
    std::array<Voice, kMaxVoices>              voices_{};
    std::array<std::atomic<float>, ParamCount> params_{};

    OnePoleSmoother cutoff_smoother_;
    OnePoleSmoother res_smoother_;
    OnePoleSmoother env_amt_smoother_;
    OnePoleSmoother gain_smoother_;
    OnePoleSmoother fine_smoother_;
};

} // namespace baccan::audio
