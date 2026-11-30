#include "audio/devices/basic_synth.hpp"

#include "baccan_synth/multi_synth_dsp.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <numbers>

namespace baccan::audio {

namespace {

constexpr float kTwoPi = 2.0F * std::numbers::pi_v<float>;

BasicSynth::OscWaveform map_waveform(float norm) noexcept {
    const int idx = std::clamp(static_cast<int>(norm * 4.0F), 0, 3);
    return static_cast<BasicSynth::OscWaveform>(idx);
}

BasicSynth::FilterModeKind map_filter_mode(float norm) noexcept {
    const int idx = std::clamp(static_cast<int>(norm * 4.0F), 0, 3);
    return static_cast<BasicSynth::FilterModeKind>(idx);
}

int map_octave(float norm) noexcept {
    return std::clamp(static_cast<int>(std::lround(norm * 4.0F)) - 2, -2, 2);
}

int map_unison_voices(float norm) noexcept {
    // 1, 2, 3, 4, 5, 6, 7 voices
    return std::clamp(1 + static_cast<int>(std::lround(norm * 6.0F)), 1, 7);
}

float map_fine_cents(float norm) noexcept {
    return (norm * 200.0F) - 100.0F;
}

float map_unison_detune_cents(float norm) noexcept {
    return std::clamp(norm, 0.0F, 1.0F) * 50.0F;
}

float map_pulse_width(float norm) noexcept {
    return 0.10F + 0.80F * std::clamp(norm, 0.0F, 1.0F);
}

float map_cutoff_hz(float norm) noexcept {
    return 20.0F * std::pow(900.0F, std::clamp(norm, 0.0F, 1.0F));
}

float map_resonance(float norm) noexcept {
    return std::clamp(norm, 0.0F, 1.0F) * 0.95F;
}

float map_env_amount(float norm) noexcept {
    return (std::clamp(norm, 0.0F, 1.0F) * 2.0F) - 1.0F;
}

float map_time_ms(float norm, float min_ms, float max_ms) noexcept {
    const float n = std::clamp(norm, 0.0F, 1.0F);
    return min_ms + (max_ms - min_ms) * (n * n);
}

float map_lfo_rate_hz(float norm) noexcept {
    return 0.1F + 19.9F * (norm * norm);
}

float map_gain_db(float norm) noexcept {
    return -24.0F + 30.0F * std::clamp(norm, 0.0F, 1.0F);
}

float db_to_linear(float db) noexcept {
    return std::pow(10.0F, db * 0.05F);
}

float poly_blep(float t, float dt) noexcept {
    if (dt <= 0.0F) {
        return 0.0F;
    }
    if (t < dt) {
        const float x = t / dt;
        return x + x - x * x - 1.0F;
    }
    if (t > 1.0F - dt) {
        const float x = (t - 1.0F) / dt;
        return x * x + x + x + 1.0F;
    }
    return 0.0F;
}

float eval_polyblep_osc(
    BasicSynth::OscWaveform wave,
    float                   phase,
    float                   dt,
    float                   pulse_width,
    float&                  tri_integrator) noexcept {
    switch (wave) {
    case BasicSynth::OscWaveform::Sine:
        return std::sin(phase * kTwoPi);
    case BasicSynth::OscWaveform::Saw:
        return (2.0F * phase - 1.0F) - poly_blep(phase, dt);
    case BasicSynth::OscWaveform::Square: {
        float sq = (phase < pulse_width) ? 1.0F : -1.0F;
        sq += poly_blep(phase, dt);
        float p2 = phase + (1.0F - pulse_width);
        if (p2 >= 1.0F) {
            p2 -= 1.0F;
        }
        sq -= poly_blep(p2, dt);
        return sq;
    }
    case BasicSynth::OscWaveform::Triangle: {
        float sq = (phase < 0.5F) ? 1.0F : -1.0F;
        sq += poly_blep(phase, dt);
        float p2 = phase + 0.5F;
        if (p2 >= 1.0F) {
            p2 -= 1.0F;
        }
        sq -= poly_blep(p2, dt);
        tri_integrator = dt * sq + (1.0F - dt) * tri_integrator;
        return tri_integrator * 4.0F;
    }
    }
    return 0.0F;
}

float select_svf_mode(
    BasicSynth::FilterModeKind mode,
    float                      in_x,
    float                      v1,
    float                      v2,
    float                      svf_k) noexcept {
    switch (mode) {
    case BasicSynth::FilterModeKind::LowPass:
        return v2;
    case BasicSynth::FilterModeKind::HighPass:
        return in_x - (svf_k * v1) - v2;
    case BasicSynth::FilterModeKind::BandPass:
        return v1;
    case BasicSynth::FilterModeKind::Notch:
        return in_x - (svf_k * v1);
    }
    return v2;
}

} // namespace

BasicSynth::BasicSynth(const char* device_id, const char* device_name) noexcept
    : device_id_(device_id)
    , device_name_(device_name) {
    for (std::uint32_t i = 0; i < ParamCount; ++i) {
        params_[i].store(synth::kSynthParamDescriptors[i].default_norm, std::memory_order_relaxed);
    }
    activate(48000.0, 1024);
}

void BasicSynth::activate(double sample_rate, std::uint32_t /*max_frames*/) noexcept {
    sample_rate_ = sample_rate > 1000.0 ? sample_rate : 48000.0;
    cutoff_smoother_.set_sample_rate(sample_rate_, 6.0F);
    res_smoother_.set_sample_rate(sample_rate_, 6.0F);
    env_amt_smoother_.set_sample_rate(sample_rate_, 6.0F);
    gain_smoother_.set_sample_rate(sample_rate_, 6.0F);
    fine_smoother_.set_sample_rate(sample_rate_, 6.0F);

    cutoff_smoother_.reset(params_[Cutoff].load(std::memory_order_relaxed));
    res_smoother_.reset(params_[Resonance].load(std::memory_order_relaxed));
    env_amt_smoother_.reset(params_[FilterEnvAmount].load(std::memory_order_relaxed));
    gain_smoother_.reset(params_[Gain].load(std::memory_order_relaxed));
    fine_smoother_.reset(params_[FineTune].load(std::memory_order_relaxed));
    reset();
}

void BasicSynth::reset() noexcept {
    for (Voice& v : voices_) {
        v = Voice{};
    }
    lfo_phase_ = 0.0F;
    bend_semitones_ = 0.0F;
    mod_wheel_ = 0.0F;
    pressure_ = 0.0F;
    sustain_down_ = false;
}

ParamInfo BasicSynth::param_info(std::uint32_t index) const noexcept {
    if (index < ParamCount) {
        const auto& d = synth::kSynthParamDescriptors[index];
        return ParamInfo{d.id, d.name, d.unit, d.default_norm, d.group};
    }
    return {};
}

float BasicSynth::get_param_normalized(std::uint32_t param_id) const noexcept {
    if (param_id < ParamCount) {
        return params_[param_id].load(std::memory_order_acquire);
    }
    return 0.0F;
}

void BasicSynth::set_param_normalized(std::uint32_t param_id, float value) noexcept {
    if (param_id < ParamCount) {
        params_[param_id].store(std::clamp(value, 0.0F, 1.0F), std::memory_order_release);
    }
}

void BasicSynth::format_param(std::uint32_t param_id, float normalized, char* buf,
                              std::size_t buf_size) const noexcept {
    if (buf == nullptr || buf_size == 0) {
        return;
    }
    const float n = std::clamp(normalized, 0.0F, 1.0F);
    switch (param_id) {
    case Waveform:
    case Osc2Waveform: {
        constexpr std::array<const char*, 4> kNames{{"Sine", "Saw", "Square", "Triangle"}};
        std::snprintf(buf, buf_size, "%s", kNames[static_cast<std::size_t>(map_waveform(n))]);
        break;
    }
    case Octave:
    case Osc2Octave:
        std::snprintf(buf, buf_size, "%+d oct", map_octave(n));
        break;
    case FineTune:
    case Osc2Detune:
        std::snprintf(buf, buf_size, "%+.0f ct", static_cast<double>(map_fine_cents(n)));
        break;
    case Cutoff:
        std::snprintf(buf, buf_size, "%.0f Hz", static_cast<double>(map_cutoff_hz(n)));
        break;
    case Resonance:
    case Sustain:
    case VelocitySens:
    case Osc2Mix:
    case StereoSpread:
    case SubLevel:
    case NoiseLevel:
    case FilterDrive:
    case LfoDepth:
        std::snprintf(buf, buf_size, "%.0f %%", static_cast<double>(n * 100.0F));
        break;
    case PulseWidth:
        std::snprintf(buf, buf_size, "%.0f %%", static_cast<double>(map_pulse_width(n) * 100.0F));
        break;
    case UnisonVoices:
        std::snprintf(buf, buf_size, "%d v", map_unison_voices(n));
        break;
    case UnisonDetune:
        std::snprintf(buf, buf_size, "%.1f ct", static_cast<double>(map_unison_detune_cents(n)));
        break;
    case FilterMode: {
        constexpr std::array<const char*, 4> kModes{{"Low-Pass", "High-Pass", "Band-Pass", "Notch"}};
        std::snprintf(buf, buf_size, "%s", kModes[static_cast<std::size_t>(map_filter_mode(n))]);
        break;
    }
    case FilterEnvAmount:
        std::snprintf(buf, buf_size, "%+.0f %%", static_cast<double>(map_env_amount(n) * 100.0F));
        break;
    case Attack:
        std::snprintf(buf, buf_size, "%.0f ms", static_cast<double>(map_time_ms(n, 1.0F, 2000.0F)));
        break;
    case Decay:
        std::snprintf(buf, buf_size, "%.0f ms", static_cast<double>(map_time_ms(n, 5.0F, 4000.0F)));
        break;
    case Release:
        std::snprintf(buf, buf_size, "%.0f ms", static_cast<double>(map_time_ms(n, 5.0F, 5000.0F)));
        break;
    case LfoRate:
        std::snprintf(buf, buf_size, "%.2f Hz", static_cast<double>(map_lfo_rate_hz(n)));
        break;
    case GlideTime:
        std::snprintf(buf, buf_size, "%.0f ms", static_cast<double>(map_time_ms(n, 0.0F, 500.0F)));
        break;
    case Gain:
        std::snprintf(buf, buf_size, "%+.1f dB", static_cast<double>(map_gain_db(n)));
        break;
    default:
        std::snprintf(buf, buf_size, "%.2f", static_cast<double>(n));
        break;
    }
}

std::uint32_t BasicSynth::preset_count() const noexcept {
    return static_cast<std::uint32_t>(synth::kSynthFactoryPresets.size());
}

const char* BasicSynth::preset_name(std::uint32_t index) const noexcept {
    if (index < synth::kSynthFactoryPresets.size()) {
        return synth::kSynthFactoryPresets[index].name;
    }
    return "";
}

bool BasicSynth::load_preset(std::uint32_t index) noexcept {
    if (index >= synth::kSynthFactoryPresets.size()) {
        return false;
    }
    const auto& preset = synth::kSynthFactoryPresets[index];
    for (std::uint32_t i = 0; i < ParamCount; ++i) {
        set_param_normalized(i, preset.values[i]);
    }
    return true;
}

std::size_t BasicSynth::active_voice_count() const noexcept {
    std::size_t count = 0;
    for (const Voice& v : voices_) {
        if (v.active) {
            ++count;
        }
    }
    return count;
}

float BasicSynth::next_noise_sample() noexcept {
    std::uint32_t x = noise_state_;
    x ^= x << 13U;
    x ^= x >> 17U;
    x ^= x << 5U;
    noise_state_ = x;
    return (static_cast<float>(x & 0x00FFFFFFU) / 8388608.0F) - 1.0F;
}

void BasicSynth::handle_note_event(const NoteEvent& ev) noexcept {
    switch (ev.type) {
    case NoteEventType::NoteOn:
        if (ev.velocity > 0.0F) {
            note_on(ev.channel, ev.key, ev.velocity);
        } else {
            note_off(ev.channel, ev.key);
        }
        break;
    case NoteEventType::NoteOff:
        note_off(ev.channel, ev.key);
        break;
    case NoteEventType::AllNotesOff:
        all_notes_off();
        break;
    case NoteEventType::NoteTuning:
        for (Voice& v : voices_) { // glide notes: the voices of that key follow the curve
            if (v.active && v.key == ev.key && v.channel == ev.channel &&
                v.env_stage != EnvStage::Release) {
                v.tuning_target = std::clamp(ev.velocity, -48.0F, 48.0F);
                if (v.tuning_fresh) { // the note's first tuning is its starting pitch: no scoop
                    v.tuning = v.tuning_target;
                    v.tuning_fresh = false;
                }
            }
        }
        break;
    case NoteEventType::PitchBend:
        bend_semitones_ = std::clamp(ev.velocity, -1.0F, 1.0F) * kBendRangeSemitones;
        break;
    case NoteEventType::ChannelPressure:
        pressure_ = std::clamp(ev.velocity, 0.0F, 1.0F);
        break;
    case NoteEventType::ControlChange:
        if (ev.key == 1) {
            mod_wheel_ = std::clamp(ev.velocity, 0.0F, 1.0F);
        } else if (ev.key == 64) {
            const bool down = ev.velocity >= 0.5F;
            if (sustain_down_ && !down) {
                for (Voice& v : voices_) { // pedal up: release the notes that were being held
                    if (v.active && v.held_by_pedal) {
                        v.held_by_pedal = false;
                        v.env_stage = EnvStage::Release;
                    }
                }
            }
            sustain_down_ = down;
        }
        break;
    }
}

void BasicSynth::note_on(std::uint8_t channel, std::uint8_t key, float velocity) noexcept {
    Voice* target = nullptr;

    for (Voice& v : voices_) {
        if (v.active && v.key == key && v.channel == channel) {
            target = &v;
            break;
        }
    }
    if (target == nullptr) {
        for (Voice& v : voices_) {
            if (!v.active) {
                target = &v;
                break;
            }
        }
    }
    if (target == nullptr) {
        target = &voices_[0];
        for (Voice& v : voices_) {
            if (v.start_order < target->start_order) {
                target = &v;
            }
        }
    }

    const bool was_active = target->active;
    const float glide_norm = params_[GlideTime].load(std::memory_order_relaxed);
    target->active      = true;
    target->channel     = channel;
    target->key         = key;
    target->velocity    = std::clamp(velocity, 0.0F, 1.0F);
    target->current_key = (glide_norm > 0.01F) ? last_triggered_key_ : static_cast<float>(key);
    last_triggered_key_ = static_cast<float>(key);
    target->start_order = ++voice_counter_;
    target->env_stage   = EnvStage::Attack;
    target->held_by_pedal = false;
    target->tuning        = 0.0F;
    target->tuning_target = 0.0F;
    target->tuning_fresh  = true;

    if (!was_active) {
        for (std::size_t u = 0; u < kMaxUnisonVoices; ++u) {
            // Deterministic phase offset spread so unison voices don't click in-phase at note start
            const float offset = (u == 0) ? 0.0F : std::fmod(static_cast<float>(u) * 0.173F, 1.0F);
            target->osc1_phases[u] = offset;
            target->osc2_phases[u] = std::fmod(offset + 0.37F, 1.0F);
        }
        target->sub_phase       = 0.0F;
        target->tri_integrator1 = 0.0F;
        target->tri_integrator2 = 0.0F;
        target->env_level       = 0.0F;
        target->svf_l_ic1eq     = 0.0F;
        target->svf_l_ic2eq     = 0.0F;
        target->svf_r_ic1eq     = 0.0F;
        target->svf_r_ic2eq     = 0.0F;
    }
}

void BasicSynth::note_off(std::uint8_t channel, std::uint8_t key) noexcept {
    for (Voice& v : voices_) {
        if (v.active && v.key == key && v.channel == channel && v.env_stage != EnvStage::Release) {
            if (sustain_down_) {
                v.held_by_pedal = true; // keep sounding until the pedal is released
            } else {
                v.env_stage = EnvStage::Release;
            }
        }
    }
}

void BasicSynth::all_notes_off() noexcept {
    sustain_down_ = false;
    for (Voice& v : voices_) {
        v.held_by_pedal = false;
        if (v.active) {
            v.env_stage = EnvStage::Release;
        }
    }
}

void BasicSynth::process(const ProcessContext& ctx) noexcept {
    if (ctx.out_l == nullptr || ctx.out_r == nullptr || ctx.nframes == 0) {
        return;
    }

    const auto sr = static_cast<float>(ctx.sample_rate > 1000.0 ? ctx.sample_rate : sample_rate_);
    const OscWaveform wave1       = map_waveform(params_[Waveform].load(std::memory_order_relaxed));
    const int octave_shift1       = map_octave(params_[Octave].load(std::memory_order_relaxed));
    const float pw_base           = map_pulse_width(params_[PulseWidth].load(std::memory_order_relaxed));
    const OscWaveform wave2       = map_waveform(params_[Osc2Waveform].load(std::memory_order_relaxed));
    const int octave_shift2       = map_octave(params_[Osc2Octave].load(std::memory_order_relaxed));
    const float osc2_detune_semis = map_fine_cents(params_[Osc2Detune].load(std::memory_order_relaxed)) * 0.01F;
    const float osc2_mix          = std::clamp(params_[Osc2Mix].load(std::memory_order_relaxed), 0.0F, 1.0F);

    const int unison_count        = map_unison_voices(params_[UnisonVoices].load(std::memory_order_relaxed));
    const float unison_det_semis  = map_unison_detune_cents(params_[UnisonDetune].load(std::memory_order_relaxed)) * 0.01F;
    const float stereo_spread     = std::clamp(params_[StereoSpread].load(std::memory_order_relaxed), 0.0F, 1.0F);
    const float sub_level         = std::clamp(params_[SubLevel].load(std::memory_order_relaxed), 0.0F, 1.0F);
    const float noise_level       = std::clamp(params_[NoiseLevel].load(std::memory_order_relaxed), 0.0F, 1.0F);

    const FilterModeKind filter_mode = map_filter_mode(params_[FilterMode].load(std::memory_order_relaxed));
    const float filter_drive         = std::clamp(params_[FilterDrive].load(std::memory_order_relaxed), 0.0F, 1.0F);
    const float lfo_rate_hz          = map_lfo_rate_hz(params_[LfoRate].load(std::memory_order_relaxed));
    const float lfo_depth            = std::clamp(params_[LfoDepth].load(std::memory_order_relaxed), 0.0F, 1.0F);
    const float glide_ms             = map_time_ms(params_[GlideTime].load(std::memory_order_relaxed), 0.0F, 500.0F);
    const float glide_coeff          = (glide_ms <= 0.5F)
                                           ? 1.0F
                                           : (1.0F - std::exp(-1.0F / (sr * glide_ms * 0.001F)));

    // Per-note tuning (glide notes) follows its target with a ~4 ms one-pole smoother, which rounds
    // the staircase of tuning events into a continuous slide.
    const float tuning_coeff = 1.0F - std::exp(-1.0F / (sr * 0.004F));

    const float vel_sens = params_[VelocitySens].load(std::memory_order_relaxed);

    const float attack_ms =
        map_time_ms(params_[Attack].load(std::memory_order_relaxed), 1.0F, 2000.0F);
    const float decay_ms =
        map_time_ms(params_[Decay].load(std::memory_order_relaxed), 5.0F, 4000.0F);
    const float sustain_lvl =
        std::clamp(params_[Sustain].load(std::memory_order_relaxed), 0.0F, 1.0F);
    const float release_ms =
        map_time_ms(params_[Release].load(std::memory_order_relaxed), 5.0F, 5000.0F);

    const float attack_step  = 1.0F / std::max(1.0F, sr * (attack_ms * 0.001F));
    const float decay_step   = (1.0F - sustain_lvl) / std::max(1.0F, sr * (decay_ms * 0.001F));
    const float release_step = 1.0F / std::max(1.0F, sr * (release_ms * 0.001F));

    // Precompute unison voice detune offsets and equal-power stereo pan weights
    std::array<float, kMaxUnisonVoices> u_semi_offsets{};
    std::array<float, kMaxUnisonVoices> u_pan_l{};
    std::array<float, kMaxUnisonVoices> u_pan_r{};
    const float unison_norm_gain = 1.0F / std::sqrt(static_cast<float>(unison_count));
    for (int u = 0; u < unison_count; ++u) {
        float pos = 0.0F;
        if (unison_count > 1) {
            pos = (2.0F * static_cast<float>(u) / static_cast<float>(unison_count - 1)) - 1.0F;
        }
        u_semi_offsets[static_cast<std::size_t>(u)] = pos * unison_det_semis;
        const float pan = pos * stereo_spread;
        u_pan_l[static_cast<std::size_t>(u)] = std::clamp(0.5F * (1.0F - pan), 0.0F, 1.0F) * 2.0F * unison_norm_gain;
        u_pan_r[static_cast<std::size_t>(u)] = std::clamp(0.5F * (1.0F + pan), 0.0F, 1.0F) * 2.0F * unison_norm_gain;
    }

    cutoff_smoother_.set_target(params_[Cutoff].load(std::memory_order_relaxed));
    res_smoother_.set_target(params_[Resonance].load(std::memory_order_relaxed));
    env_amt_smoother_.set_target(params_[FilterEnvAmount].load(std::memory_order_relaxed));
    gain_smoother_.set_target(params_[Gain].load(std::memory_order_relaxed));
    fine_smoother_.set_target(params_[FineTune].load(std::memory_order_relaxed));

    const float lfo_dt = lfo_rate_hz / sr;
    std::uint32_t event_idx = 0;

    for (std::uint32_t frame = 0; frame < ctx.nframes; ++frame) {
        while (event_idx < ctx.note_event_count &&
               ctx.note_events[event_idx].sample_offset <= frame) {
            handle_note_event(ctx.note_events[event_idx]);
            ++event_idx;
        }

        const float lfo_val = std::sin(lfo_phase_ * kTwoPi);
        lfo_phase_ += lfo_dt;
        if (lfo_phase_ >= 1.0F) {
            lfo_phase_ -= 1.0F;
        }

        const float cutoff_norm    = cutoff_smoother_.next();
        const float res            = map_resonance(res_smoother_.next());
        const float env_amt        = map_env_amount(env_amt_smoother_.next());
        const float out_gain       = db_to_linear(map_gain_db(gain_smoother_.next()));
        const float fine_semitones = map_fine_cents(fine_smoother_.next()) * 0.01F;
        const float base_cutoff_hz = map_cutoff_hz(cutoff_norm);
        const float svf_k          = 2.0F - 2.0F * res;
        const float mod_pw         = std::clamp(pw_base + (lfo_val * lfo_depth * 0.25F), 0.08F, 0.92F);
        const float lfo_pitch_semi = lfo_val * (lfo_depth * 0.15F + std::max(mod_wheel_, pressure_) * 0.5F);

        float mix_l = 0.0F;
        float mix_r = 0.0F;

        for (Voice& v : voices_) {
            if (!v.active) {
                continue;
            }

            switch (v.env_stage) {
            case EnvStage::Attack:
                v.env_level += attack_step;
                if (v.env_level >= 1.0F) {
                    v.env_level = 1.0F;
                    v.env_stage = EnvStage::Decay;
                }
                break;
            case EnvStage::Decay:
                v.env_level -= decay_step;
                if (v.env_level <= sustain_lvl) {
                    v.env_level = sustain_lvl;
                    v.env_stage = EnvStage::Sustain;
                }
                break;
            case EnvStage::Sustain:
                v.env_level = sustain_lvl;
                break;
            case EnvStage::Release:
                v.env_level -= release_step;
                if (v.env_level <= 0.0F) {
                    v.env_level = 0.0F;
                    v.env_stage = EnvStage::Idle;
                    v.active    = false;
                    continue;
                }
                break;
            case EnvStage::Idle:
                v.active = false;
                continue;
            }

            v.current_key += glide_coeff * (static_cast<float>(v.key) - v.current_key);
            v.tuning += tuning_coeff * (v.tuning_target - v.tuning);

            const float base_pitch1 =
                v.current_key + v.tuning + static_cast<float>(octave_shift1 * 12) + fine_semitones + lfo_pitch_semi + bend_semitones_;
            const float base_pitch2 =
                v.current_key + v.tuning + static_cast<float>(octave_shift2 * 12) + osc2_detune_semis + lfo_pitch_semi + bend_semitones_;

            float voice_l = 0.0F;
            float voice_r = 0.0F;

            for (int u = 0; u < unison_count; ++u) {
                const auto ui = static_cast<std::size_t>(u);
                const float pitch1 = base_pitch1 + u_semi_offsets[ui];
                const float freq1 =
                    std::clamp(440.0F * std::pow(2.0F, (pitch1 - 69.0F) / 12.0F), 10.0F, sr * 0.45F);
                const float dt1 = freq1 / sr;

                const float s1 = eval_polyblep_osc(wave1, v.osc1_phases[ui], dt1, mod_pw, v.tri_integrator1);
                v.osc1_phases[ui] += dt1;
                if (v.osc1_phases[ui] >= 1.0F) {
                    v.osc1_phases[ui] -= 1.0F;
                }

                float s_combined = s1 * (1.0F - 0.5F * osc2_mix);
                if (osc2_mix > 0.001F) {
                    const float pitch2 = base_pitch2 - u_semi_offsets[ui];
                    const float freq2 =
                        std::clamp(440.0F * std::pow(2.0F, (pitch2 - 69.0F) / 12.0F), 10.0F, sr * 0.45F);
                    const float dt2 = freq2 / sr;
                    const float s2 =
                        eval_polyblep_osc(wave2, v.osc2_phases[ui], dt2, mod_pw, v.tri_integrator2);
                    v.osc2_phases[ui] += dt2;
                    if (v.osc2_phases[ui] >= 1.0F) {
                        v.osc2_phases[ui] -= 1.0F;
                    }
                    s_combined += s2 * osc2_mix;
                }

                voice_l += s_combined * u_pan_l[ui];
                voice_r += s_combined * u_pan_r[ui];
            }

            if (sub_level > 0.001F) {
                const float sub_pitch = base_pitch1 - 12.0F;
                const float sub_freq =
                    std::clamp(440.0F * std::pow(2.0F, (sub_pitch - 69.0F) / 12.0F), 10.0F, sr * 0.45F);
                const float sub_dt = sub_freq / sr;
                const float sub_s  = std::sin(v.sub_phase * kTwoPi) * sub_level;
                v.sub_phase += sub_dt;
                if (v.sub_phase >= 1.0F) {
                    v.sub_phase -= 1.0F;
                }
                voice_l += sub_s;
                voice_r += sub_s;
            }

            if (noise_level > 0.001F) {
                const float n_s = next_noise_sample() * noise_level * 0.5F;
                voice_l += n_s;
                voice_r += n_s;
            }

            // Analog-style pre-filter drive saturation
            if (filter_drive > 0.001F) {
                const float d_gain = 1.0F + filter_drive * 2.5F;
                voice_l = (voice_l * d_gain) / (1.0F + filter_drive * std::abs(voice_l * d_gain));
                voice_r = (voice_r * d_gain) / (1.0F + filter_drive * std::abs(voice_r * d_gain));
            }

            // Stereo Multi-Mode Cytomic SVF Filter
            const float lfo_cutoff_oct = lfo_val * lfo_depth * 1.5F;
            const float mod_cutoff = std::clamp(
                base_cutoff_hz * std::pow(2.0F, (env_amt * v.env_level * 4.5F) + lfo_cutoff_oct),
                20.0F,
                sr * 0.45F);
            const float g  = std::tan(std::numbers::pi_v<float> * (mod_cutoff / sr));
            const float a1 = 1.0F / (1.0F + g * (g + svf_k));
            const float a2 = g * a1;
            const float a3 = g * a2;

            const float v3_l = voice_l - v.svf_l_ic2eq;
            const float v1_l = a1 * v.svf_l_ic1eq + a2 * v3_l;
            const float v2_l = v.svf_l_ic2eq + a2 * v.svf_l_ic1eq + a3 * v3_l;
            v.svf_l_ic1eq    = 2.0F * v1_l - v.svf_l_ic1eq;
            v.svf_l_ic2eq    = 2.0F * v2_l - v.svf_l_ic2eq;

            const float v3_r = voice_r - v.svf_r_ic2eq;
            const float v1_r = a1 * v.svf_r_ic1eq + a2 * v3_r;
            const float v2_r = v.svf_r_ic2eq + a2 * v.svf_r_ic1eq + a3 * v3_r;
            v.svf_r_ic1eq    = 2.0F * v1_r - v.svf_r_ic1eq;
            v.svf_r_ic2eq    = 2.0F * v2_r - v.svf_r_ic2eq;

            const float filt_l = select_svf_mode(filter_mode, voice_l, v1_l, v2_l, svf_k);
            const float filt_r = select_svf_mode(filter_mode, voice_r, v1_r, v2_r, svf_k);

            const float vel_gain = (1.0F - vel_sens) + vel_sens * v.velocity;
            const float amp      = v.env_level * vel_gain * 0.25F;
            mix_l += filt_l * amp;
            mix_r += filt_r * amp;
        }

        ctx.out_l[frame] = mix_l * out_gain;
        ctx.out_r[frame] = mix_r * out_gain;
    }

    while (event_idx < ctx.note_event_count) {
        handle_note_event(ctx.note_events[event_idx]);
        ++event_idx;
    }
}

} // namespace baccan::audio
